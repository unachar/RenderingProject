#include "pch.h"
#include "unacodespacewindow.h"
#include "unacodespacecompletion.h"
#include "unacodespacenavigation.h"
#include "imguimanager.h"
#include "editorpreferences.h"
#include "editorwidgets.h"
#include "editorworkspace.h"
#include "proceduralio.h"
#include "projectmanager.h"
#include "componentmanager.h"
#include "world.h"
#include "systems/scriptsystem.h"
#include "scripting/unaapi.h"
#include "scripting/unacompiler.h"
#include "scripting/unalexer.h"
#include "scripting/unavm.h"
#include <imgui_internal.h>
#include <shellapi.h>
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>

namespace
{
    constexpr wchar_t kUnaFileFilter[] = L"UNA Script (*.una)\0*.una\0";

    struct CodeSpaceDiskSnapshot
    {
        std::filesystem::path Path;
        std::string Bytes;
    };

    struct CodeSpaceState
    {
        EntityID BoundEntity = g_kINVALID_ENTITY;
        std::filesystem::path StandaloneFilePath;
        std::string Buffer;
        bool BufferDirty = false;
        bool WindowFocused = false;
        bool ShowApiSidebar = true;

        // Cursor & jump state
        int CursorBytePos = 0;
        int SelectionStart = 0;
        int SelectionEnd = 0;
        int CurrentLine = 1;
        int CurrentColumn = 1;
        int PendingJumpByteOffset = -1;
        bool PendingFocusEditor = false;
        bool PendingFocusWindow = false; // 次の Draw でウィンドウ（タブ）を前面に出す

        // Live syntax highlight & diagnostics cache
        uint64_t HighlightedHash = 0;
        std::vector<Una::Token> HighlightTokens;
        std::vector<size_t> LineStartOffsets;
        std::vector<Una::Diagnostic> LiveDiagnostics;
        double LastCompileMs = 0.0;
        bool CompileOk = true;
        double StandaloneCompileAfter = 0.0;

        // IntelliSense / Autocomplete popup state
        bool CompletionOpen = false;
        bool ForceOpenCompletion = false;
        bool DismissedAtCurrentToken = false;
        size_t DismissedTokenStart = SIZE_MAX;
        Una::CodeSpace::CompletionList FilteredCompletions;
        bool ScrollToSelection = false;
        int SelectedCompletionIndex = 0;
        bool PendingAcceptCompletion = false;
        std::string PendingInsertSnippet;
        ImVec2 CaretScreenPos = {0.0f, 0.0f};
        std::string StatusMessage;

        // Visual Studio など外部エディターでの保存を検出して読み直すための監視状態
        // The exact accepted disk contents, independent of the polling timestamp.
        std::optional<CodeSpaceDiskSnapshot> DiskSnapshot;
        std::filesystem::path WatchedFilePath;
        std::filesystem::file_time_type WatchedWriteTime{};
        std::chrono::steady_clock::time_point NextFileWatchTime{};
    };

    CodeSpaceState s_State;

    void RebuildLineOffsets(const std::string& text, std::vector<size_t>& outLineStarts)
    {
        outLineStarts.clear();
        outLineStarts.push_back(0);
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == '\n')
            {
                outLineStarts.push_back(i + 1);
            }
        }
    }

    void OffsetToLineColumn(const std::vector<size_t>& lineStarts, size_t byteOffset, int& outLine, int& outColumn)
    {
        if (lineStarts.empty())
        {
            outLine = 1;
            outColumn = 1;
            return;
        }
        auto upper = std::upper_bound(lineStarts.begin(), lineStarts.end(), byteOffset);
        size_t lineIndex = 0;
        if (upper != lineStarts.begin())
        {
            lineIndex = static_cast<size_t>((upper - lineStarts.begin()) - 1);
        }
        outLine = static_cast<int>(lineIndex + 1);
        outColumn = static_cast<int>((byteOffset - lineStarts[lineIndex]) + 1);
    }

    size_t LineToByteOffset(const std::vector<size_t>& lineStarts, int oneBasedLine)
    {
        if (lineStarts.empty() || oneBasedLine <= 1)
        {
            return 0;
        }
        const size_t idx = static_cast<size_t>(oneBasedLine - 1);
        if (idx >= lineStarts.size())
        {
            return lineStarts.back();
        }
        return lineStarts[idx];
    }

    size_t DiagnosticOffset(const Una::Diagnostic& diagnostic)
    {
        const auto& starts = s_State.LineStartOffsets;
        const size_t start = LineToByteOffset(starts, diagnostic.Line);
        const size_t line = static_cast<size_t>(std::max(diagnostic.Line, 1));
        const size_t end = line < starts.size() ? starts[line] - 1 : s_State.Buffer.size();
        size_t pos = std::min(end, start + static_cast<size_t>(std::max(diagnostic.Column, 1) - 1));
        // UNA columns are byte offsets. Never place an ImGui caret in a UTF-8 continuation byte.
        while (pos > start && pos < s_State.Buffer.size() &&
               (static_cast<unsigned char>(s_State.Buffer[pos]) & 0xc0) == 0x80)
        {
            --pos;
        }
        return pos;
    }

    void JumpToDiagnostic(bool backwards)
    {
        // Parser and semantic diagnostics need not be in source order. Find the nearest, wrapping once.
        int nearest = -1;
        int wrap = -1;
        for (const auto& diagnostic : s_State.LiveDiagnostics)
        {
            const int pos = static_cast<int>(DiagnosticOffset(diagnostic));
            if (wrap < 0 || (backwards ? pos > wrap : pos < wrap))
            {
                wrap = pos;
            }
            const bool ahead = backwards ? pos < s_State.CursorBytePos : pos > s_State.CursorBytePos;
            if (ahead && (nearest < 0 || (backwards ? pos > nearest : pos < nearest)))
            {
                nearest = pos;
            }
        }
        if (wrap >= 0)
        {
            s_State.CompletionOpen = false;
            s_State.PendingAcceptCompletion = false;
            s_State.PendingJumpByteOffset = nearest >= 0 ? nearest : wrap;
        }
    }

    void CompileStandalone()
    {
        s_State.StandaloneCompileAfter = 0.0;
        Una::CompiledProgram tempProgram{};
        s_State.LiveDiagnostics.clear();
        const auto start = std::chrono::steady_clock::now();
        s_State.CompileOk = Una::Compiler::Compile(s_State.Buffer, tempProgram, s_State.LiveDiagnostics);
        const auto finish = std::chrono::steady_clock::now();
        s_State.LastCompileMs = std::chrono::duration<double, std::milli>(finish - start).count();
    }

    void RefreshSyntaxAndCompileCache(bool forceCompile, bool typing = false, size_t unchangedBytes = 0)
    {
        const uint64_t hash = ScriptSystem::ComputeSourceHash(s_State.Buffer);
        if (!forceCompile && hash == s_State.HighlightedHash)
        {
            return;
        }

        s_State.StandaloneCompileAfter = 0.0;
        if (!typing && s_State.HighlightedHash != hash)
        {
            s_State.CompletionOpen = false;
            s_State.PendingAcceptCompletion = false;
            s_State.DismissedAtCurrentToken = false;
        }
        s_State.HighlightedHash = hash;
        RebuildLineOffsets(s_State.Buffer, s_State.LineStartOffsets);

        Una::Lexer::UpdateHighlightTokens(s_State.Buffer, s_State.HighlightTokens, unchangedBytes);

        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            script.SourceCode = s_State.Buffer;
            ++script.Revision;
            s_State.CompileOk = ScriptSystem::EnsureCompiled(s_State.BoundEntity, script, forceCompile);
            if (script.Runtime)
            {
                s_State.LiveDiagnostics = script.Runtime->CompileDiagnostics;
                s_State.LastCompileMs = script.Runtime->LastCompileMilliseconds;
            }
        }
        else if (typing && !forceCompile)
        {
            // Only standalone documents can defer compilation: entity scripts must stay live during play.
            s_State.LiveDiagnostics.clear();
            s_State.StandaloneCompileAfter = ImGui::GetTime() + 0.16;
        }
        else
        {
            CompileStandalone();
        }
    }

    std::filesystem::path GetCurrentTargetFilePath();
    void RememberWatchedFileTime();
    bool ReadCodeSpaceSource(const std::filesystem::path& path, std::string& source, std::string& error,
                             std::optional<CodeSpaceDiskSnapshot>& snapshot);

    void SyncBufferFromBoundTarget()
    {
        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            ScriptSystem::EnsureCompiled(s_State.BoundEntity, script, false);
            s_State.Buffer = script.SourceCode;
            s_State.HighlightedHash = 0;
            s_State.BufferDirty = false;
            s_State.DiskSnapshot.reset();
            const auto path = GetCurrentTargetFilePath();
            std::optional<CodeSpaceDiskSnapshot> snapshot;
            std::string loaded, error;
            // An entity may already contain unsaved or stale source. Only certify disk bytes that match it.
            if (!path.empty() && ReadCodeSpaceSource(path, loaded, error, snapshot) && loaded == s_State.Buffer)
            {
                s_State.DiskSnapshot = std::move(snapshot);
            }
            RememberWatchedFileTime();
            RefreshSyntaxAndCompileCache(true);
        }
    }

    // ---- 外部エディター（Visual Studio 2026）連携 ------------------------------------

    // コマンドを実行し、標準出力をそのまま返す（コンソール窓は出さない）
    std::string RunProcessAndReadOutput(const std::wstring& commandLine)
    {
        SECURITY_ATTRIBUTES security{};
        security.nLength = sizeof(security);
        security.bInheritHandle = TRUE;

        HANDLE readPipe = nullptr;
        HANDLE writePipe = nullptr;
        if (!CreatePipe(&readPipe, &writePipe, &security, 0))
        {
            return {};
        }
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = writePipe;
        startup.hStdError = writePipe;

        PROCESS_INFORMATION process{};
        std::wstring mutableCommandLine = commandLine; // CreateProcessW は書き換え可能なバッファを要求する
        const BOOL started = CreateProcessW(nullptr, mutableCommandLine.data(), nullptr, nullptr, TRUE,
                                            CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
        CloseHandle(writePipe); // 子プロセス終了時に ReadFile が終わるよう、親側の書き込み口を閉じる

        std::string output;
        if (started)
        {
            char buffer[512];
            DWORD bytesRead = 0;
            while (ReadFile(readPipe, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0)
            {
                output.append(buffer, bytesRead);
            }
            WaitForSingleObject(process.hProcess, 5000);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
        CloseHandle(readPipe);
        return output;
    }

    // Visual Studio 2026（バージョン 18）の devenv.exe を vswhere で探す。結果は起動中ずっと使い回す
    const std::filesystem::path& FindVisualStudio2026()
    {
        static bool s_Searched = false;
        static std::filesystem::path s_DevenvPath;
        if (s_Searched)
        {
            return s_DevenvPath;
        }
        s_Searched = true;

        wchar_t programFilesX86[MAX_PATH]{};
        if (GetEnvironmentVariableW(L"ProgramFiles(x86)", programFilesX86, MAX_PATH) == 0)
        {
            return s_DevenvPath;
        }
        const std::filesystem::path vswhere =
            std::filesystem::path(programFilesX86) / L"Microsoft Visual Studio" / L"Installer" / L"vswhere.exe";
        std::error_code error;
        if (!std::filesystem::exists(vswhere, error))
        {
            return s_DevenvPath;
        }

        const std::wstring command =
            L"\"" + vswhere.wstring() + L"\" -version [18.0,19.0) -products * -latest -utf8 -property productPath";
        std::string output = RunProcessAndReadOutput(command);
        while (!output.empty() && (output.back() == '\r' || output.back() == '\n' || output.back() == ' '))
        {
            output.pop_back();
        }
        const std::filesystem::path devenv = std::filesystem::u8path(output);
        if (!output.empty() && std::filesystem::exists(devenv, error))
        {
            s_DevenvPath = devenv;
        }
        return s_DevenvPath;
    }

    // いま Code Space で編集している内容の元ファイル（無ければ空）
    std::filesystem::path GetCurrentTargetFilePath()
    {
        if (!s_State.StandaloneFilePath.empty())
        {
            return s_State.StandaloneFilePath;
        }
        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            const auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            if (script.SyncWithAsset && !script.AssetPath.empty())
            {
                return std::filesystem::u8path(script.AssetPath);
            }
        }
        return {};
    }

    constexpr size_t kMaxCodeSpaceScriptBytes = 16 * 1024 * 1024;

    std::string CodePathUtf8(const std::filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return {text.begin(), text.end()};
    }

    bool ReadCodeSpaceSnapshot(const std::filesystem::path& path, CodeSpaceDiskSnapshot& snapshot)
    {
        std::error_code error;
        auto absolute = std::filesystem::absolute(path, error);
        if (error)
        {
            return false;
        }
        std::ifstream file(absolute, std::ios::binary | std::ios::ate);
        const std::streamoff length = file.tellg();
        if (length < 0 || length > static_cast<std::streamoff>(kMaxCodeSpaceScriptBytes))
        {
            return false;
        }
        std::string bytes(static_cast<size_t>(length), '\0');
        if (!file.seekg(0) || !file.read(bytes.data(), length) || file.peek() != EOF || file.bad())
        {
            return false;
        }
        snapshot = {std::move(absolute), std::move(bytes)};
        return true;
    }

    bool ReadCodeSpaceSource(const std::filesystem::path& path, std::string& source, std::string& error,
                             std::optional<CodeSpaceDiskSnapshot>& snapshot)
    {
        if (ScriptSystem::IsUnaBlueprintPath(path))
        {
            snapshot.reset(); // Generated UNA is not the editable Blueprint on disk.
            return ScriptSystem::LoadSourceFromFile(path, source, error);
        }
        CodeSpaceDiskSnapshot loaded;
        if (!ReadCodeSpaceSnapshot(path, loaded))
        {
            error = "UNA スクリプトを読み込めません（サイズ上限は 16 MiB）: " + CodePathUtf8(path.filename());
            return false;
        }
        if (loaded.Bytes.starts_with("\xef\xbb\xbf"))
        {
            source.assign(loaded.Bytes, 3, std::string::npos);
        }
        else
        {
            source = loaded.Bytes;
        }
        std::erase(source, '\r'); // Match the ScriptSystem's ImGui display normalization.
        snapshot = std::move(loaded);
        return true;
    }

    bool SameCodePathSpelling(const std::filesystem::path& a, const std::filesystem::path& b)
    {
        if (a.empty() || b.empty())
        {
            return false;
        }
        std::error_code firstError, secondError;
        const auto aa = std::filesystem::absolute(a, firstError).lexically_normal();
        const auto bb = std::filesystem::absolute(b, secondError).lexically_normal();
        return !firstError && !secondError &&
               CompareStringOrdinal(aa.c_str(), -1, bb.c_str(), -1, TRUE) == CSTR_EQUAL;
    }

    bool CanSaveCodeSpaceTarget(const std::filesystem::path& target, const std::filesystem::path& original,
                                bool chosePath)
    {
        const auto& snapshot = s_State.DiskSnapshot;
        bool same = (!chosePath && !original.empty()) || SameCodePathSpelling(original, target) ||
                    (snapshot && SameCodePathSpelling(snapshot->Path, target));

        if (!same && (!original.empty() || snapshot))
        {
            // A genuinely new name is always available for rescuing the dirty buffer.
            if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES)
            {
                const DWORD reason = GetLastError();
                return reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND;
            }
            // Existing names may be aliases (hard links, junctions, or symlinks). Fail closed
            // when an existing destination cannot be proved distinct from the original.
            for (const auto* path : {&original, snapshot ? &snapshot->Path : nullptr})
            {
                if (path && !path->empty())
                {
                    std::error_code error;
                    const bool equivalent = std::filesystem::equivalent(*path, target, error);
                    if (error)
                    {
                        return false;
                    }
                    same |= equivalent;
                }
            }
        }
        if (!same)
        {
            return true;
        }
        if (!snapshot)
        {
            return false;
        }
        std::error_code error;
        if (!SameCodePathSpelling(snapshot->Path, target) &&
            !std::filesystem::equivalent(snapshot->Path, target, error))
        {
            return false;
        }
        // A writer could still change the destination after this check and before the rename;
        // this protects observed edits, not an atomic compare-and-swap.
        CodeSpaceDiskSnapshot current;
        return ReadCodeSpaceSnapshot(target, current) && snapshot->Bytes == current.Bytes;
    }

    // 自分で保存した直後などに、現在の更新時刻を「既知」として覚える（自分の保存で読み直さないため）
    void RememberWatchedFileTime()
    {
        s_State.WatchedFilePath = GetCurrentTargetFilePath();
        std::error_code error;
        s_State.WatchedWriteTime = s_State.WatchedFilePath.empty()
                                       ? std::filesystem::file_time_type{}
                                       : std::filesystem::last_write_time(s_State.WatchedFilePath, error);
    }

    // Visual Studio などで .una が保存されたら、Code Space の表示とスクリプトを読み直す
    void ReloadIfChangedOnDisk()
    {
        const auto now = std::chrono::steady_clock::now();
        if (now < s_State.NextFileWatchTime)
        {
            return;
        }
        s_State.NextFileWatchTime = now + std::chrono::milliseconds(500);

        const std::filesystem::path path = GetCurrentTargetFilePath();
        if (path.empty())
        {
            return;
        }
        std::error_code error;
        const auto writeTime = std::filesystem::last_write_time(path, error);
        if (error)
        {
            return;
        }
        if (path != s_State.WatchedFilePath)
        {
            // 対象ファイルが変わった：最初の時刻を覚えるだけ
            s_State.WatchedFilePath = path;
            s_State.WatchedWriteTime = writeTime;
            return;
        }
        if (writeTime == s_State.WatchedWriteTime)
        {
            return;
        }
        if (s_State.BufferDirty)
        {
            s_State.WatchedWriteTime = writeTime;
            s_State.StatusMessage = "外部でファイルが変更されました（未保存の編集があるため読み込んでいません）";
            return;
        }

        std::string loaded;
        std::string loadError;
        std::optional<CodeSpaceDiskSnapshot> snapshot;
        if (!ReadCodeSpaceSource(path, loaded, loadError, snapshot))
        {
            return;
        }
        s_State.WatchedWriteTime = writeTime;
        s_State.DiskSnapshot = std::move(snapshot);
        if (loaded == s_State.Buffer)
        {
            return;
        }
        s_State.Buffer = std::move(loaded);
        s_State.HighlightedHash = 0;
        s_State.CompletionOpen = false;
        // 強制コンパイルにしない：ScriptSystem 側が同じ内容をコンパイル済みなら作り直さない
        RefreshSyntaxAndCompileCache(false);
        s_State.StatusMessage = "外部エディターでの変更を読み込みました: " + CodePathUtf8(path.filename());
    }

    bool IsControlFlowWord(const std::string& word)
    {
        return word == "if" || word == "else" || word == "for" || word == "while" || word == "switch" ||
               word == "case" || word == "default" || word == "return" || word == "break" || word == "continue";
    }

    ImU32 ToColorU32(const ImVec4& color)
    {
        return ImGui::ColorConvertFloat4ToU32(color);
    }

    // トークンの種類からシンタックスハイライトの色を決める（色はエディター設定のコードエディター項目）
    ImU32 ClassifyTokenColor(const std::vector<Una::Token>& tokens, size_t index)
    {
        const auto& colors = EditorPreferences::Get().CodeEditor;
        if (!colors.SyntaxHighlight)
        {
            return ToColorU32(colors.Text);
        }

        const Una::Token& tok = tokens[index];
        switch (tok.Kind)
        {
            case Una::TokenKind::Comment:
                return ToColorU32(colors.Comment);

            case Una::TokenKind::StringLiteral:
                return ToColorU32(colors.String);

            case Una::TokenKind::IntLiteral:
            case Una::TokenKind::FloatLiteral:
                return ToColorU32(colors.Number);

            case Una::TokenKind::At:
                return ToColorU32(colors.Attribute);

            case Una::TokenKind::Identifier: {
                if (index > 0 && tokens[index - 1].Kind == Una::TokenKind::At)
                {
                    return ToColorU32(colors.Attribute);
                }
                if (IsControlFlowWord(tok.Text))
                {
                    return ToColorU32(colors.ControlFlow);
                }
                if (Una::Lexer::IsKeyword(tok.Text))
                {
                    return ToColorU32(colors.Keyword);
                }
                if (tok.Text == "void" || tok.Text == "bool" || tok.Text == "int" || tok.Text == "float" ||
                    tok.Text == "string")
                {
                    return ToColorU32(colors.Keyword);
                }
                if (Una::Lexer::IsTypeKeyword(tok.Text) || Una::ApiCatalog::IsKnownNamespace(tok.Text))
                {
                    return ToColorU32(colors.Type);
                }
                if (tok.Text == "self" || tok.Text == "transform")
                {
                    return ToColorU32(colors.Member);
                }
                if (tok.Text == "GetComponent" || tok.Text == "HasComponent" || tok.Text == "AddComponent")
                {
                    return ToColorU32(colors.Function);
                }
                if (index + 1 < tokens.size() && tokens[index + 1].Kind == Una::TokenKind::LParen)
                {
                    return ToColorU32(colors.Function);
                }
                if (index > 0 && tokens[index - 1].Kind == Una::TokenKind::Dot)
                {
                    return ToColorU32(colors.Member);
                }
                return ToColorU32(colors.Text);
            }

            default:
                return ToColorU32(colors.Text);
        }
    }

    const char* GetCompletionKindBadge(Una::CompletionKind kind, ImU32& outBadgeColor)
    {
        switch (kind)
        {
            case Una::CompletionKind::Component:
                outBadgeColor = IM_COL32(78, 201, 176, 255);
                return "Comp";

            case Una::CompletionKind::Type:
                outBadgeColor = IM_COL32(86, 156, 214, 255);
                return "Type";

            case Una::CompletionKind::Namespace:
                outBadgeColor = IM_COL32(78, 201, 176, 255);
                return "NS";

            case Una::CompletionKind::Function:
            case Una::CompletionKind::Method:
                outBadgeColor = IM_COL32(220, 220, 170, 255);
                return "Fn";

            case Una::CompletionKind::Field:
            case Una::CompletionKind::Variable:
                outBadgeColor = IM_COL32(156, 220, 254, 255);
                return "Prop";

            case Una::CompletionKind::Constant:
                outBadgeColor = IM_COL32(181, 206, 168, 255);
                return "Const";

            case Una::CompletionKind::Attribute:
                outBadgeColor = IM_COL32(220, 190, 110, 255);
                return "Attr";

            default:
                outBadgeColor = IM_COL32(216, 160, 223, 255);
                return "Key";
        }
    }

    void UpdateCompletionCandidates()
    {
        s_State.CompletionOpen = false;
        if (s_State.SelectionStart != s_State.SelectionEnd)
        {
            return;
        }
        auto& matches = s_State.FilteredCompletions;
        matches.Update(s_State.Buffer, static_cast<size_t>(std::max(0, s_State.CursorBytePos)),
                       s_State.HighlightTokens, s_State.ForceOpenCompletion);
        if (s_State.DismissedAtCurrentToken && s_State.DismissedTokenStart == matches.ReplaceStart &&
            !s_State.ForceOpenCompletion)
        {
            return;
        }
        s_State.DismissedAtCurrentToken = false;
        s_State.CompletionOpen = !matches.empty();
        s_State.SelectedCompletionIndex = 0;
        s_State.ScrollToSelection = true;
    }

    int EditorInputCallback(ImGuiInputTextCallbackData* data)
    {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            s_State.Buffer.resize(static_cast<size_t>(data->BufTextLen));
            data->Buf = s_State.Buffer.data();
            return 0;
        }

        if (data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
        {
            if (!s_State.CompletionOpen)
            {
                data->InsertChars(data->CursorPos, "    ");
            }
            return 0;
        }

        if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways || data->EventFlag == ImGuiInputTextFlags_CallbackEdit)
        {
            if (s_State.PendingJumpByteOffset >= 0)
            {
                const int clamped = std::clamp(s_State.PendingJumpByteOffset, 0, data->BufTextLen);
                data->CursorPos = clamped;
                data->SelectionStart = clamped;
                data->SelectionEnd = clamped;
                s_State.PendingJumpByteOffset = -1;
            }

            if (!s_State.PendingInsertSnippet.empty())
            {
                const int pos = std::clamp(data->CursorPos, 0, data->BufTextLen);
                data->InsertChars(pos, s_State.PendingInsertSnippet.c_str());
                s_State.PendingInsertSnippet.clear();
            }

            const auto& matches = s_State.FilteredCompletions;
            // Do not apply stale popup offsets after a paste, IME commit, selection or document change.
            if (s_State.PendingAcceptCompletion && s_State.CompletionOpen && s_State.SelectedCompletionIndex >= 0 &&
                s_State.SelectedCompletionIndex < static_cast<int>(matches.size()) &&
                data->CursorPos == s_State.CursorBytePos && !data->HasSelection() &&
                matches.ReplaceEnd <= s_State.Buffer.size() &&
                std::string_view(data->Buf, static_cast<size_t>(data->BufTextLen)) == s_State.Buffer)
            {
                const auto insertion =
                    matches.Insertion(static_cast<size_t>(s_State.SelectedCompletionIndex), s_State.Buffer);
                const int start = static_cast<int>(matches.ReplaceStart);
                if (matches.ReplaceEnd > matches.ReplaceStart)
                {
                    data->DeleteChars(start, static_cast<int>(matches.ReplaceEnd - matches.ReplaceStart));
                }
                data->InsertChars(start, insertion.c_str());
                s_State.ForceOpenCompletion = false;
                s_State.CompletionOpen = false;
                // Keep chaining into a new token after '::', '<' or '.', but don't reopen on the accepted name.
                s_State.DismissedAtCurrentToken = true;
                s_State.DismissedTokenStart = matches.ReplaceStart;
            }

            s_State.PendingAcceptCompletion = false;
            s_State.CursorBytePos = data->CursorPos;
            s_State.SelectionStart = data->SelectionStart;
            s_State.SelectionEnd = data->SelectionEnd;

            // ImGui hasn't copied the new text to Buffer yet. Compare after snippet/completion
            // edits, in whole blocks so a partial block is always re-lexed. Never trust the caret
            // alone: undo, IME and paste can replace bytes anywhere before it.
            if ((data->EventFlag == ImGuiInputTextFlags_CallbackEdit || data->BufDirty) &&
                data->UserData && data->Buf != s_State.Buffer.data())
            {
                constexpr size_t block = 1024;
                const size_t limit = std::min(s_State.Buffer.size(), static_cast<size_t>(data->BufTextLen));
                size_t prefix = 0;
                while (prefix + block <= limit &&
                       std::memcmp(s_State.Buffer.data() + prefix, data->Buf + prefix, block) == 0)
                {
                    prefix += block;
                }
                *static_cast<size_t*>(data->UserData) = prefix;
            }
        }
        return 0;
    }

    bool SaveCurrentCodeToFile(bool forceSaveAs)
    {
        std::filesystem::path targetPath = s_State.StandaloneFilePath;
        if (targetPath.empty() && s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            const auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            if (!comp.AssetPath.empty())
            {
                targetPath = std::filesystem::u8path(comp.AssetPath);
            }
        }

        const auto original = targetPath;
        const bool chosePath = forceSaveAs || targetPath.empty();
        if (chosePath)
        {
            std::filesystem::path chosenPath;
            if (!ProceduralIO::SaveFileDialog(kUnaFileFilter, L"una", L"NewScript.una", chosenPath))
            {
                return false;
            }
            targetPath = chosenPath;
        }

        if (!ScriptSystem::IsUnaBlueprintPath(targetPath) && !CanSaveCodeSpaceTarget(targetPath, original, chosePath))
        {
            s_State.StatusMessage = "外部で変更されたか、ファイルを確認できないため保存しませんでした。別名保存で編集内容を残せます。";
            ImGuiManager::AddLog("%s", s_State.StatusMessage.c_str());
            return false;
        }
        if (s_State.Buffer.size() > kMaxCodeSpaceScriptBytes)
        {
            s_State.StatusMessage = "UNA スクリプトのサイズが 16 MiB を超えています";
            return false;
        }
        std::error_code pathError;
        const auto absolute = std::filesystem::absolute(targetPath, pathError);
        if (pathError)
        {
            s_State.StatusMessage = "UNA スクリプトの保存先を確認できません";
            return false;
        }

        std::string saveError;
        if (ScriptSystem::SaveSourceToFile(absolute, s_State.Buffer, saveError))
        {
            s_State.DiskSnapshot = CodeSpaceDiskSnapshot{absolute, s_State.Buffer};
            std::error_code relErr;
            const std::filesystem::path relative =
                std::filesystem::relative(absolute, std::filesystem::current_path(relErr), relErr);
            const std::string displayPath =
                CodePathUtf8(!relErr && !relative.empty() ? relative : absolute);

            if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
                ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
            {
                auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
                comp.AssetPath = displayPath;
                comp.SyncWithAsset = true;
                comp.SourceCode = s_State.Buffer;
                ScriptSystem::EnsureCompiled(s_State.BoundEntity, comp, true);
            }
            else
            {
                s_State.StandaloneFilePath = targetPath;
                if (s_State.StandaloneCompileAfter > 0.0)
                {
                    CompileStandalone();
                }
            }
            s_State.BufferDirty = false;
            RememberWatchedFileTime();
            s_State.StatusMessage = "保存完了: " + displayPath;
            ImGuiManager::AddLog("UNA Script 保存: %s", displayPath.c_str());
            return true;
        }
        else
        {
            s_State.StatusMessage = saveError;
            ImGuiManager::AddLog("UNA Script 保存失敗: %s", saveError.c_str());
        }
        return false;
    }

    void OpenCurrentCodeInVisualStudio()
    {
        // Visual Studio はディスク上のファイルを開くので、未保存の編集があれば先に保存する
        if ((s_State.BufferDirty || GetCurrentTargetFilePath().empty()) && !SaveCurrentCodeToFile(false))
        {
            return;
        }
        const std::filesystem::path path = GetCurrentTargetFilePath();
        if (path.empty())
        {
            s_State.StatusMessage = ".una ファイルに保存してから開いてください";
            return;
        }
        s_State.StatusMessage = UnaCodeSpaceWindow::OpenInVisualStudio(path)
                                    ? "Visual Studio 2026 で開きました（保存すると自動で読み込み直します）"
                                    : "Visual Studio 2026 を起動できませんでした";
    }

    void DrawToolbar()
    {
        // Target entity / file selector
        std::string currentTargetLabel = "スタンドアロン編集";
        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            std::string entName = World::GetEntityName(s_State.BoundEntity);
            if (entName.empty())
            {
                entName = "Entity";
            }
            currentTargetLabel = entName + " (#" + std::to_string(s_State.BoundEntity) + ")";
        }
        else if (!s_State.StandaloneFilePath.empty())
        {
            currentTargetLabel = s_State.StandaloneFilePath.filename().generic_string();
        }

        const float toolbarWidth = (std::max)(1.0f, ImGui::GetContentRegionAvail().x);
        ImGui::SetNextItemWidth((std::min)(210.0f, toolbarWidth));
        if (ImGui::BeginCombo("##UnaTargetCombo", currentTargetLabel.c_str()))
        {
            const auto& entities = ComponentManager::GetDenseEntities<ScriptComponent>();
            for (EntityID ent : entities)
            {
                if (!Registry::IsAlive(ent))
                {
                    continue;
                }
                std::string label = World::GetEntityName(ent);
                if (label.empty())
                {
                    label = "Entity";
                }
                label += " (#" + std::to_string(ent) + ")";
                const bool selected = (s_State.BoundEntity == ent);
                if (ImGui::Selectable(label.c_str(), selected))
                {
                    UnaCodeSpaceWindow::OpenForEntity(ent);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("編集対象の ScriptComponent オブジェクトを切り替えます");

        // ボタンの実幅で改行する。単体でも収まらない場合は操作領域を残し、全文をホバーで補う。
        const auto toolbarButton = [](const char* label)
        {
            const float width = ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x;
            EditorWidgets::SameLineIfFits(width);
            if (width <= ImGui::GetContentRegionAvail().x)
            {
                return ImGui::Button(label);
            }
            const bool pressed = ImGui::Button(label, ImVec2(-FLT_MIN, 0.0f));
            ImGui::SetItemTooltip("%s", label);
            return pressed;
        };
        if (toolbarButton("コンパイル (F7)"))
        {
            RefreshSyntaxAndCompileCache(true);
            s_State.StatusMessage = s_State.CompileOk ? "ビルド成功" : "コンパイルエラーがあります";
        }

        if (toolbarButton("保存 (Ctrl+S)"))
        {
            SaveCurrentCodeToFile(false);
        }

        if (toolbarButton("別名保存..."))
        {
            SaveCurrentCodeToFile(true);
        }

        if (toolbarButton("Visual Studio で開く"))
        {
            OpenCurrentCodeInVisualStudio();
        }
        ImGui::SetItemTooltip("Visual Studio 2026 で開きます。UNA 拡張（tools/UnaLanguage）を入れると補完・エラー表示が使えます。\n"
                              "Visual Studio で保存すると、エンジン側が自動で読み込み直します");

        if (toolbarButton(".una を開く..."))
        {
            std::filesystem::path chosen;
            if (ProceduralIO::OpenFileDialog(kUnaFileFilter, chosen))
            {
                std::string loaded;
                std::string err;
                std::optional<CodeSpaceDiskSnapshot> snapshot;
                if (ReadCodeSpaceSource(chosen, loaded, err, snapshot))
                {
                    s_State.Buffer = std::move(loaded);
                    s_State.DiskSnapshot = std::move(snapshot);
                    s_State.BufferDirty = false;
                    s_State.HighlightedHash = 0;
                    if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
                        ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
                    {
                        std::error_code relErr;
                        const auto rel =
                            std::filesystem::relative(chosen, std::filesystem::current_path(relErr), relErr);
                        auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
                        comp.AssetPath = CodePathUtf8(!relErr && !rel.empty() ? rel : chosen);
                        comp.SyncWithAsset = true;
                    }
                    else
                    {
                        s_State.StandaloneFilePath = chosen;
                    }
                    RememberWatchedFileTime();
                    RefreshSyntaxAndCompileCache(true);
                }
                else
                {
                    s_State.StatusMessage = err;
                }
            }
        }

        if (toolbarButton("テンプレート..."))
        {
            ImGui::OpenPopup("UnaTemplatePopup");
        }
        if (ImGui::BeginPopup("UnaTemplatePopup"))
        {
            ImGui::TextDisabled("UNA サンプルテンプレート");
            ImGui::Separator();
            for (const auto& tmpl : Una::ApiCatalog::GetTemplates())
            {
                if (ImGui::MenuItem(tmpl.Title.c_str()))
                {
                    s_State.Buffer = tmpl.Code;
                    s_State.HighlightedHash = 0;
                    s_State.PendingJumpByteOffset = 0;
                    RefreshSyntaxAndCompileCache(true);
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", tmpl.Description.c_str());
                }
            }
            ImGui::EndPopup();
        }

        const bool isPlaying = ProjectManager::IsPlaying();
        if (toolbarButton(isPlaying ? "■ 停止" : "▶ 再生テスト"))
        {
            RefreshSyntaxAndCompileCache(true);
            ProjectManager::TogglePlay();
        }

        if (toolbarButton("表示設定..."))
        {
            ImGui::OpenPopup("UnaAppearancePopup");
        }
        ImGui::SetItemTooltip("コードの文字色・背景色・シンタックスハイライト・フォント・文字サイズを変更します");
        if (ImGui::BeginPopup("UnaAppearancePopup"))
        {
            ImGui::TextDisabled("コードエディターの表示設定（エディター設定にも同じ項目があります）");
            EditorPreferences::DrawCodeEditorSettingsContent();
            ImGui::EndPopup();
        }

        EditorWidgets::NextCheckboxOnRow("API 辞書");
        ImGui::Checkbox("API 辞書", &s_State.ShowApiSidebar);
        if (ImGui::GetItemRectSize().x > toolbarWidth)
        {
            ImGui::SetItemTooltip("API 辞書");
        }

        char badge[96]{};
        ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (s_State.StandaloneCompileAfter > 0.0)
        {
            std::snprintf(badge, sizeof(badge), "診断待ち…");
        }
        else if (s_State.CompileOk)
        {
            color = ImVec4(0.40f, 0.88f, 0.56f, 1.0f);
            std::snprintf(badge, sizeof(badge), "● 正常 (%.2f ms)", s_State.LastCompileMs);
        }
        else
        {
            color = ImVec4(0.95f, 0.42f, 0.44f, 1.0f);
            std::snprintf(badge, sizeof(badge), "● エラー %zu 件", s_State.LiveDiagnostics.size());
        }
        EditorWidgets::SameLineIfFits(ImGui::CalcTextSize(badge).x);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(color, "%s", badge);
        ImGui::PopTextWrapPos();
    }

    // InputTextMultiline が内部で作る子ウィンドウを探す。
    // 子ウィンドウの ID はウィジェット ID ではなく「親の名前/ラベル_ID」の名前から作られるため、名前で引く。
    ImGuiWindow* FindMultilineInputChildWindow(const char* label, ImGuiID widgetId)
    {
        const ImGuiWindow* parent = ImGui::GetCurrentWindow();
        char childName[512]{};
        std::snprintf(childName, sizeof(childName), "%s/%s_%08X", parent->Name, label, widgetId);
        return ImGui::FindWindowByName(childName);
    }

    void DrawCodeEditorPane(float editorHeight)
    {
        const auto& codeSettings = EditorPreferences::Get().CodeEditor;
        // コード部分（行番号・本文・カーソル）だけ、設定したフォントとサイズで描く
        ImGui::PushFont(EditorPreferences::CodeEditorFont(), codeSettings.FontSize);

        const float fontSize = ImGui::GetFontSize();
        const float gutterWidth = (std::max)(48.0f, ImGui::CalcTextSize("00000").x + 16.0f);
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float totalWidth = (std::max)(avail.x, 120.0f);
        const float codeWidth = (std::max)(totalWidth - gutterWidth, 80.0f);
        const ImGuiStyle& style = ImGui::GetStyle();
        const ImVec4 codeBackground = codeSettings.Background;
        // 行番号の帯は本文の背景より少し明るくして境界を分かりやすくする
        const ImVec4 gutterBackground(codeBackground.x + (1.0f - codeBackground.x) * 0.04f,
                                      codeBackground.y + (1.0f - codeBackground.y) * 0.04f,
                                      codeBackground.z + (1.0f - codeBackground.z) * 0.04f, 1.0f);

        ImGui::BeginGroup();

        // Reserve left gutter rect
        const ImVec2 gutterMin = ImGui::GetCursorScreenPos();
        const ImVec2 gutterMax = ImVec2(gutterMin.x + gutterWidth, gutterMin.y + editorHeight);
        ImGui::InvisibleButton("##UnaGutter", ImVec2(gutterWidth, editorHeight));
        ImDrawList* parentDrawList = ImGui::GetWindowDrawList();
        parentDrawList->AddRectFilled(gutterMin, gutterMax, ImGui::ColorConvertFloat4ToU32(gutterBackground));
        parentDrawList->AddLine(ImVec2(gutterMax.x - 1.0f, gutterMin.y), ImVec2(gutterMax.x - 1.0f, gutterMax.y),
                                IM_COL32(52, 58, 70, 255));

        ImGui::SameLine(0.0f, 0.0f);

        const ImGuiID editorWidgetId = ImGui::GetID("##UnaCodeSourceInput");
        const bool editorActive = (ImGui::GetActiveID() == editorWidgetId);
        ImGuiIO& io = ImGui::GetIO();

        // Intercept IntelliSense navigation keys BEFORE InputTextMultiline consumes them
        if (editorActive)
        {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Space, false))
            {
                s_State.ForceOpenCompletion = true;
                s_State.DismissedAtCurrentToken = false;
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
            {
                SaveCurrentCodeToFile(io.KeyShift);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F7, false))
            {
                RefreshSyntaxAndCompileCache(true);
            }
            if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && ImGui::IsKeyPressed(ImGuiKey_F4, false))
            {
                if (s_State.StandaloneCompileAfter > 0.0)
                {
                    CompileStandalone();
                }
                JumpToDiagnostic(io.KeyShift);
            }
            if (!io.KeyCtrl && !io.KeyAlt && !io.KeySuper && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F12, false))
            {
                Una::CodeSpace::DefinitionSpan span{};
                const size_t cursor = static_cast<size_t>(std::max(0, s_State.CursorBytePos));
                if (Una::CodeSpace::FindDefinition(s_State.Buffer, cursor, span))
                {
                    s_State.CompletionOpen = false;
                    s_State.PendingAcceptCompletion = false;
                    s_State.PendingJumpByteOffset = static_cast<int>(span.StartOffset);
                    s_State.StatusMessage = "定義へ移動: " + s_State.Buffer.substr(span.StartOffset, span.Length);
                }
                else
                {
                    s_State.StatusMessage = "このファイル内に定義が見つかりません";
                }
            }

            if (s_State.CompletionOpen && !s_State.FilteredCompletions.empty())
            {
                const ImGuiID interceptOwner = ImGui::GetID("##UnaCompletionKeyInterceptor");
                const int count = static_cast<int>(s_State.FilteredCompletions.size());

                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
                {
                    s_State.SelectedCompletionIndex = (s_State.SelectedCompletionIndex + 1) % count;
                    s_State.ScrollToSelection = true;
                    ImGui::SetKeyOwner(ImGuiKey_DownArrow, interceptOwner, ImGuiInputFlags_LockThisFrame);
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
                {
                    s_State.SelectedCompletionIndex = (s_State.SelectedCompletionIndex - 1 + count) % count;
                    s_State.ScrollToSelection = true;
                    ImGui::SetKeyOwner(ImGuiKey_UpArrow, interceptOwner, ImGuiInputFlags_LockThisFrame);
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
                {
                    s_State.CompletionOpen = false;
                    s_State.ForceOpenCompletion = false;
                    s_State.DismissedAtCurrentToken = true;
                    s_State.DismissedTokenStart = s_State.FilteredCompletions.ReplaceStart;
                    ImGui::SetKeyOwner(ImGuiKey_Escape, interceptOwner, ImGuiInputFlags_LockThisFrame);
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_Tab, false) ||
                         (!io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
                {
                    s_State.PendingAcceptCompletion = true;
                    ImGui::SetKeyOwner(ImGuiKey_Tab, interceptOwner, ImGuiInputFlags_LockThisFrame);
                    ImGui::SetKeyOwner(ImGuiKey_Enter, interceptOwner, ImGuiInputFlags_LockThisFrame);
                    for (int n = io.InputQueueCharacters.Size - 1; n >= 0; --n)
                    {
                        const ImWchar ch = io.InputQueueCharacters[n];
                        if (ch == '\t' || ch == '\r' || ch == '\n')
                        {
                            io.InputQueueCharacters.erase(io.InputQueueCharacters.Data + n);
                        }
                    }
                }
            }
        }
        else if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        {
            s_State.CompletionOpen = false;
        }

        if (s_State.PendingFocusEditor)
        {
            ImGui::SetKeyboardFocusHere();
            s_State.PendingFocusEditor = false;
        }

        if (s_State.Buffer.capacity() < 4096)
        {
            s_State.Buffer.reserve(4096);
        }

        // Push dark code background and transparent raw text so our colored syntax overlay draws crisply
        ImGui::PushStyleColor(ImGuiCol_FrameBg, codeBackground);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, ImVec4(0.18f, 0.36f, 0.62f, 0.55f));

        const ImGuiInputTextFlags inputFlags = ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CallbackAlways |
                                               ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackEdit;
        const int previousCursor = s_State.CursorBytePos;
        size_t unchangedBytes = 0;
        const bool textChanged =
            ImGui::InputTextMultiline("##UnaCodeSourceInput", s_State.Buffer.data(), s_State.Buffer.capacity() + 1,
                                      ImVec2(codeWidth, editorHeight), inputFlags, EditorInputCallback, &unchangedBytes);

        ImGui::PopStyleColor(3);

        const ImVec2 editorMin = ImGui::GetItemRectMin();
        const ImVec2 editorMax = ImGui::GetItemRectMax();

        if (textChanged)
        {
            s_State.BufferDirty = true;
            s_State.ForceOpenCompletion = false;
            RefreshSyntaxAndCompileCache(false, true, unchangedBytes);
        }
        else if (s_State.HighlightedHash == 0)
        {
            RefreshSyntaxAndCompileCache(false);
        }
        else if (s_State.StandaloneCompileAfter > 0.0 && ImGui::GetTime() >= s_State.StandaloneCompileAfter)
        {
            CompileStandalone();
        }

        OffsetToLineColumn(s_State.LineStartOffsets, static_cast<size_t>(std::max(0, s_State.CursorBytePos)),
                           s_State.CurrentLine, s_State.CurrentColumn);

        // Reuse the current results on idle, scroll and arrow-selection frames.
        if (textChanged || s_State.ForceOpenCompletion ||
            (s_State.CompletionOpen && (previousCursor != s_State.CursorBytePos ||
                                        s_State.SelectionStart != s_State.SelectionEnd)))
        {
            UpdateCompletionCandidates();
            s_State.ForceOpenCompletion = false;
        }

        // Read exact scroll offsets from ImGui's internal multiline child window & input state
        float scrollX = 0.0f;
        float scrollY = 0.0f;
        ImVec2 scrollbarSizes = {0.0f, 0.0f};
        ImDrawList* codeDrawList = parentDrawList;

        if (ImGuiWindow* innerWindow = FindMultilineInputChildWindow("##UnaCodeSourceInput", editorWidgetId))
        {
            scrollY = innerWindow->Scroll.y;
            scrollbarSizes = innerWindow->ScrollbarSizes;
            codeDrawList = innerWindow->DrawList;
        }
        if (ImGuiInputTextState* inputState = ImGui::GetInputTextState(editorWidgetId))
        {
            scrollX = inputState->Scroll.x;
        }

        const float textOriginX = editorMin.x + style.FramePadding.x - scrollX;
        const float textOriginY = editorMin.y + style.FramePadding.y - scrollY;
        const ImVec2 clipMin = editorMin;
        const ImVec2 clipMax = ImVec2(editorMax.x - scrollbarSizes.x, editorMax.y - scrollbarSizes.y);

        const int totalLines = static_cast<int>(s_State.LineStartOffsets.size());
        const int firstVisibleLine = std::max(1, static_cast<int>((scrollY - fontSize) / fontSize) + 1);
        const int lastVisibleLine =
            std::min(totalLines, static_cast<int>((scrollY + editorHeight + fontSize) / fontSize) + 1);

        // 1. Draw current line highlight & diagnostic error line highlights + gutter line numbers
        parentDrawList->PushClipRect(gutterMin, gutterMax, true);
        codeDrawList->PushClipRect(clipMin, clipMax, true);

        if (s_State.CurrentLine >= firstVisibleLine && s_State.CurrentLine <= lastVisibleLine)
        {
            const float lineY = textOriginY + static_cast<float>(s_State.CurrentLine - 1) * fontSize;
            codeDrawList->AddRectFilled(ImVec2(clipMin.x, lineY), ImVec2(clipMax.x, lineY + fontSize),
                                        IM_COL32(42, 50, 66, 110));
        }

        for (const auto& diag : s_State.LiveDiagnostics)
        {
            if (diag.Line >= firstVisibleLine && diag.Line <= lastVisibleLine)
            {
                const float errY = textOriginY + static_cast<float>(diag.Line - 1) * fontSize;
                codeDrawList->AddRectFilled(ImVec2(clipMin.x, errY), ImVec2(clipMax.x, errY + fontSize),
                                            IM_COL32(165, 40, 48, 75));
                parentDrawList->AddCircleFilled(ImVec2(gutterMin.x + 8.0f, errY + fontSize * 0.5f), 3.5f,
                                                IM_COL32(240, 82, 88, 255));
            }
        }

        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            const auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            if (comp.Runtime && comp.Runtime->HasRuntimeError)
            {
                const int rLine = comp.Runtime->RuntimeErrorLine;
                if (rLine >= firstVisibleLine && rLine <= lastVisibleLine)
                {
                    const float errY = textOriginY + static_cast<float>(rLine - 1) * fontSize;
                    codeDrawList->AddRectFilled(ImVec2(clipMin.x, errY), ImVec2(clipMax.x, errY + fontSize),
                                                IM_COL32(180, 65, 30, 90));
                    parentDrawList->AddCircleFilled(ImVec2(gutterMin.x + 8.0f, errY + fontSize * 0.5f), 3.5f,
                                                    IM_COL32(255, 140, 60, 255));
                }
            }
        }

        for (int lineNum = firstVisibleLine; lineNum <= lastVisibleLine; ++lineNum)
        {
            const float y = textOriginY + static_cast<float>(lineNum - 1) * fontSize;
            char numBuf[16]{};
            std::snprintf(numBuf, sizeof(numBuf), "%d", lineNum);
            const ImVec2 numSize = ImGui::CalcTextSize(numBuf);
            const ImU32 lineCol = ImGui::ColorConvertFloat4ToU32(
                (lineNum == s_State.CurrentLine) ? codeSettings.CurrentLineNumber : codeSettings.LineNumber);
            parentDrawList->AddText(ImVec2(gutterMax.x - 8.0f - numSize.x, y), lineCol, numBuf);
        }

        // 2. Draw syntax-highlighted tokens over visible lines
        const char* rawBase = s_State.Buffer.c_str();
        const size_t rawSize = s_State.Buffer.size();

        const size_t visibleStart = LineToByteOffset(s_State.LineStartOffsets, firstVisibleLine);
        const size_t visibleEnd = lastVisibleLine < totalLines
            ? s_State.LineStartOffsets[static_cast<size_t>(lastVisibleLine)] : rawSize;
        const size_t firstToken = Una::CodeSpace::FirstTokenAtOrAfter(s_State.HighlightTokens, visibleStart);
        for (size_t tokIdx = firstToken; tokIdx < s_State.HighlightTokens.size(); ++tokIdx)
        {
            const Una::Token& tok = s_State.HighlightTokens[tokIdx];
            if (tok.StartOffset >= visibleEnd || tok.Kind == Una::TokenKind::EndOfFile)
            {
                break;
            }

            // Multi-line block comments can span several lines; draw each line slice cleanly
            const size_t endOffset = std::min(tok.StartOffset + tok.Length, visibleEnd);
            const ImU32 color = ClassifyTokenColor(s_State.HighlightTokens, tokIdx);

            int tokenLine = std::max(tok.Line, firstVisibleLine);
            size_t sliceStart = std::max(tok.StartOffset, visibleStart);
            while (sliceStart < endOffset)
            {
                size_t sliceEnd = sliceStart;
                while (sliceEnd < endOffset && rawBase[sliceEnd] != '\n')
                {
                    ++sliceEnd;
                }

                if (tokenLine >= firstVisibleLine && tokenLine <= lastVisibleLine && sliceEnd > sliceStart)
                {
                    const size_t lineByteStart = s_State.LineStartOffsets[static_cast<size_t>(tokenLine - 1)];
                    const float xOffset = ImGui::CalcTextSize(rawBase + lineByteStart, rawBase + sliceStart).x;
                    const float drawX = textOriginX + xOffset;
                    const float drawY = textOriginY + static_cast<float>(tokenLine - 1) * fontSize;
                    codeDrawList->AddText(ImVec2(drawX, drawY), color, rawBase + sliceStart, rawBase + sliceEnd);
                }

                sliceStart = sliceEnd + 1;
                ++tokenLine;
            }
        }

        // Compute screen position of blinking caret for IntelliSense popup placement
        {
            const int curLineIdx = std::clamp(s_State.CurrentLine - 1, 0, std::max(0, totalLines - 1));
            const size_t lineStart = s_State.LineStartOffsets[static_cast<size_t>(curLineIdx)];
            const size_t safeCursor =
                std::clamp(static_cast<size_t>(std::max(0, s_State.CursorBytePos)), lineStart, rawSize);
            const float caretX = textOriginX + ImGui::CalcTextSize(rawBase + lineStart, rawBase + safeCursor).x;
            const float caretY = textOriginY + static_cast<float>(curLineIdx) * fontSize;
            s_State.CaretScreenPos = ImVec2(std::clamp(caretX, clipMin.x, clipMax.x - 40.0f),
                                            std::clamp(caretY + fontSize + 4.0f, clipMin.y, clipMax.y + 8.0f));
        }

        // Draw blinking visible caret on top of colored text when active (since transparent text hides default caret
        // color!)
        if (editorActive)
        {
            if (ImGuiInputTextState* inputState = ImGui::GetInputTextState(editorWidgetId))
            {
                const bool cursorVisible =
                    (inputState->CursorAnim <= 0.0f) || (std::fmod(inputState->CursorAnim, 1.20f) <= 0.80f);
                if (cursorVisible)
                {
                    const int curLineIdx = std::clamp(s_State.CurrentLine - 1, 0, std::max(0, totalLines - 1));
                    const size_t lineStart = s_State.LineStartOffsets[static_cast<size_t>(curLineIdx)];
                    const size_t safeCursor =
                        std::clamp(static_cast<size_t>(std::max(0, s_State.CursorBytePos)), lineStart, rawSize);
                    const float cx = textOriginX + ImGui::CalcTextSize(rawBase + lineStart, rawBase + safeCursor).x;
                    const float cy = textOriginY + static_cast<float>(curLineIdx) * fontSize;
                    codeDrawList->AddLine(ImVec2(cx, cy), ImVec2(cx, cy + fontSize),
                                          ImGui::ColorConvertFloat4ToU32(codeSettings.Text), 1.5f);
                }
            }
        }

        codeDrawList->PopClipRect();
        parentDrawList->PopClipRect();

        ImGui::EndGroup();
        ImGui::PopFont();
    }

    void DrawIntelliSensePopup()
    {
        if (!s_State.CompletionOpen || s_State.FilteredCompletions.empty())
        {
            return;
        }

        ImGui::SetNextWindowPos(s_State.CaretScreenPos, ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 80.0f), ImVec2(540.0f, 320.0f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.11f, 0.12f, 0.15f, 0.98f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.30f, 0.52f, 0.78f, 0.85f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));

        const ImGuiWindowFlags popupFlags = ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoFocusOnAppearing |
                                            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings |
                                            ImGuiWindowFlags_AlwaysAutoResize;

        if (ImGui::Begin("##UnaIntelliSensePopup", nullptr, popupFlags))
        {
            const size_t maxVisibleRows = 8;
            const size_t itemCount = s_State.FilteredCompletions.size();
            const float rowHeight = ImGui::GetTextLineHeightWithSpacing();
            const float listHeight = static_cast<float>((std::min)(itemCount, maxVisibleRows)) * rowHeight + 6.0f;

            ImGui::BeginChild("##UnaCompletionList", ImVec2(460.0f, listHeight), false);
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(itemCount), rowHeight);
            if (s_State.ScrollToSelection)
            {
                clipper.IncludeItemByIndex(s_State.SelectedCompletionIndex);
            }
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const auto& item = s_State.FilteredCompletions[i];
                    const bool isSelected = (i == s_State.SelectedCompletionIndex);

                    ImGui::PushID(i);
                    ImU32 badgeColor = 0;
                    const char* badgeText = GetCompletionKindBadge(item.Kind, badgeColor);

                    ImGui::PushStyleColor(ImGuiCol_Text, badgeColor);
                    ImGui::Text("[%s]", badgeText);
                    ImGui::PopStyleColor();
                    ImGui::SameLine(58.0f);

                    if (ImGui::Selectable(item.Label.c_str(), isSelected))
                    {
                        s_State.SelectedCompletionIndex = i;
                        s_State.PendingAcceptCompletion = true;
                        s_State.PendingFocusEditor = true;
                    }
                    if (isSelected && s_State.ScrollToSelection)
                    {
                        ImGui::SetScrollHereY();
                    }
                    ImGui::PopID();
                }
            }
            s_State.ScrollToSelection = false;
            ImGui::EndChild();

            if (s_State.SelectedCompletionIndex >= 0 && s_State.SelectedCompletionIndex < static_cast<int>(itemCount))
            {
                const auto& active = s_State.FilteredCompletions[static_cast<size_t>(s_State.SelectedCompletionIndex)];
                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.55f, 0.82f, 0.98f, 1.0f), "%s", active.Detail.c_str());
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 455.0f);
                ImGui::TextDisabled("%s", active.Description.c_str());
                ImGui::PopTextWrapPos();
                ImGui::TextDisabled("↑↓: 選択   Tab / Enter: 確定   Esc: 閉じる");
            }
        }
        ImGui::End();

        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
    }

    void DrawApiReferenceSidebar(float height)
    {
        ImGui::BeginChild("##UnaApiSidebar", ImVec2(250.0f, height), ImGuiChildFlags_Borders);
        ImGui::TextUnformatted("UNA エンジン API 辞書");
        ImGui::TextDisabled("クリックでカーソル位置へ挿入");
        ImGui::Separator();

        auto drawInsertableRow = [](const char* label, const char* insertCode, const char* desc) {
            if (ImGui::Selectable(label))
            {
                s_State.PendingInsertSnippet = insertCode;
                s_State.PendingFocusEditor = true;
            }
            if (ImGui::IsItemHovered() && desc && desc[0] != '\0')
            {
                ImGui::SetTooltip("%s", desc);
            }
        };

        if (ImGui::CollapsingHeader("ライフサイクル & 変数公開", ImGuiTreeNodeFlags_DefaultOpen))
        {
            drawInsertableRow("@editable float", "@editable(0.0f, 10.0f)\nfloat Speed = 5.0f;\n",
                              "インスペクターにスライダー付き変数を公開します");
            drawInsertableRow("@color public float4", "@color\npublic float4 Tint = float4(1.0f, 1.0f, 1.0f, 1.0f);\n",
                              "インスペクターにカラーピッカーを公開します");
            drawInsertableRow("void OnStart()", "void OnStart()\n{\n    \n}\n", "再生開始時に1度だけ実行されます");
            drawInsertableRow("void OnUpdate(float dt)", "void OnUpdate(float dt)\n{\n    \n}\n",
                              "毎フレーム実行されます");
            drawInsertableRow("void OnDestroy()", "void OnDestroy()\n{\n    \n}\n", "再生停止時に実行されます");
        }

        if (ImGui::CollapsingHeader("物理コールバック (Unity風)", ImGuiTreeNodeFlags_DefaultOpen))
        {
            drawInsertableRow("void OnFixedUpdate(float dt)", "void OnFixedUpdate(float dt)\n{\n    \n}\n",
                              "物理の固定ステップごとに実行されます（Unity の FixedUpdate）");
            drawInsertableRow("void OnCollisionEnter(...)",
                              "void OnCollisionEnter(Entity other, float3 point, float3 normal)\n{\n    \n}\n",
                              "ぶつかり始めたときに実行されます（normal は相手から自分へ向かう向き）");
            drawInsertableRow("void OnCollisionStay(Entity other)",
                              "void OnCollisionStay(Entity other)\n{\n    \n}\n", "ぶつかっている間、毎ステップ実行されます");
            drawInsertableRow("void OnCollisionExit(Entity other)",
                              "void OnCollisionExit(Entity other)\n{\n    \n}\n", "離れたときに実行されます");
            drawInsertableRow("void OnTriggerEnter(Entity other)", "void OnTriggerEnter(Entity other)\n{\n    \n}\n",
                              "Is Trigger のコライダーと重なり始めたときに実行されます");
            drawInsertableRow("void OnTriggerStay(Entity other)", "void OnTriggerStay(Entity other)\n{\n    \n}\n",
                              "Is Trigger のコライダーと重なっている間、毎ステップ実行されます");
            drawInsertableRow("void OnTriggerExit(Entity other)", "void OnTriggerExit(Entity other)\n{\n    \n}\n",
                              "Is Trigger のコライダーとの重なりが終わったときに実行されます");
        }

        if (ImGui::CollapsingHeader("コンポーネント取得 (Verse/Unity風)", ImGuiTreeNodeFlags_DefaultOpen))
        {
            drawInsertableRow("if (auto tr = GetComponent<Transform>())",
                              "if (auto tr = GetComponent<Transform>())\n{\n    \n}",
                              "安全に Transform を取得して操作します");
            drawInsertableRow(
                "if (auto rb = GetComponent<Physics>())",
                "if (auto rb = GetComponent<Physics>())\n{\n    rb.AddImpulse(float3(0.0f, 5.0f, 0.0f));\n}",
                "安全に Physics を取得してインパルスを加えます");
            drawInsertableRow("if (auto lt = GetComponent<Light>())",
                              "if (auto lt = GetComponent<Light>())\n{\n    lt.Intensity = 5.0f;\n}",
                              "安全に Light を取得して強度を変更します");
            drawInsertableRow("if (auto mat = GetComponent<Material>())",
                              "if (auto mat = GetComponent<Material>())\n{\n    mat.EmissiveIntensity = 2.0f;\n}",
                              "安全に Material を取得して発光させます");
            drawInsertableRow("HasComponent<T>()", "HasComponent<Physics>()", "コンポーネントの有無を真偽値で返します");
            drawInsertableRow("AddComponent<T>()", "AddComponent<Physics>()", "実行時にコンポーネントを追加します");
        }

        if (ImGui::CollapsingHeader("Input / World / Math / Debug"))
        {
            for (const auto& fn : Una::ApiCatalog::GetStaticFunctions())
            {
                const std::string label = fn.NamespaceName + "::" + fn.FunctionName;
                const std::string snippet =
                    (fn.ParameterTypes.empty() && !fn.AcceptsAnySingleArgument) ? (label + "()") : (label + "(");
                drawInsertableRow(fn.DisplaySignature.c_str(), snippet.c_str(), fn.Description.c_str());
            }
        }

        ImGui::EndChild();
    }

    void DrawBottomDiagnosticsAndConsole(float bottomHeight)
    {
        ImGui::BeginChild("##UnaBottomPanel", ImVec2(0.0f, bottomHeight), ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("##UnaBottomTabs"))
        {
            char diagTabTitle[64]{};
            std::snprintf(diagTabTitle, sizeof(diagTabTitle), "診断・エラー (%zu)###UnaDiagTab",
                          s_State.LiveDiagnostics.size());
            if (ImGui::BeginTabItem(diagTabTitle))
            {
                if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
                    ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
                {
                    const auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
                    if (comp.Runtime && comp.Runtime->HasRuntimeError)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.52f, 0.32f, 1.0f));
                        char rtLabel[512]{};
                        std::snprintf(rtLabel, sizeof(rtLabel), "[実行時エラー] 行 %d: %s",
                                      comp.Runtime->RuntimeErrorLine, comp.Runtime->RuntimeErrorMessage.c_str());
                        if (ImGui::Selectable(rtLabel))
                        {
                            s_State.PendingJumpByteOffset = static_cast<int>(
                                LineToByteOffset(s_State.LineStartOffsets, comp.Runtime->RuntimeErrorLine));
                            s_State.PendingFocusEditor = true;
                        }
                        ImGui::PopStyleColor();
                    }
                }

                if (s_State.StandaloneCompileAfter > 0.0)
                {
                    ImGui::TextDisabled("入力中です。F7 で今すぐコンパイルできます。");
                }
                else if (s_State.LiveDiagnostics.empty())
                {
                    ImGui::TextColored(
                        ImVec4(0.45f, 0.85f, 0.58f, 1.0f),
                        "コンパイルエラーはありません。Ctrl+Space: 補完   F12: 定義へ移動");
                }
                else
                {
                    ImGui::TextDisabled("F4: 次の診断   Shift+F4: 前の診断");
                    for (size_t i = 0; i < s_State.LiveDiagnostics.size(); ++i)
                    {
                        const auto& d = s_State.LiveDiagnostics[i];
                        ImGui::PushID(static_cast<int>(i));
                        char lineMsg[512]{};
                        std::snprintf(lineMsg, sizeof(lineMsg), "行 %d, 列 %d: %s", d.Line, d.Column,
                                      d.Message.c_str());
                        ImGui::PushStyleColor(ImGuiCol_Text, d.IsWarning ? ImVec4(0.95f, 0.80f, 0.35f, 1.0f)
                                                                         : ImVec4(0.96f, 0.44f, 0.46f, 1.0f));
                        if (ImGui::Selectable(lineMsg))
                        {
                            s_State.PendingJumpByteOffset = static_cast<int>(DiagnosticOffset(d));
                            s_State.PendingFocusEditor = true;
                        }
                        ImGui::PopStyleColor();
                        ImGui::PopID();
                    }
                }
                ImGui::EndTabItem();
            }

            const auto& logs = Una::VirtualMachine::GetConsoleLogs();
            char consoleTabTitle[64]{};
            std::snprintf(consoleTabTitle, sizeof(consoleTabTitle), "UNA コンソール (%zu)###UnaConsoleTab",
                          logs.size());
            if (ImGui::BeginTabItem(consoleTabTitle))
            {
                if (ImGui::SmallButton("ログをクリア"))
                {
                    Una::VirtualMachine::ClearConsoleLogs();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("UNA 言語セルフテスト実行"))
                {
                    std::string testReport;
                    const bool passed = ScriptSystem::RunSelfTests(testReport);
                    Una::VirtualMachine::AppendConsoleLog(
                        passed ? Una::ConsoleLogLevel::Info : Una::ConsoleLogLevel::Error, g_kINVALID_ENTITY,
                        std::string(passed ? "UNA Self-Test PASSED\n" : "UNA Self-Test FAILED\n") + testReport);
                }
                ImGui::Separator();

                ImGui::BeginChild("##UnaConsoleScroll");
                for (const auto& entry : logs)
                {
                    ImVec4 color = ImVec4(0.84f, 0.87f, 0.92f, 1.0f);
                    if (entry.Level == Una::ConsoleLogLevel::Warning)
                    {
                        color = ImVec4(0.95f, 0.80f, 0.34f, 1.0f);
                    }
                    else if (entry.Level == Una::ConsoleLogLevel::Error)
                    {
                        color = ImVec4(0.96f, 0.44f, 0.46f, 1.0f);
                    }
                    ImGui::TextColored(color, "[%.2fs] %s", entry.TimeSeconds, entry.Message.c_str());
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    }
}

void UnaCodeSpaceWindow::OpenForEntity(EntityID entity)
{
    if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
        !ComponentManager::HasComponent<ScriptComponent>(entity))
    {
        return;
    }

    s_State.BoundEntity = entity;
    s_State.StandaloneFilePath.clear();
    s_State.CompletionOpen = false;
    s_State.PendingFocusEditor = true;
    SyncBufferFromBoundTarget();
    s_State.PendingFocusWindow = true;
}

void UnaCodeSpaceWindow::OpenFile(const std::filesystem::path& path)
{
    std::string loaded;
    std::string err;
    std::optional<CodeSpaceDiskSnapshot> snapshot;
    if (!ReadCodeSpaceSource(path, loaded, err, snapshot))
    {
        ImGuiManager::AddLog("%s", err.c_str());
        return;
    }

    s_State.BoundEntity = g_kINVALID_ENTITY;
    s_State.StandaloneFilePath = path;
    s_State.Buffer = std::move(loaded);
    s_State.DiskSnapshot = std::move(snapshot);
    s_State.BufferDirty = false;
    RememberWatchedFileTime();
    s_State.HighlightedHash = 0;
    s_State.CompletionOpen = false;
    s_State.PendingFocusEditor = true;
    RefreshSyntaxAndCompileCache(true);
    s_State.PendingFocusWindow = true;
}

bool UnaCodeSpaceWindow::OpenInVisualStudio(const std::filesystem::path& path)
{
    const std::filesystem::path& devenv = FindVisualStudio2026();
    if (devenv.empty())
    {
        ImGuiManager::AddLog("Visual Studio 2026 が見つかりません（vswhere で検出できませんでした）");
        return false;
    }

    std::error_code error;
    const std::filesystem::path absolutePath = std::filesystem::absolute(path, error);
    // /edit：起動中の Visual Studio があればそのウィンドウで開き、無ければ新しく起動する
    const std::wstring parameters = L"/edit \"" + (error ? path : absolutePath).wstring() + L"\"";
    const HINSTANCE result =
        ShellExecuteW(nullptr, L"open", devenv.c_str(), parameters.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32)
    {
        ImGuiManager::AddLog("Visual Studio 2026 の起動に失敗しました: %s", path.generic_string().c_str());
        return false;
    }
    ImGuiManager::AddLog("Visual Studio 2026 で開きました: %s", path.generic_string().c_str());
    return true;
}

void UnaCodeSpaceWindow::Draw(bool* open)
{
    if (open && !*open)
    {
        s_State.WindowFocused = false;
        s_State.CompletionOpen = false;
        return;
    }

    // Auto-bind to selected entity if current bound entity was deleted or none is bound yet
    if (s_State.BoundEntity != g_kINVALID_ENTITY &&
        (!Registry::IsAlive(s_State.BoundEntity) ||
         !ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity)))
    {
        s_State.BoundEntity = g_kINVALID_ENTITY;
    }

    if (s_State.BoundEntity == g_kINVALID_ENTITY && s_State.StandaloneFilePath.empty())
    {
        const EntityID selected = ImGuiManager::GetSelectedEntity();
        if (selected != g_kINVALID_ENTITY && Registry::IsAlive(selected) &&
            ComponentManager::HasComponent<ScriptComponent>(selected))
        {
            s_State.BoundEntity = selected;
            SyncBufferFromBoundTarget();
        }
        else if (s_State.Buffer.empty())
        {
            s_State.Buffer = Una::ApiCatalog::MakeDefaultScriptCode();
            RefreshSyntaxAndCompileCache(true);
        }
    }

    ImGui::SetNextWindowSize(ImVec2(980.0f, 680.0f), ImGuiCond_FirstUseEver);
    if (s_State.PendingFocusWindow)
    {
        ImGui::SetNextWindowFocus();
        s_State.PendingFocusWindow = false;
    }
    // BeginEditorWindow を使い、他のパネルと同じくタイトルバー / タブの最大化ボタン・Shift+Space・
    // 右クリックメニューで最大化と元に戻すをできるようにする。
    // 領域として描くときは BeginEditorWindow が領域の表示フラグ（= open と同じ変数）を直接 false にするので、
    // ローカル変数にコピーして書き戻すと × で閉じた結果を上書きしてしまう。open をそのまま渡す。
    const bool expanded = EditorWindowRegistry::BeginEditorWindow("UNA Code Space###UnaCodeSpaceWindow", open);
    const bool visible = (open != nullptr) ? *open : true;

    s_State.WindowFocused = expanded && visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    if (expanded && visible)
    {
        ReloadIfChangedOnDisk();
        DrawToolbar();
        ImGui::Separator();

        const float statusBarHeight = ImGui::GetFrameHeight();
        const float bottomHeight = 145.0f;
        const float availY = ImGui::GetContentRegionAvail().y;
        const float centerHeight = (std::max)(140.0f, availY - bottomHeight - statusBarHeight - 12.0f);

        if (s_State.ShowApiSidebar)
        {
            const float totalX = ImGui::GetContentRegionAvail().x;
            const float sidebarWidth = 250.0f;
            const float editorPaneWidth = (std::max)(160.0f, totalX - sidebarWidth - ImGui::GetStyle().ItemSpacing.x);

            ImGui::BeginChild("##UnaEditorMainArea", ImVec2(editorPaneWidth, centerHeight), false,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            DrawCodeEditorPane(centerHeight);
            ImGui::EndChild();

            ImGui::SameLine();
            DrawApiReferenceSidebar(centerHeight);
        }
        else
        {
            DrawCodeEditorPane(centerHeight);
        }

        DrawBottomDiagnosticsAndConsole(bottomHeight);

        // Status footer bar (Visual Studio style: Line, Col, Instruction count, Execution time)
        ImGui::Text("行 %d, 列 %d   |   UNA Language (C++ / Verse / Unity Hybrid)", s_State.CurrentLine,
                    s_State.CurrentColumn);
        if (s_State.BoundEntity != g_kINVALID_ENTITY && Registry::IsAlive(s_State.BoundEntity) &&
            ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            const auto& comp = ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity);
            if (comp.Runtime && comp.Runtime->Program)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("  |  命令数: %zu  |  OnUpdate: %.2f us",
                                    comp.Runtime->Program->Instructions.size(), comp.Runtime->LastUpdateMicroseconds);
                ImGui::SameLine();
                auto& runtime = *comp.Runtime;
                if (ImGui::SmallButton(runtime.DebugFrame.Function >= 0 ? "停止中 / 再開" : "デバッグ"))
                {
                    ImGui::OpenPopup("UNA Watch");
                }
                if (ImGui::BeginPopup("UNA Watch"))
                {
                    ImGui::Text("OnUpdate   %u 命令   coroutine %zu", runtime.LastUpdateSteps, runtime.Tasks.size());
                    ImGui::InputInt("停止行 (0 で解除)", &runtime.BreakLine);
                    if (ImGui::Button("カーソル行に設定"))
                    {
                        runtime.BreakLine = s_State.CurrentLine;
                    }
                    const auto& frame = runtime.DebugFrame;
                    if (frame.Function >= 0)
                    {
                        const auto& fn = runtime.Program->Functions[frame.Function];
                        ImGui::Text("%s   行 %d", fn.Name.c_str(), runtime.Program->Instructions[frame.Ip].SourceLine);
                        if (ImGui::Button("再開")) runtime.Resume = true;
                        ImGui::SameLine();
                        if (ImGui::Button("次の行")) runtime.Step = true;
                        for (auto it = frame.Frames.rbegin(); it != frame.Frames.rend(); ++it)
                        {
                            ImGui::Text("  %s   行 %d", runtime.Program->Functions[it->FunctionIndex].Name.c_str(),
                                        runtime.Program->Instructions[it->ReturnIp - 1].SourceLine);
                        }
                        for (size_t i = 0; i < fn.LocalSlotCount && frame.Base + i < frame.Values.size(); ++i)
                        {
                            const auto value = Una::VirtualMachine::FormatValueToString(runtime, frame.Values[frame.Base + i]);
                            ImGui::Text("local[%zu] = %s", i, value.c_str());
                        }
                    }
                    ImGui::Separator();
                    for (const auto& global : runtime.Program->Globals)
                    {
                        if (global.Slot < runtime.Globals.size())
                        {
                            const auto value = Una::VirtualMachine::FormatValueToString(runtime, runtime.Globals[global.Slot]);
                            ImGui::Text("%s %s = %s", Una::GetValueTypeName(global.Type), global.Name.c_str(), value.c_str());
                        }
                    }
                    ImGui::EndPopup();
                }
            }
        }
        if (!s_State.StatusMessage.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  |  %s", s_State.StatusMessage.c_str());
        }

        DrawIntelliSensePopup();
    }

    ImGui::End();
}

bool UnaCodeSpaceWindow::HasFocus()
{
    return s_State.WindowFocused;
}

void UnaCodeSpaceWindow::Shutdown()
{
    s_State = CodeSpaceState{};
}

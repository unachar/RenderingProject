#include "pch.h"
#include "unacodespacewindow.h"
#include "unacodespacecompletion.h"
#include "unacodespaceediting.h"
#include "unacodespacelineindex.h"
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

        // 編集コマンド。入力欄のコールバックで適用するので、Ctrl+Z で元に戻せる
        std::optional<Una::CodeSpace::TextChange> PendingChange;
        // 選択範囲つきの移動（検索結果など）。PendingJumpByteOffset はカーソルだけを動かす
        std::optional<Una::CodeSpace::Selection> PendingSelection;
        std::vector<int> BackHistory;
        std::vector<int> ForwardHistory;
        bool GoToDefinitionAfterClick = false;

        // 検索と置換
        bool FindOpen = false;
        bool ReplaceOpen = false;
        bool FocusFind = false;
        char FindText[256]{};
        char ReplaceText[256]{};
        Una::CodeSpace::FindOptions FindOptions;
        std::vector<Una::CodeSpace::TextRange> Matches;
        uint64_t MatchesHash = 0;
        std::string MatchesKey;

        // 記号の索引。文章が変わったときだけ作り直す
        std::shared_ptr<const Una::CodeSpace::SymbolIndex> Symbols;
        std::vector<Una::CodeSpace::OutlineItem> Outline;
        std::vector<std::string> EnumNames;
        uint64_t SymbolsHash = 0;
        std::vector<Una::CodeSpace::TextRange> Occurrences; // カーソル位置の名前と同じもの
        std::optional<std::pair<size_t, size_t>> Brackets;
        int CaretInfoCursor = -1;
        uint64_t CaretInfoHash = 0;

        // 引数の案内
        std::optional<Una::CodeSpace::SignatureHelp> Signature;
        size_t DismissedSignature = SIZE_MAX;

        // 名前の変更・行番号・記号の一覧
        bool OpenRename = false;
        bool OpenGoToLine = false;
        bool OpenSymbolList = false;
        char DialogText[128]{};
        std::string DialogError;
        int SymbolListIndex = 0;

        struct Reference
        {
            size_t Offset = 0;
            size_t Length = 0;
            int Line = 1;
            std::string Text;
        };
        std::vector<Reference> References;
        std::string ReferencesName;
        bool ShowReferencesTab = false;
        char ApiFilter[96]{};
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

    // 元の位置へ戻れるように記録してから移動する
    void JumpTo(size_t offset, size_t length = 0)
    {
        if (s_State.BackHistory.empty() || s_State.BackHistory.back() != s_State.CursorBytePos)
        {
            s_State.BackHistory.push_back(s_State.CursorBytePos);
        }
        s_State.ForwardHistory.clear();
        s_State.CompletionOpen = false;
        s_State.PendingAcceptCompletion = false;
        s_State.PendingSelection = Una::CodeSpace::Selection{offset, offset + length};
        s_State.PendingFocusEditor = true;
    }

    void JumpInHistory(std::vector<int>& from, std::vector<int>& to)
    {
        if (from.empty())
        {
            return;
        }
        to.push_back(s_State.CursorBytePos);
        const auto offset = static_cast<size_t>((std::min)(from.back(), static_cast<int>(s_State.Buffer.size())));
        from.pop_back();
        s_State.PendingSelection = Una::CodeSpace::Selection{offset, offset};
        s_State.PendingFocusEditor = true;
    }

    const Una::CodeSpace::SymbolIndex& Symbols()
    {
        if (!s_State.Symbols || s_State.SymbolsHash != s_State.HighlightedHash)
        {
            s_State.Symbols = std::make_shared<Una::CodeSpace::SymbolIndex>(s_State.Buffer);
            s_State.Outline = Una::CodeSpace::BuildOutline(s_State.Buffer, *s_State.Symbols);
            s_State.EnumNames = s_State.Symbols->EnumNames();
            s_State.SymbolsHash = s_State.HighlightedHash;
        }
        return *s_State.Symbols;
    }

    Una::CodeSpace::Selection CurrentSelection()
    {
        const size_t size = s_State.Buffer.size();
        const auto clamp = [size](int offset) { return (std::min)(static_cast<size_t>((std::max)(offset, 0)), size); };
        const size_t cursor = clamp(s_State.CursorBytePos);
        const size_t start = clamp(s_State.SelectionStart), end = clamp(s_State.SelectionEnd);
        return start == end ? Una::CodeSpace::Selection{cursor, cursor}
                            : Una::CodeSpace::Selection{cursor == start ? end : start, cursor == start ? start : end};
    }

    void RequestChange(std::optional<Una::CodeSpace::TextChange> change)
    {
        if (change)
        {
            s_State.PendingChange = std::move(change);
            s_State.PendingFocusEditor = true;
            s_State.CompletionOpen = false;
            s_State.PendingAcceptCompletion = false;
        }
    }

    // 別の文章を開いたとき、前の文章の位置に基づく情報を捨てる
    void ForgetDocumentPositions()
    {
        s_State.PendingChange.reset();
        s_State.PendingSelection.reset();
        s_State.BackHistory.clear();
        s_State.ForwardHistory.clear();
        s_State.References.clear();
        s_State.Signature.reset();
        s_State.CaretInfoCursor = -1;
    }

    // ---- 検索と置換
    void RefreshMatches()
    {
        std::string key = std::string(s_State.FindText) + (s_State.FindOptions.MatchCase ? "\1c" : "\1") +
                          (s_State.FindOptions.WholeWord ? "w" : "");
        if (!s_State.FindOpen)
        {
            s_State.Matches.clear();
            s_State.MatchesKey.clear();
        }
        else if (key != s_State.MatchesKey || s_State.MatchesHash != s_State.HighlightedHash)
        {
            s_State.Matches = Una::CodeSpace::FindAll(s_State.Buffer, s_State.FindText, s_State.FindOptions);
            s_State.MatchesKey = std::move(key);
            s_State.MatchesHash = s_State.HighlightedHash;
        }
    }

    void OpenFind(bool replace)
    {
        const auto selection = CurrentSelection();
        const std::string selected = s_State.Buffer.substr(selection.First(), selection.Last() - selection.First());
        if (!selected.empty() && selected.size() < sizeof(s_State.FindText) && selected.find('\n') == std::string::npos)
        {
            std::snprintf(s_State.FindText, sizeof(s_State.FindText), "%s", selected.c_str());
        }
        s_State.FindOpen = true;
        s_State.ReplaceOpen = replace;
        s_State.FocusFind = true;
    }

    // 選択中の一致の番号。無ければ -1
    int SelectedMatch()
    {
        const auto selection = CurrentSelection();
        for (size_t i = 0; i < s_State.Matches.size(); ++i)
        {
            if (s_State.Matches[i].Start == selection.First() &&
                s_State.Matches[i].Start + s_State.Matches[i].Length == selection.Last())
            {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    // focusEditor が false なら、検索欄に入力したまま一致だけを選ぶ
    void FindNext(bool backwards, bool focusEditor = true)
    {
        RefreshMatches();
        if (s_State.Matches.empty())
        {
            if (s_State.FindText[0] != '\0')
            {
                s_State.StatusMessage = "「" + std::string(s_State.FindText) + "」は見つかりません";
            }
            return;
        }
        const auto selection = CurrentSelection();
        const Una::CodeSpace::TextRange* found = backwards ? &s_State.Matches.back() : &s_State.Matches.front();
        if (backwards)
        {
            for (const auto& match : s_State.Matches)
            {
                if (match.Start < selection.First())
                {
                    found = &match;
                }
            }
        }
        else
        {
            for (const auto& match : s_State.Matches)
            {
                if (match.Start > selection.First() || (selection.Empty() && match.Start == selection.First()))
                {
                    found = &match;
                    break;
                }
            }
        }
        s_State.PendingSelection = Una::CodeSpace::Selection{found->Start, found->Start + found->Length};
        s_State.PendingFocusEditor |= focusEditor;
    }

    void ReplaceMatches(bool all)
    {
        RefreshMatches();
        const int selected = SelectedMatch();
        if (all)
        {
            const size_t count = s_State.Matches.size();
            RequestChange(Una::CodeSpace::ReplaceRanges(s_State.Buffer, s_State.Matches, s_State.ReplaceText,
                                                        CurrentSelection().Cursor));
            s_State.StatusMessage = std::to_string(count) + " か所を置き換えました（Ctrl+Z で戻せます）";
        }
        else if (selected < 0)
        {
            FindNext(false);
        }
        else
        {
            const auto match = s_State.Matches[static_cast<size_t>(selected)];
            const size_t end = match.Start + std::strlen(s_State.ReplaceText);
            Una::CodeSpace::TextChange change{match.Start, match.Start + match.Length, s_State.ReplaceText, end, end};
            // 続けて次の一致を選ぶ
            const std::string after = change.Apply(s_State.Buffer);
            const auto rest = Una::CodeSpace::FindAll(after, s_State.FindText, s_State.FindOptions);
            const auto next = std::find_if(rest.begin(), rest.end(), [end](const auto& m) { return m.Start >= end; });
            if (next != rest.end() || !rest.empty())
            {
                const auto& target = next != rest.end() ? *next : rest.front();
                change.Anchor = target.Start;
                change.Cursor = target.Start + target.Length;
            }
            RequestChange(std::move(change));
        }
    }

    // ---- 記号
    void GoToDefinition()
    {
        const auto& symbols = Symbols();
        const auto use = symbols.TokenAt(CurrentSelection().Cursor);
        const auto definition = use ? symbols.Resolve(*use) : std::nullopt;
        if (!definition)
        {
            s_State.StatusMessage = "このファイル内に定義が見つかりません";
            return;
        }
        const auto& token = symbols.Tokens()[*definition];
        s_State.StatusMessage = "定義へ移動: " + token.Text + "（Alt+← で戻る）";
        JumpTo(token.StartOffset);
    }

    void FindAllReferences()
    {
        const auto ranges = Una::CodeSpace::FindReferences(Symbols(), CurrentSelection().Cursor);
        if (ranges.empty())
        {
            s_State.StatusMessage = "ここには、このファイルで宣言した名前がありません";
            return;
        }
        s_State.References.clear();
        s_State.ReferencesName = s_State.Buffer.substr(ranges[0].Start, ranges[0].Length);
        for (const auto& range : ranges)
        {
            CodeSpaceState::Reference reference;
            int column = 1;
            OffsetToLineColumn(s_State.LineStartOffsets, range.Start, reference.Line, column);
            const size_t start = Una::CodeSpace::LineStart(s_State.Buffer, range.Start);
            const size_t content = Una::CodeSpace::IndentationEnd(s_State.Buffer, start);
            reference.Offset = range.Start;
            reference.Length = range.Length;
            reference.Text = s_State.Buffer.substr(content, Una::CodeSpace::LineEnd(s_State.Buffer, start) - content);
            s_State.References.push_back(std::move(reference));
        }
        s_State.ShowReferencesTab = true;
        s_State.StatusMessage = "「" + s_State.ReferencesName + "」は " + std::to_string(ranges.size()) + " か所で使われています";
    }

    void BeginRename()
    {
        const auto& symbols = Symbols();
        const auto use = symbols.TokenAt(CurrentSelection().Cursor);
        if (!use || !symbols.Resolve(*use))
        {
            s_State.StatusMessage = "名前を変えられるのは、このファイルで宣言した変数・関数・enum だけです";
            return;
        }
        std::snprintf(s_State.DialogText, sizeof(s_State.DialogText), "%s", symbols.Tokens()[*use].Text.c_str());
        s_State.DialogError.clear();
        s_State.OpenRename = true;
    }

    void FormatCode()
    {
        const std::string formatted = Una::CodeSpace::FormatDocument(s_State.Buffer);
        if (formatted == s_State.Buffer)
        {
            s_State.StatusMessage = "すでに整っています";
            return;
        }
        // カーソルを同じ行に残し、変わった部分だけを置き換える
        size_t first = 0;
        while (first < formatted.size() && first < s_State.Buffer.size() && formatted[first] == s_State.Buffer[first])
        {
            ++first;
        }
        size_t oldEnd = s_State.Buffer.size(), newEnd = formatted.size();
        while (oldEnd > first && newEnd > first && formatted[newEnd - 1] == s_State.Buffer[oldEnd - 1])
        {
            --oldEnd;
            --newEnd;
        }
        // 日本語の文字の途中で切らない
        const auto continuation = [](const std::string& text, size_t i) {
            return i < text.size() && (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80;
        };
        while (first > 0 && (continuation(formatted, first) || continuation(s_State.Buffer, first)))
        {
            --first;
        }
        while (continuation(formatted, newEnd) && continuation(s_State.Buffer, oldEnd))
        {
            ++newEnd;
            ++oldEnd;
        }
        std::vector<size_t> lines;
        Una::CodeSpace::UpdateLineOffsets(formatted, 0, lines);
        const size_t line = LineToByteOffset(lines, s_State.CurrentLine);
        const size_t cursor = Una::CodeSpace::IndentationEnd(formatted, line);
        RequestChange(Una::CodeSpace::TextChange{first, oldEnd, formatted.substr(first, newEnd - first), cursor, cursor});
        s_State.StatusMessage = "字下げと空行を整えました";
    }

    Una::ScriptRuntimeInstance* BoundRuntime()
    {
        if (s_State.BoundEntity == g_kINVALID_ENTITY || !Registry::IsAlive(s_State.BoundEntity) ||
            !ComponentManager::HasComponent<ScriptComponent>(s_State.BoundEntity))
        {
            return nullptr;
        }
        return ComponentManager::GetComponentUnchecked<ScriptComponent>(s_State.BoundEntity).Runtime.get();
    }

    void ToggleBreakpoint(int line)
    {
        if (auto* runtime = BoundRuntime())
        {
            runtime->BreakLine = runtime->BreakLine == line ? 0 : line;
            s_State.StatusMessage = runtime->BreakLine > 0
                                        ? "行 " + std::to_string(line) + " で OnUpdate を止めます"
                                        : "停止行を解除しました";
        }
        else
        {
            s_State.StatusMessage = "停止行は、オブジェクトの Script を開いているときに使えます";
        }
    }

    // メニューとショートカットの両方から呼ぶ編集コマンド
    enum class EditCommand
    {
        ToggleComment,
        Duplicate,
        DeleteLine,
        MoveUp,
        MoveDown,
        Indent,
        Outdent,
        Format,
    };

    void RunEdit(EditCommand command)
    {
        const std::string& text = s_State.Buffer;
        const auto selection = CurrentSelection();
        switch (command)
        {
            case EditCommand::ToggleComment:
                RequestChange(Una::CodeSpace::ToggleLineComment(text, selection));
                break;
            case EditCommand::Duplicate:
                RequestChange(Una::CodeSpace::Duplicate(text, selection));
                break;
            case EditCommand::DeleteLine:
                RequestChange(Una::CodeSpace::DeleteLines(text, selection));
                break;
            case EditCommand::MoveUp:
            case EditCommand::MoveDown:
                RequestChange(Una::CodeSpace::MoveLines(text, selection, command == EditCommand::MoveDown));
                break;
            case EditCommand::Indent:
                RequestChange(Una::CodeSpace::IndentLines(text, selection));
                break;
            case EditCommand::Outdent:
                RequestChange(Una::CodeSpace::OutdentLines(text, selection));
                break;
            case EditCommand::Format:
                FormatCode();
                break;
        }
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
        Una::CodeSpace::UpdateLineOffsets(s_State.Buffer, unchangedBytes, s_State.LineStartOffsets);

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
            ForgetDocumentPositions();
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
        return word == "foreach" || word == "do" || word == "wait" || word == "if" || word == "else" || word == "for" || word == "while" || word == "switch" ||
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
            case Una::TokenKind::InterpolatedString:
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
                if (Una::Lexer::IsTypeKeyword(tok.Text) || Una::ApiCatalog::IsKnownNamespace(tok.Text) ||
                    std::find(s_State.EnumNames.begin(), s_State.EnumNames.end(), tok.Text) != s_State.EnumNames.end())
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

    bool DrawOutlineRow(const Una::CodeSpace::OutlineItem& item, bool selected)
    {
        using Kind = Una::CodeSpace::OutlineItem::Kind;
        const auto& colors = EditorPreferences::Get().CodeEditor;
        const char* badge = item.Type == Kind::Function ? "f" : item.Type == Kind::Enum ? "E" : "x";
        const ImVec4 color = item.Type == Kind::Function ? colors.Function : item.Type == Kind::Enum ? colors.Type : colors.Member;
        const bool clicked = ImGui::Selectable("##row", selected);
        ImGui::SetItemTooltip("%s", item.Detail.c_str());
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::TextColored(color, "%s", badge);
        ImGui::SameLine(20.0f);
        ImGui::TextUnformatted(item.Name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", item.Detail.c_str());
        return clicked;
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

    // 1 文字の入力・削除だけを見分けて、括弧の補完と字下げを行う（貼り付けや変換確定には手を出さない）
    template <typename Apply> void AssistTyping(std::string_view current, size_t cursor, Apply&& apply)
    {
        const std::string_view before = s_State.Buffer;
        const auto selection = CurrentSelection();
        const size_t selected = selection.Last() - selection.First();
        if (cursor > 0 && current.size() == before.size() - selected + 1 && cursor == selection.First() + 1 &&
            current.substr(0, cursor - 1) == before.substr(0, cursor - 1) &&
            current.substr(cursor) == before.substr(selection.Last()))
        {
            const char close = Una::CodeSpace::ClosingBracket(current[cursor - 1]);
            if (selected > 0 && close != '\0')
            {
                // 選択範囲を括弧で囲む
                const std::string inner(before.substr(selection.First(), selected));
                apply(Una::CodeSpace::TextChange{cursor, cursor, inner + close, cursor, cursor + inner.size()});
            }
            else if (const auto change = Una::CodeSpace::AfterTyping(current, cursor))
            {
                apply(*change);
            }
        }
        else if (selected == 0 && current.size() + 1 == before.size() && cursor + 1 == selection.Cursor &&
                 current.substr(0, cursor) == before.substr(0, cursor) && current.substr(cursor) == before.substr(cursor + 1))
        {
            if (const auto change = Una::CodeSpace::AfterBackspace(current, cursor, before[cursor]))
            {
                apply(*change);
            }
        }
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
            const auto apply = [data](const Una::CodeSpace::TextChange& change) {
                if (change.End > change.Start)
                {
                    data->DeleteChars(static_cast<int>(change.Start), static_cast<int>(change.End - change.Start));
                }
                if (!change.Text.empty())
                {
                    data->InsertChars(static_cast<int>(change.Start), change.Text.c_str());
                }
                data->SelectionStart = static_cast<int>(change.Anchor);
                data->SelectionEnd = data->CursorPos = static_cast<int>(change.Cursor);
            };
            const std::string_view current(data->Buf, static_cast<size_t>(data->BufTextLen));
            if (s_State.PendingChange)
            {
                // メニューを開いている間に文章が変わっていたら、古い位置へ書き込まない
                if (current == s_State.Buffer)
                {
                    apply(*s_State.PendingChange);
                }
                s_State.PendingChange.reset();
            }
            else if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit && EditorPreferences::Get().CodeEditor.AutoPairs)
            {
                AssistTyping(current, static_cast<size_t>(data->CursorPos), apply);
            }
            if (s_State.PendingSelection)
            {
                const auto limit = static_cast<size_t>(data->BufTextLen);
                data->SelectionStart = static_cast<int>((std::min)(s_State.PendingSelection->Anchor, limit));
                data->SelectionEnd = data->CursorPos = static_cast<int>((std::min)(s_State.PendingSelection->Cursor, limit));
                s_State.PendingSelection.reset();
            }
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
                const int end = data->CursorPos;
                if (insertion.ends_with('(') && EditorPreferences::Get().CodeEditor.AutoPairs &&
                    (end >= data->BufTextLen || std::strchr("\n\r\t );,]}", data->Buf[end]) != nullptr))
                {
                    data->InsertChars(end, ")"); // 引数を続けて書けるように、カーソルは括弧の中に置く
                    data->CursorPos = data->SelectionStart = data->SelectionEnd = end;
                }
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

    void DrawEditMenu()
    {
        const auto item = [](const char* label, const char* shortcut, EditCommand command) {
            if (ImGui::MenuItem(label, shortcut))
            {
                RunEdit(command);
            }
        };
        if (ImGui::MenuItem("検索", "Ctrl+F"))
        {
            OpenFind(false);
        }
        if (ImGui::MenuItem("置換", "Ctrl+H"))
        {
            OpenFind(true);
        }
        ImGui::Separator();
        item("コメントの切り替え", "Ctrl+/", EditCommand::ToggleComment);
        item("行を複製", "Ctrl+D", EditCommand::Duplicate);
        item("行を削除", "Ctrl+Shift+K", EditCommand::DeleteLine);
        item("行を上へ", "Alt+↑", EditCommand::MoveUp);
        item("行を下へ", "Alt+↓", EditCommand::MoveDown);
        item("字下げ", "Tab", EditCommand::Indent);
        item("字下げを戻す", "Shift+Tab", EditCommand::Outdent);
        ImGui::Separator();
        item("コードを整える", "Shift+Alt+F", EditCommand::Format);
        if (ImGui::MenuItem("名前の変更...", "F2"))
        {
            BeginRename();
        }
        if (ImGui::MenuItem("補完を開く", "Ctrl+Space"))
        {
            s_State.ForceOpenCompletion = true;
            s_State.PendingFocusEditor = true;
        }
    }

    void DrawGoMenu()
    {
        if (ImGui::MenuItem("定義へ移動", "F12 / Ctrl+クリック"))
        {
            GoToDefinition();
        }
        if (ImGui::MenuItem("すべての参照を探す", "Shift+F12"))
        {
            FindAllReferences();
        }
        ImGui::Separator();
        s_State.OpenSymbolList |= ImGui::MenuItem("関数・変数へ移動...", "Ctrl+Shift+O");
        s_State.OpenGoToLine |= ImGui::MenuItem("行へ移動...", "Ctrl+G");
        if (ImGui::MenuItem("次の診断", "F4", false, !s_State.LiveDiagnostics.empty()))
        {
            JumpToDiagnostic(false);
            s_State.PendingFocusEditor = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("戻る", "Alt+←", false, !s_State.BackHistory.empty()))
        {
            JumpInHistory(s_State.BackHistory, s_State.ForwardHistory);
        }
        if (ImGui::MenuItem("進む", "Alt+→", false, !s_State.ForwardHistory.empty()))
        {
            JumpInHistory(s_State.ForwardHistory, s_State.BackHistory);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("停止行の切り替え", "F9 / 行番号をクリック", false, BoundRuntime() != nullptr))
        {
            ToggleBreakpoint(s_State.CurrentLine);
        }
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
        const bool isPlaying = ProjectManager::IsPlaying();
        if (toolbarButton(isPlaying ? "■ 停止" : "▶ 再生テスト"))
        {
            RefreshSyntaxAndCompileCache(true);
            ProjectManager::TogglePlay();
        }

        if (toolbarButton("コンパイル (F7)"))
        {
            RefreshSyntaxAndCompileCache(true);
            s_State.StatusMessage = s_State.CompileOk ? "ビルド成功" : "コンパイルエラーがあります";
        }

        if (toolbarButton("保存 (Ctrl+S)"))
        {
            SaveCurrentCodeToFile(false);
        }

        bool openTemplates = false;
        if (toolbarButton("ファイル ▼"))
        {
            ImGui::OpenPopup("UnaFilePopup");
        }
        if (ImGui::BeginPopup("UnaFilePopup"))
        {
        if (ImGui::MenuItem("別名で保存...", "Ctrl+Shift+S"))
        {
            SaveCurrentCodeToFile(true);
        }

        if (ImGui::MenuItem("Visual Studio で開く"))
        {
            OpenCurrentCodeInVisualStudio();
        }
        ImGui::SetItemTooltip("Visual Studio 2026 で開きます。UNA 拡張（tools/UnaLanguage）を入れると補完・エラー表示が使えます。\n"
                              "Visual Studio で保存すると、エンジン側が自動で読み込み直します");

        if (ImGui::MenuItem(".una を開く..."))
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
                    ForgetDocumentPositions();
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

        openTemplates = ImGui::MenuItem("テンプレート...");
        ImGui::EndPopup();
        }
        if (openTemplates)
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
                    // 入力欄を通して置き換えるので、Ctrl+Z で前の内容に戻せる
                    RequestChange(Una::CodeSpace::TextChange{0, s_State.Buffer.size(), tmpl.Code, 0, 0});
                }
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", tmpl.Description.c_str());
                }
            }
            ImGui::EndPopup();
        }

        if (toolbarButton("編集 ▼"))
        {
            ImGui::OpenPopup("UnaEditPopup");
        }
        if (ImGui::BeginPopup("UnaEditPopup"))
        {
            DrawEditMenu();
            ImGui::EndPopup();
        }

        if (toolbarButton("移動 ▼"))
        {
            ImGui::OpenPopup("UnaGoPopup");
        }
        if (ImGui::BeginPopup("UnaGoPopup"))
        {
            DrawGoMenu();
            ImGui::EndPopup();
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

        EditorWidgets::NextCheckboxOnRow("サイドバー");
        ImGui::Checkbox("サイドバー", &s_State.ShowApiSidebar);
        ImGui::SetItemTooltip("右側に、このスクリプトの一覧と API 辞書を表示します");

        char badge[96]{};
        ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (s_State.StandaloneCompileAfter > 0.0)
        {
            std::snprintf(badge, sizeof(badge), "診断待ち…");
        }
        else if (s_State.CompileOk)
        {
            color = ImVec4(0.40f, 0.88f, 0.56f, 1.0f);
            const size_t warnings = s_State.LiveDiagnostics.size(); // エラーが無ければ、残りは警告だけ
            if (warnings > 0)
            {
                color = ImVec4(0.95f, 0.80f, 0.35f, 1.0f);
                std::snprintf(badge, sizeof(badge), "● 警告 %zu 件 (%.2f ms)", warnings, s_State.LastCompileMs);
            }
            else
            {
                std::snprintf(badge, sizeof(badge), "● 正常 (%.2f ms)", s_State.LastCompileMs);
            }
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

    // 画面上の位置と文章の位置を行き来する
    struct EditorGeometry
    {
        float OriginX, OriginY, FontSize;
        int FirstLine, LastLine;
        ImVec2 ClipMin, ClipMax;

        float X(size_t offset) const
        {
            const size_t start = Una::CodeSpace::LineStart(s_State.Buffer, offset);
            const char* text = s_State.Buffer.c_str();
            return OriginX + ImGui::GetFont()->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, text + start, text + offset).x;
        }
        float Y(int line) const { return OriginY + static_cast<float>(line - 1) * FontSize; }
        bool VisibleLine(int line) const { return line >= FirstLine && line <= LastLine; }

        // カーソルの下の文字。行の終わりより右なら無し
        std::optional<size_t> At(ImVec2 position) const
        {
            const int line = static_cast<int>((position.y - OriginY) / FontSize) + 1;
            if (position.y < OriginY || line < 1 || line > static_cast<int>(s_State.LineStartOffsets.size()))
            {
                return std::nullopt;
            }
            size_t offset = s_State.LineStartOffsets[static_cast<size_t>(line - 1)];
            const size_t end = Una::CodeSpace::LineEnd(s_State.Buffer, offset);
            const char* text = s_State.Buffer.c_str();
            float x = OriginX;
            while (offset < end)
            {
                size_t next = offset + 1;
                while (next < end && (static_cast<unsigned char>(text[next]) & 0xc0) == 0x80)
                {
                    ++next;
                }
                x += ImGui::GetFont()->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, text + offset, text + next).x;
                if (position.x < x)
                {
                    return position.x >= OriginX ? std::optional<size_t>(offset) : std::nullopt;
                }
                offset = next;
            }
            return std::nullopt;
        }
    };

    // 診断が指す単語。単語が無ければ 1 文字
    Una::CodeSpace::TextRange DiagnosticRange(const Una::Diagnostic& diagnostic)
    {
        const size_t offset = DiagnosticOffset(diagnostic);
        const auto& tokens = s_State.HighlightTokens;
        const size_t index = Una::CodeSpace::FirstTokenAtOrAfter(tokens, offset);
        if (index < tokens.size() && tokens[index].StartOffset <= offset && tokens[index].Kind != Una::TokenKind::EndOfFile)
        {
            const size_t end = (std::min)(tokens[index].StartOffset + tokens[index].Length,
                                          Una::CodeSpace::LineEnd(s_State.Buffer, offset));
            return {tokens[index].StartOffset, end - tokens[index].StartOffset};
        }
        // 行末の「; が必要です」など：直前の文字に引く
        const size_t start = Una::CodeSpace::LineStart(s_State.Buffer, offset);
        return {offset > start ? offset - 1 : offset, offset > start ? size_t{1} : size_t{0}};
    }

    void DrawSquiggle(ImDrawList* draw, float x0, float x1, float y, ImU32 color)
    {
        x1 = (std::max)(x1, x0 + 6.0f);
        ImVec2 previous(x0, y);
        for (int i = 1; previous.x < x1; ++i)
        {
            const ImVec2 next((std::min)(x0 + static_cast<float>(i) * 2.5f, x1), y + (i % 2 ? -2.0f : 0.0f));
            draw->AddLine(previous, next, color, 1.2f);
            previous = next;
        }
    }

    void DrawRangeHighlights(ImDrawList* draw, const EditorGeometry& geometry)
    {
        const auto each = [&](const std::vector<Una::CodeSpace::TextRange>& ranges, auto&& visit) {
            const size_t first = LineToByteOffset(s_State.LineStartOffsets, geometry.FirstLine);
            auto it = std::partition_point(ranges.begin(), ranges.end(),
                                           [first](const auto& range) { return range.Start + range.Length <= first; });
            for (; it != ranges.end(); ++it)
            {
                int line = 1, column = 1;
                OffsetToLineColumn(s_State.LineStartOffsets, it->Start, line, column);
                if (line > geometry.LastLine)
                {
                    break;
                }
                const float y = geometry.Y(line);
                visit(ImVec2(geometry.X(it->Start), y), ImVec2(geometry.X(it->Start + it->Length), y + geometry.FontSize));
            }
        };
        if (EditorPreferences::Get().CodeEditor.IndentGuides)
        {
            const float step = 4.0f * ImGui::CalcTextSize(" ").x;
            size_t depth = 0;
            for (int line = geometry.FirstLine; line <= geometry.LastLine; ++line)
            {
                const size_t start = s_State.LineStartOffsets[static_cast<size_t>(line - 1)];
                const size_t content = Una::CodeSpace::IndentationEnd(s_State.Buffer, start);
                if (content < Una::CodeSpace::LineEnd(s_State.Buffer, start))
                {
                    depth = content - start; // 空行は、すぐ上の行の深さを引き継ぐ
                }
                for (size_t column = 4; column < depth; column += 4)
                {
                    const float x = geometry.OriginX + static_cast<float>(column / 4) * step;
                    draw->AddLine({x, geometry.Y(line)}, {x, geometry.Y(line) + geometry.FontSize}, IM_COL32(120, 132, 156, 46));
                }
            }
        }
        if (!s_State.FindOpen)
        {
            each(s_State.Occurrences, [&](ImVec2 min, ImVec2 max) { draw->AddRectFilled(min, max, IM_COL32(110, 140, 190, 60), 2.0f); });
        }
        each(s_State.Matches, [&](ImVec2 min, ImVec2 max) {
            draw->AddRectFilled(min, max, IM_COL32(214, 160, 40, 80), 2.0f);
            draw->AddRect(min, max, IM_COL32(230, 180, 70, 150), 2.0f);
        });
        if (const int selected = SelectedMatch(); selected >= 0)
        {
            each({s_State.Matches[static_cast<size_t>(selected)]},
                 [&](ImVec2 min, ImVec2 max) { draw->AddRectFilled(min, max, IM_COL32(240, 170, 50, 150), 2.0f); });
        }
        if (s_State.Brackets)
        {
            each({{s_State.Brackets->first, 1}, {s_State.Brackets->second, 1}},
                 [&](ImVec2 min, ImVec2 max) { draw->AddRect(min, max, IM_COL32(170, 190, 220, 190), 1.0f); });
        }
    }

    // 右端の帯：全体のどこに診断・検索結果・同じ名前があるか
    void DrawOverviewRuler(ImDrawList* draw, const EditorGeometry& geometry, int totalLines)
    {
        const float height = geometry.ClipMax.y - geometry.ClipMin.y;
        const float x = geometry.ClipMax.x - 5.0f;
        const auto mark = [&](int line, ImU32 color) {
            const float y = geometry.ClipMin.y + (static_cast<float>(line) - 0.5f) / static_cast<float>((std::max)(totalLines, 1)) * height;
            draw->AddRectFilled({x, y - 1.5f}, {geometry.ClipMax.x, y + 1.5f}, color);
        };
        const auto marks = [&](const std::vector<Una::CodeSpace::TextRange>& ranges, ImU32 color) {
            int previous = -1;
            for (const auto& range : ranges)
            {
                int line = 1, column = 1;
                OffsetToLineColumn(s_State.LineStartOffsets, range.Start, line, column);
                if (line != previous)
                {
                    mark(line, color);
                }
                previous = line;
            }
        };
        draw->PushClipRect(geometry.ClipMin, geometry.ClipMax, true);
        if (!s_State.FindOpen)
        {
            marks(s_State.Occurrences, IM_COL32(130, 160, 210, 150));
        }
        marks(s_State.Matches, IM_COL32(230, 180, 70, 210));
        for (const auto& diagnostic : s_State.LiveDiagnostics)
        {
            mark(diagnostic.Line, diagnostic.IsWarning ? IM_COL32(236, 196, 92, 255) : IM_COL32(240, 82, 88, 255));
        }
        mark(s_State.CurrentLine, IM_COL32(200, 210, 230, 130));
        draw->PopClipRect();
    }

    void DrawHoverTooltip(const EditorGeometry& geometry)
    {
        // 同じ場所にしばらく止まっているときだけ出す
        static ImVec2 position;
        static double since = 0.0;
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (std::fabs(mouse.x - position.x) + std::fabs(mouse.y - position.y) > 3.0f)
        {
            position = mouse;
            since = ImGui::GetTime();
        }
        if (ImGui::GetTime() - since < 0.35)
        {
            return;
        }
        ImGui::PushFont(EditorPreferences::CodeEditorFont(), geometry.FontSize);
        const auto offset = geometry.At(mouse);
        ImGui::PopFont();
        if (!offset)
        {
            return;
        }
        std::vector<const Una::Diagnostic*> problems;
        for (const auto& diagnostic : s_State.LiveDiagnostics)
        {
            const auto range = DiagnosticRange(diagnostic);
            if (*offset >= range.Start && *offset < range.Start + range.Length)
            {
                problems.push_back(&diagnostic);
            }
        }
        auto info = Una::CodeSpace::FindHover(s_State.Buffer, Symbols(), *offset);
        if (info && (*offset < info->Start || *offset >= info->Start + info->Length))
        {
            info.reset();
        }
        if (problems.empty() && !info)
        {
            return;
        }
        if (ImGui::BeginTooltip())
        {
            ImGui::PushTextWrapPos(520.0f);
            for (const auto* problem : problems)
            {
                ImGui::TextColored(problem->IsWarning ? ImVec4(0.95f, 0.80f, 0.35f, 1.0f) : ImVec4(0.96f, 0.44f, 0.46f, 1.0f),
                                   "%s", problem->Message.c_str());
            }
            if (info)
            {
                if (!problems.empty())
                {
                    ImGui::Separator();
                }
                ImGui::TextColored(ImVec4(0.55f, 0.82f, 0.98f, 1.0f), "%s", info->Title.c_str());
                if (!info->Description.empty())
                {
                    ImGui::TextUnformatted(info->Description.c_str());
                }
                // 再生中は変数の値も見せる
                if (auto* runtime = BoundRuntime(); runtime && runtime->Program && ProjectManager::IsPlaying())
                {
                    const std::string name = s_State.Buffer.substr(info->Start, info->Length);
                    for (const auto& global : runtime->Program->Globals)
                    {
                        if (global.Name == name && global.Slot < runtime->Globals.size())
                        {
                            ImGui::TextColored(ImVec4(0.62f, 0.90f, 0.62f, 1.0f), "現在の値: %s",
                                               Una::VirtualMachine::FormatValueToString(*runtime, runtime->Globals[global.Slot]).c_str());
                        }
                    }
                }
            }
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }

    // カーソルが動いたか文章が変わったときだけ、対応する括弧・同じ名前・引数の案内を調べ直す
    void RefreshCaretInfo(bool editorActive)
    {
        if (s_State.CaretInfoCursor == s_State.CursorBytePos && s_State.CaretInfoHash == s_State.HighlightedHash)
        {
            return;
        }
        s_State.CaretInfoCursor = s_State.CursorBytePos;
        s_State.CaretInfoHash = s_State.HighlightedHash;
        const size_t cursor = CurrentSelection().Cursor;
        s_State.Brackets = Una::CodeSpace::MatchingBrackets(s_State.HighlightTokens, cursor);
        s_State.Occurrences = Una::CodeSpace::FindReferences(Symbols(), cursor);
        if (s_State.Occurrences.size() < 2)
        {
            s_State.Occurrences.clear();
        }
        s_State.Signature = editorActive ? Una::CodeSpace::FindSignature(s_State.Buffer, Symbols(), cursor) : std::nullopt;
        if (!s_State.Signature)
        {
            s_State.DismissedSignature = SIZE_MAX;
        }
        else if (s_State.Signature->OpenParen == s_State.DismissedSignature)
        {
            s_State.Signature.reset();
        }
    }

    void HandleEditorShortcuts(const ImGuiIO& io)
    {
        const ImGuiID owner = ImGui::GetID("##UnaEditorShortcuts");
        const auto pressed = [owner](ImGuiKeyChord modifiers, ImGuiKey key, bool repeat = false) {
            if (ImGui::GetIO().KeyMods != modifiers || !ImGui::IsKeyPressed(key, repeat))
            {
                return false;
            }
            ImGui::SetKeyOwner(key, owner, ImGuiInputFlags_LockThisFrame); // 入力欄の同じキーの動作を止める
            return true;
        };
        const bool completing = s_State.CompletionOpen && !s_State.FilteredCompletions.empty();
        if (pressed(ImGuiMod_None, ImGuiKey_F12)) GoToDefinition();
        if (pressed(ImGuiMod_Shift, ImGuiKey_F12)) FindAllReferences();
        if (pressed(ImGuiMod_None, ImGuiKey_F2)) BeginRename();
        if (pressed(ImGuiMod_None, ImGuiKey_F9)) ToggleBreakpoint(s_State.CurrentLine);
        if (auto* runtime = BoundRuntime(); runtime && runtime->DebugFrame.Function >= 0)
        {
            runtime->Step |= pressed(ImGuiMod_None, ImGuiKey_F10);
            runtime->Resume |= pressed(ImGuiMod_None, ImGuiKey_F8);
        }
        if (pressed(ImGuiMod_Ctrl, ImGuiKey_F)) OpenFind(false);
        if (pressed(ImGuiMod_Ctrl, ImGuiKey_H)) OpenFind(true);
        if (pressed(ImGuiMod_None, ImGuiKey_F3, true)) FindNext(false);
        if (pressed(ImGuiMod_Shift, ImGuiKey_F3, true)) FindNext(true);
        if (pressed(ImGuiMod_Ctrl, ImGuiKey_G)) s_State.OpenGoToLine = true;
        if (pressed(ImGuiMod_Ctrl | ImGuiMod_Shift, ImGuiKey_O)) s_State.OpenSymbolList = true;
        if (pressed(ImGuiMod_Ctrl, ImGuiKey_Slash)) RunEdit(EditCommand::ToggleComment);
        if (pressed(ImGuiMod_Ctrl, ImGuiKey_D, true)) RunEdit(EditCommand::Duplicate);
        if (pressed(ImGuiMod_Ctrl | ImGuiMod_Shift, ImGuiKey_K, true)) RunEdit(EditCommand::DeleteLine);
        if (pressed(ImGuiMod_Alt, ImGuiKey_UpArrow, true)) RunEdit(EditCommand::MoveUp);
        if (pressed(ImGuiMod_Alt, ImGuiKey_DownArrow, true)) RunEdit(EditCommand::MoveDown);
        if (pressed(ImGuiMod_Alt | ImGuiMod_Shift, ImGuiKey_F)) RunEdit(EditCommand::Format);
        if (pressed(ImGuiMod_Alt, ImGuiKey_LeftArrow)) JumpInHistory(s_State.BackHistory, s_State.ForwardHistory);
        if (pressed(ImGuiMod_Alt, ImGuiKey_RightArrow)) JumpInHistory(s_State.ForwardHistory, s_State.BackHistory);
        if (!completing && !CurrentSelection().Empty() && pressed(ImGuiMod_None, ImGuiKey_Tab)) RunEdit(EditCommand::Indent);
        if (!completing && pressed(ImGuiMod_Shift, ImGuiKey_Tab)) RunEdit(EditCommand::Outdent);
        if (pressed(ImGuiMod_Ctrl | ImGuiMod_Shift, ImGuiKey_Space))
        {
            s_State.DismissedSignature = SIZE_MAX;
            s_State.CaretInfoCursor = -1;
        }
        if (s_State.FindOpen && !completing && !s_State.Signature && pressed(ImGuiMod_None, ImGuiKey_Escape))
        {
            s_State.FindOpen = false;
        }
        static_cast<void>(io);
    }

    void DrawSignaturePopup()
    {
        if (!s_State.Signature)
        {
            return;
        }
        const auto& help = *s_State.Signature;
        const float lineHeight = EditorPreferences::Get().CodeEditor.FontSize;
        // カーソル行の上に置く（補完は下に出る）
        ImGui::SetNextWindowPos({s_State.CaretScreenPos.x, s_State.CaretScreenPos.y - lineHeight - 10.0f}, ImGuiCond_Always, {0.0f, 1.0f});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.11f, 0.12f, 0.15f, 0.98f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
        if (ImGui::Begin("##UnaSignaturePopup", nullptr,
                         ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize))
        {
            // 書いた引数の数に合う形を選ぶ
            size_t active = 0;
            for (size_t i = 0; i < help.Signatures.size(); ++i)
            {
                if (Una::CodeSpace::SignatureParameters(help.Signatures[i]).size() > help.ActiveArgument)
                {
                    active = i;
                    break;
                }
            }
            for (size_t i = 0; i < help.Signatures.size(); ++i)
            {
                const std::string& text = help.Signatures[i];
                if (i != active)
                {
                    ImGui::TextDisabled("%s", text.c_str());
                    continue;
                }
                const auto parameters = Una::CodeSpace::SignatureParameters(text);
                const bool marked = help.ActiveArgument < parameters.size();
                const size_t start = marked ? parameters[help.ActiveArgument].Start : text.size();
                const size_t end = marked ? start + parameters[help.ActiveArgument].Length : text.size();
                ImGui::TextUnformatted(text.c_str(), text.c_str() + start);
                if (marked)
                {
                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::TextColored(ImVec4(0.55f, 0.82f, 0.98f, 1.0f), "%.*s", static_cast<int>(end - start), text.c_str() + start);
                    ImGui::SameLine(0.0f, 0.0f);
                    ImGui::TextUnformatted(text.c_str() + end);
                }
            }
            if (active < help.Descriptions.size() && !help.Descriptions[active].empty())
            {
                ImGui::PushTextWrapPos(520.0f);
                ImGui::TextDisabled("%s", help.Descriptions[active].c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::End();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // コードの上に出す検索バー。戻り値は使った高さ
    float DrawFindBar()
    {
        if (!s_State.FindOpen)
        {
            return 0.0f;
        }
        const float top = ImGui::GetCursorPosY();
        const float fieldWidth = std::clamp(ImGui::GetContentRegionAvail().x * 0.32f, 120.0f, 320.0f);
        if (s_State.FocusFind)
        {
            ImGui::SetKeyboardFocusHere();
            s_State.FocusFind = false;
        }
        ImGui::SetNextItemWidth(fieldWidth);
        const bool entered = ImGui::InputTextWithHint("##UnaFind", "検索", s_State.FindText, sizeof(s_State.FindText),
                                                      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        const bool findActive = ImGui::IsItemActive();
        const bool edited = ImGui::IsItemEdited();
        if (entered)
        {
            FindNext(ImGui::GetIO().KeyShift, false);
            s_State.FocusFind = true;
        }
        else if (edited)
        {
            // 入力した時点で、カーソル以降の最初の一致を選んで見せる
            RefreshMatches();
            const size_t from = CurrentSelection().First();
            const auto next = std::find_if(s_State.Matches.begin(), s_State.Matches.end(),
                                           [from](const auto& match) { return match.Start >= from; });
            if (!s_State.Matches.empty())
            {
                const auto& match = next != s_State.Matches.end() ? *next : s_State.Matches.front();
                s_State.PendingSelection = Una::CodeSpace::Selection{match.Start, match.Start + match.Length};
            }
        }
        const auto button = [](const char* label, const char* tooltip) {
            EditorWidgets::SameLineIfFits(ImGui::CalcTextSize(label).x + 2.0f * ImGui::GetStyle().FramePadding.x);
            const bool clicked = ImGui::Button(label);
            ImGui::SetItemTooltip("%s", tooltip);
            return clicked;
        };
        const auto toggle = [&](const char* label, const char* tooltip, bool& value) {
            const bool on = value;
            if (on)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            }
            value ^= button(label, tooltip);
            if (on)
            {
                ImGui::PopStyleColor();
            }
        };
        toggle("Aa", "大文字と小文字を区別する", s_State.FindOptions.MatchCase);
        toggle("単語", "単語全体が一致するものだけを探す", s_State.FindOptions.WholeWord);
        if (button("↑", "前へ（Shift+F3）"))
        {
            FindNext(true);
        }
        if (button("↓", "次へ（F3 / Enter）"))
        {
            FindNext(false);
        }
        toggle("置換", "置換の欄を表示する（Ctrl+H）", s_State.ReplaceOpen);
        RefreshMatches();
        char count[48];
        const int selected = SelectedMatch();
        if (selected >= 0)
        {
            std::snprintf(count, sizeof(count), "%d / %zu", selected + 1, s_State.Matches.size());
        }
        else
        {
            std::snprintf(count, sizeof(count), "%zu 件", s_State.Matches.size());
        }
        EditorWidgets::SameLineIfFits(ImGui::CalcTextSize("0000 / 0000").x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(s_State.Matches.empty() && s_State.FindText[0] ? ImVec4(0.96f, 0.44f, 0.46f, 1.0f)
                                                                          : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled),
                           "%s", count);
        const bool close = button("×", "閉じる（Esc）");

        bool replaceActive = false;
        if (s_State.ReplaceOpen)
        {
            ImGui::SetNextItemWidth(fieldWidth);
            const bool replaceEntered = ImGui::InputTextWithHint("##UnaReplace", "置換後", s_State.ReplaceText, sizeof(s_State.ReplaceText),
                                                                 ImGuiInputTextFlags_EnterReturnsTrue);
            replaceActive = ImGui::IsItemActive();
            if (button("置き換えて次へ", "選択中の一致を置き換えます（Enter）") || replaceEntered)
            {
                ReplaceMatches(false);
            }
            ImGui::BeginDisabled(s_State.Matches.empty());
            if (button("すべて置換", "見つかったものをすべて置き換えます。Ctrl+Z でまとめて戻せます"))
            {
                ReplaceMatches(true);
            }
            ImGui::EndDisabled();
        }
        if (close || ((findActive || replaceActive || entered) && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        {
            s_State.FindOpen = false;
            s_State.PendingFocusEditor = true;
        }
        return ImGui::GetCursorPosY() - top;
    }

    void DrawDialogs()
    {
        const auto open = [](bool& request, const char* id) {
            if (request)
            {
                ImGui::OpenPopup(id);
                request = false;
                return true;
            }
            return false;
        };
        const ImVec2 origin = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        const auto place = [&] {
            ImGui::SetNextWindowPos({origin.x + size.x * 0.5f, origin.y + size.y * 0.18f}, ImGuiCond_Appearing, {0.5f, 0.0f});
        };

        open(s_State.OpenRename, "名前の変更##UnaRename");
        place();
        if (ImGui::BeginPopup("名前の変更##UnaRename"))
        {
            ImGui::TextUnformatted("新しい名前");
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(280.0f);
            const bool entered = ImGui::InputText("##UnaRenameText", s_State.DialogText, sizeof(s_State.DialogText),
                                                  ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            ImGui::SameLine();
            if (ImGui::Button("変更") || entered)
            {
                auto change = Una::CodeSpace::RenameSymbol(s_State.Buffer, CurrentSelection().Cursor, s_State.DialogText, s_State.DialogError);
                if (change)
                {
                    s_State.StatusMessage = "名前を「" + std::string(s_State.DialogText) + "」に変えました（Ctrl+Z で戻せます）";
                    RequestChange(std::move(change));
                    ImGui::CloseCurrentPopup();
                }
            }
            if (!s_State.DialogError.empty())
            {
                ImGui::PushTextWrapPos(380.0f);
                ImGui::TextColored(ImVec4(0.96f, 0.44f, 0.46f, 1.0f), "%s", s_State.DialogError.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndPopup();
        }

        if (open(s_State.OpenGoToLine, "##UnaGoToLine"))
        {
            s_State.DialogText[0] = '\0';
        }
        place();
        if (ImGui::BeginPopup("##UnaGoToLine"))
        {
            ImGui::Text("行番号（1〜%zu）", s_State.LineStartOffsets.size());
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(200.0f);
            if (ImGui::InputText("##UnaLineNumber", s_State.DialogText, sizeof(s_State.DialogText),
                                 ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal))
            {
                const int line = std::clamp(std::atoi(s_State.DialogText), 1, static_cast<int>(s_State.LineStartOffsets.size()));
                JumpTo(LineToByteOffset(s_State.LineStartOffsets, line));
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (open(s_State.OpenSymbolList, "##UnaSymbolList"))
        {
            s_State.DialogText[0] = '\0';
            s_State.SymbolListIndex = 0;
        }
        place();
        if (ImGui::BeginPopup("##UnaSymbolList"))
        {
            Symbols();
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(440.0f);
            const bool entered = ImGui::InputTextWithHint("##UnaSymbolFilter", "関数・変数・enum の名前", s_State.DialogText,
                                                          sizeof(s_State.DialogText), ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::IsItemEdited())
            {
                s_State.SymbolListIndex = 0;
            }
            std::vector<const Una::CodeSpace::OutlineItem*> shown;
            for (const auto& item : s_State.Outline)
            {
                if (s_State.DialogText[0] == '\0' || !Una::CodeSpace::FindAll(item.Name, s_State.DialogText, {}, 1).empty())
                {
                    shown.push_back(&item);
                }
            }
            const int count = static_cast<int>(shown.size());
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && count > 0)
            {
                s_State.SymbolListIndex = (s_State.SymbolListIndex + 1) % count;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && count > 0)
            {
                s_State.SymbolListIndex = (s_State.SymbolListIndex + count - 1) % count;
            }
            ImGui::BeginChild("##UnaSymbolRows", {440.0f, 260.0f});
            for (int i = 0; i < count; ++i)
            {
                ImGui::PushID(i);
                if (DrawOutlineRow(*shown[static_cast<size_t>(i)], i == s_State.SymbolListIndex) || (entered && i == s_State.SymbolListIndex))
                {
                    JumpTo(shown[static_cast<size_t>(i)]->Offset);
                    ImGui::CloseCurrentPopup();
                }
                if (i == s_State.SymbolListIndex && (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)))
                {
                    ImGui::SetScrollHereY();
                }
                ImGui::PopID();
            }
            if (count == 0)
            {
                ImGui::TextDisabled("一致するものがありません");
            }
            ImGui::EndChild();
            ImGui::EndPopup();
        }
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
        const bool gutterClicked = ImGui::InvisibleButton("##UnaGutter", ImVec2(gutterWidth, editorHeight));
        const bool gutterHovered = ImGui::IsItemHovered();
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
            HandleEditorShortcuts(io);
            if (s_State.Signature && !s_State.CompletionOpen && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            {
                s_State.DismissedSignature = s_State.Signature->OpenParen;
                s_State.Signature.reset();
                ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##UnaSignature"), ImGuiInputFlags_LockThisFrame);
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

        // 検索欄に入力している間は入力欄のコールバックが呼ばれない。選択とスクロールをここで見せておき、
        // 入力欄に戻ったときに同じ場所を選ぶ
        std::optional<int> revealLine;
        if (s_State.PendingSelection && !editorActive && !s_State.PendingFocusEditor)
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                s_State.PendingSelection.reset(); // クリックした場所を優先する
            }
            else if (s_State.CursorBytePos != static_cast<int>(s_State.PendingSelection->Cursor) ||
                     s_State.SelectionStart != static_cast<int>(s_State.PendingSelection->Anchor))
            {
                s_State.SelectionStart = static_cast<int>(s_State.PendingSelection->Anchor);
                s_State.SelectionEnd = s_State.CursorBytePos = static_cast<int>(s_State.PendingSelection->Cursor);
                int line = 1, column = 1;
                OffsetToLineColumn(s_State.LineStartOffsets, s_State.PendingSelection->Cursor, line, column);
                revealLine = line;
            }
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

        const bool codeHovered = ImGui::IsItemHovered();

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

        RefreshMatches();
        RefreshCaretInfo(editorActive);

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
            if (revealLine)
            {
                const float top = static_cast<float>(*revealLine - 1) * fontSize;
                const float visible = innerWindow->InnerRect.GetHeight();
                if (top < innerWindow->Scroll.y || top + fontSize > innerWindow->Scroll.y + visible)
                {
                    ImGui::SetScrollY(innerWindow, (std::max)(0.0f, top - visible * 0.4f));
                }
            }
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

        const EditorGeometry geometry{textOriginX, textOriginY, fontSize, firstVisibleLine, lastVisibleLine, clipMin, clipMax};
        DrawRangeHighlights(codeDrawList, geometry);

        for (const auto& diag : s_State.LiveDiagnostics)
        {
            if (diag.Line >= firstVisibleLine && diag.Line <= lastVisibleLine)
            {
                const float errY = textOriginY + static_cast<float>(diag.Line - 1) * fontSize;
                const ImU32 mark = diag.IsWarning ? IM_COL32(236, 196, 92, 255) : IM_COL32(240, 82, 88, 255);
                if (!diag.IsWarning)
                {
                    codeDrawList->AddRectFilled(ImVec2(clipMin.x, errY), ImVec2(clipMax.x, errY + fontSize),
                                                IM_COL32(165, 40, 48, 45));
                }
                const auto range = DiagnosticRange(diag);
                DrawSquiggle(codeDrawList, geometry.X(range.Start), geometry.X(range.Start + range.Length),
                             errY + fontSize - 1.5f, mark);
                parentDrawList->AddCircleFilled(ImVec2(gutterMin.x + 8.0f, errY + fontSize * 0.5f), 3.5f, mark);
            }
        }

        // 停止行と、停止中の行。行番号のクリックで切り替える
        if (auto* runtime = BoundRuntime())
        {
            const auto lineRect = [&](int line, ImU32 color) {
                const float y = textOriginY + static_cast<float>(line - 1) * fontSize;
                codeDrawList->AddRectFilled(ImVec2(clipMin.x, y), ImVec2(clipMax.x, y + fontSize), color);
                return ImVec2(gutterMin.x + 8.0f, y + fontSize * 0.5f);
            };
            if (runtime->BreakLine > 0)
            {
                parentDrawList->AddCircleFilled(lineRect(runtime->BreakLine, IM_COL32(200, 50, 60, 50)), fontSize * 0.3f,
                                                IM_COL32(226, 62, 72, 255));
            }
            if (runtime->DebugFrame.Function >= 0 && runtime->Program)
            {
                const ImVec2 center =
                    lineRect(runtime->Program->Instructions[runtime->DebugFrame.Ip].SourceLine, IM_COL32(220, 180, 40, 60));
                const float r = fontSize * 0.32f;
                parentDrawList->AddTriangleFilled({center.x - r, center.y - r}, {center.x + r, center.y}, {center.x - r, center.y + r},
                                                  IM_COL32(250, 210, 70, 255));
            }
        }
        if (gutterHovered)
        {
            ImGui::SetTooltip("クリックで、OnUpdate を止める行を切り替えます（F9）");
        }
        if (gutterClicked)
        {
            const int line = static_cast<int>((io.MousePos.y - textOriginY) / fontSize) + 1;
            if (line >= 1 && line <= totalLines)
            {
                ToggleBreakpoint(line);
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
        Symbols(); // enum の色分けに使う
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

            // $"{式}" の式は、文字列の色の上に通常の色で描き直す
            if (tok.Kind == Una::TokenKind::InterpolatedString && codeSettings.SyntaxHighlight)
            {
                for (const auto& part : Una::Lexer::FindInterpolations(tok.Text))
                {
                    const size_t from = tok.StartOffset + 2 + part.Open;
                    const size_t to = (std::min)(tok.StartOffset + 2 + part.Close + (part.Closed ? 1 : 0), rawSize);
                    const ImVec2 position(geometry.X(from), geometry.Y(tok.Line));
                    codeDrawList->AddRectFilled(position, {geometry.X(to), position.y + fontSize},
                                                ToColorU32(codeSettings.Background));
                    codeDrawList->AddText(position, ToColorU32(codeSettings.Text), rawBase + from, rawBase + to);
                }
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
        DrawOverviewRuler(codeDrawList, geometry, totalLines);

        // Ctrl+クリック：入力欄がカーソルを動かした次のフレームで定義へ移る
        if (s_State.GoToDefinitionAfterClick)
        {
            s_State.GoToDefinitionAfterClick = false;
            GoToDefinition();
        }
        if (codeHovered && io.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            s_State.GoToDefinitionAfterClick = true;
        }

        ImGui::EndGroup();
        ImGui::PopFont();
        const bool insideCode = io.MousePos.x >= clipMin.x && io.MousePos.x < clipMax.x && io.MousePos.y >= clipMin.y &&
                                io.MousePos.y < clipMax.y;
        if (codeHovered && insideCode && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            DrawHoverTooltip(geometry);
        }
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

    void DrawOutline()
    {
        Symbols();
        if (s_State.Outline.empty())
        {
            ImGui::TextWrapped("関数や変数を書くと、ここに並びます。");
            return;
        }
        // カーソルのある関数を強調する
        const Una::CodeSpace::OutlineItem* current = nullptr;
        for (const auto& item : s_State.Outline)
        {
            if (item.Line <= s_State.CurrentLine)
            {
                current = &item;
            }
        }
        int previousKind = -1;
        for (size_t i = 0; i < s_State.Outline.size(); ++i)
        {
            const auto& item = s_State.Outline[i];
            if (previousKind >= 0 && previousKind != static_cast<int>(item.Type))
            {
                ImGui::Spacing();
            }
            previousKind = static_cast<int>(item.Type);
            ImGui::PushID(static_cast<int>(i));
            if (DrawOutlineRow(item, &item == current))
            {
                JumpTo(item.Offset);
            }
            ImGui::PopID();
        }
    }

    void DrawApiReference()
    {
        ImGui::TextDisabled("クリックでカーソル位置へ挿入");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##UnaApiFilter", "名前や説明で探す（例: 補間）", s_State.ApiFilter, sizeof(s_State.ApiFilter));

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

        if (s_State.ApiFilter[0] != '\0')
        {
            const auto matches = [](const std::string& name, const std::string& description) {
                return !Una::CodeSpace::FindAll(name, s_State.ApiFilter, {}, 1).empty() ||
                       !Una::CodeSpace::FindAll(description, s_State.ApiFilter, {}, 1).empty();
            };
            int shown = 0;
            for (const auto& function : Una::ApiCatalog::GetStaticFunctions())
            {
                if (matches(function.DisplaySignature, function.Description))
                {
                    const bool simple = function.ParameterTypes.empty() && !function.AcceptsAnySingleArgument;
                    drawInsertableRow(function.DisplaySignature.c_str(),
                                      (function.NamespaceName + "::" + function.FunctionName + (simple ? "()" : "(")).c_str(),
                                      function.Description.c_str());
                    ++shown;
                }
            }
            for (const auto& method : Una::ApiCatalog::GetMemberMethods())
            {
                // 配列は型ごとに同じものが並ぶので、代表として float[] だけを出す
                const bool repeated = Una::IsArrayType(method.OwnerType) && method.OwnerType != Una::ValueType::FloatArray;
                if (!repeated && matches(method.DisplaySignature, method.Description))
                {
                    drawInsertableRow(method.DisplaySignature.c_str(),
                                      ("." + method.MethodName + (method.ParameterTypes.empty() ? "()" : "(")).c_str(), method.Description.c_str());
                    ++shown;
                }
            }
            for (const auto& field : Una::ApiCatalog::GetMemberFields())
            {
                const std::string label = std::string(Una::GetValueTypeName(field.OwnerType)) + "." + field.FieldName;
                if ((!Una::IsArrayType(field.OwnerType) || field.OwnerType == Una::ValueType::FloatArray) && matches(label, field.Description))
                {
                    drawInsertableRow(label.c_str(), ("." + field.FieldName).c_str(), field.Description.c_str());
                    ++shown;
                }
            }
            if (shown == 0)
            {
                ImGui::TextDisabled("見つかりません");
            }
            return;
        }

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
    }

    void DrawSidebar(float height)
    {
        ImGui::BeginChild("##UnaApiSidebar", ImVec2(250.0f, height), ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("##UnaSidebarTabs"))
        {
            if (ImGui::BeginTabItem("アウトライン"))
            {
                ImGui::BeginChild("##UnaOutline");
                DrawOutline();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("API 辞書"))
            {
                ImGui::BeginChild("##UnaApi");
                DrawApiReference();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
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
                        "コンパイルエラーはありません。Ctrl+Space: 補完   F12: 定義へ移動   F2: 名前の変更   Ctrl+F: 検索");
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

            if (!s_State.References.empty())
            {
                const std::string title = "参照: " + s_State.ReferencesName + " (" + std::to_string(s_State.References.size()) + ")###UnaReferencesTab";
                const ImGuiTabItemFlags select = s_State.ShowReferencesTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                s_State.ShowReferencesTab = false;
                if (ImGui::BeginTabItem(title.c_str(), nullptr, select))
                {
                    for (size_t i = 0; i < s_State.References.size(); ++i)
                    {
                        const auto& reference = s_State.References[i];
                        ImGui::PushID(static_cast<int>(i));
                        const bool clicked = ImGui::Selectable("##reference");
                        ImGui::SameLine(0.0f, 0.0f);
                        ImGui::TextDisabled("行 %4d", reference.Line);
                        ImGui::SameLine(80.0f);
                        ImGui::TextUnformatted(reference.Text.c_str());
                        if (clicked && reference.Offset + reference.Length <= s_State.Buffer.size())
                        {
                            JumpTo(reference.Offset, reference.Length);
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTabItem();
                }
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
                    // 実行時エラーの「(行 N)」をクリックすると、その行へ移る
                    const size_t mark = entry.EntityId == static_cast<uint32_t>(s_State.BoundEntity) ? entry.Message.find("(行 ") : std::string::npos;
                    if (mark != std::string::npos)
                    {
                        if (ImGui::IsItemHovered())
                        {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        }
                        if (ImGui::IsItemClicked())
                        {
                            const int line = std::atoi(entry.Message.c_str() + mark + std::strlen("(行 "));
                            JumpTo(LineToByteOffset(s_State.LineStartOffsets, line));
                        }
                    }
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
    ForgetDocumentPositions();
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
        // 入力欄にいないときも、検索はウィンドウのどこからでも開ける
        if (s_State.WindowFocused && !ImGui::IsAnyItemActive() && ImGui::GetIO().KeyMods == ImGuiMod_Ctrl &&
            ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            OpenFind(false);
        }
        DrawFindBar();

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
            DrawSidebar(centerHeight);
        }
        else
        {
            DrawCodeEditorPane(centerHeight);
        }

        DrawBottomDiagnosticsAndConsole(bottomHeight);

        // Status footer bar (Visual Studio style: Line, Col, Instruction count, Execution time)
        const auto selection = CurrentSelection();
        const std::string_view selectedText =
            std::string_view(s_State.Buffer).substr(selection.First(), selection.Last() - selection.First());
        if (selectedText.empty())
        {
            ImGui::Text("行 %d, 列 %d   |   %zu 行", s_State.CurrentLine, s_State.CurrentColumn, s_State.LineStartOffsets.size());
        }
        else
        {
            const auto characters = std::count_if(selectedText.begin(), selectedText.end(),
                                                  [](unsigned char c) { return (c & 0xc0) != 0x80; });
            const auto lines = std::count(selectedText.begin(), selectedText.end(), '\n') + 1;
            ImGui::Text("行 %d, 列 %d   |   %d 文字（%d 行）を選択", s_State.CurrentLine, s_State.CurrentColumn,
                        static_cast<int>(characters), static_cast<int>(lines));
        }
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
                        if (ImGui::Button("再開 (F8)")) runtime.Resume = true;
                        ImGui::SameLine();
                        if (ImGui::Button("次の行 (F10)")) runtime.Step = true;
                        for (auto it = frame.Frames.rbegin(); it != frame.Frames.rend(); ++it)
                        {
                            ImGui::Text("  %s   行 %d", runtime.Program->Functions[it->FunctionIndex].Name.c_str(),
                                        runtime.Program->Instructions[it->ReturnIp - 1].SourceLine);
                        }
                        for (const auto& local : fn.Locals)
                        {
                            // いま有効な変数だけ（同じ場所を別の変数が使い回すことがある）
                            if (frame.Ip >= local.BeginIp && frame.Ip < local.EndIp && frame.Base + local.Slot < frame.Values.size())
                            {
                                const auto value = Una::VirtualMachine::FormatValueToString(runtime, frame.Values[frame.Base + local.Slot]);
                                ImGui::Text("%s %s = %s", Una::GetValueTypeName(local.Type), local.Name.c_str(), value.c_str());
                            }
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
        DrawSignaturePopup();
        DrawDialogs();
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

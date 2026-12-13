"""Run in a VS x64 dev prompt: python tools/codespace_save_conflict_test.py.

Run the real CodeSpace open/reload/save code and ScriptSystem disk writer in a
temporary directory; stub only visual UI, compile and ECS state.
"""
from pathlib import Path
from tempfile import TemporaryDirectory
import subprocess

root = Path(__file__).resolve().parents[1]
editor = (root / "source/editor/unacodespacewindow.cpp").read_text(encoding="utf-8-sig")
systems = (root / "source/systems/scriptsystem.cpp").read_text(encoding="utf-8-sig")


def block(text, signature, indent="    "):
    start = text.index(signature)
    closing = "\n" + indent + "}"
    return text[start : text.index(closing, start) + len(closing)] + "\n"


program = r"""
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <vector>
namespace fs = std::filesystem;
using EntityID = int;
constexpr int g_kINVALID_ENTITY = -1;
constexpr wchar_t kUnaFileFilter[] = L"UNA";
struct ScriptComponent {
    std::string AssetPath, SourceCode;
    bool SyncWithAsset = false;
};
namespace Registry { bool IsAlive(EntityID id) { return id == 42; } }
namespace ComponentManager {
    ScriptComponent Component;
    template<class> bool HasComponent(EntityID id) { return Registry::IsAlive(id); }
    template<class> auto& GetComponentUnchecked(EntityID) { return Component; }
}
namespace ImGuiManager { void AddLog(const char*, ...) {} }
namespace ProceduralIO {
    fs::path Requested;
    bool SaveFileDialog(const wchar_t*, const wchar_t*, const wchar_t*, fs::path& result) {
        result = Requested;
        return !result.empty();
    }
}
namespace UnaCodeSpaceWindow {
    void OpenFile(const fs::path&);
    bool OpenInVisualStudio(const fs::path&) { std::cout << "BAD attempted VS launch\n"; return true; }
}
namespace ScriptSystem {
    int Writes = 0;
    bool IsUnaBlueprintPath(const fs::path& p) { return p.extension() == ".unabp"; }
    bool LoadBlueprintSource(const fs::path&, std::string&, std::string&) { return false; }
    void EnsureCompiled(EntityID, ScriptComponent&, bool) {}
    bool LoadSourceFromFile(const fs::path&, std::string&, std::string&);
    bool SaveSourceToFile(const fs::path&, const std::string&, std::string&);
}
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << ": " #c << '\n'; std::exit(1); } } while(false)
"""
program += block(systems, "bool ScriptSystem::LoadSourceFromFile(", "")
program += block(systems, "bool ScriptSystem::SaveSourceToFile(", "").replace("{", "{\n    ++Writes;", 1)
has_snapshot = "    struct CodeSpaceDiskSnapshot" in editor
if has_snapshot:
    program += block(editor, "    struct CodeSpaceDiskSnapshot").rstrip() + ";\n"
program += r"""
struct {
    EntityID BoundEntity = g_kINVALID_ENTITY;
    fs::path StandaloneFilePath, WatchedFilePath;
    fs::file_time_type WatchedWriteTime{};
    std::chrono::steady_clock::time_point NextFileWatchTime{};
    std::string Buffer, StatusMessage;
    uint64_t HighlightedHash = 0;
    double StandaloneCompileAfter = 0;
    bool BufferDirty = false, CompletionOpen = false, PendingFocusWindow = false, PendingFocusEditor = false;
"""
if has_snapshot:
    program += "    std::optional<CodeSpaceDiskSnapshot> DiskSnapshot;\n"
program += r"""
} s_State;
void RefreshSyntaxAndCompileCache(bool) {}
void CompileStandalone() {}
"""
start = editor.index("    std::filesystem::path GetCurrentTargetFilePath()\n    {")
end = editor.index("    bool IsControlFlowWord(", start)
program += editor[start:end]
program += block(editor, "    void SyncBufferFromBoundTarget()")
if "    bool SaveCurrentCodeToFile(" in editor:
    program += block(editor, "    bool SaveCurrentCodeToFile(")
else:
    program += block(editor, "    void SaveCurrentCodeToFile(")
program += block(editor, "    void OpenCurrentCodeInVisualStudio(")
program += block(editor, "void UnaCodeSpaceWindow::OpenFile(", "")
program += r"""
void Put(const fs::path& p, const std::string& value) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << value;
    CHECK(out.good());
}
std::string Get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.is_open());
    return {std::istreambuf_iterator<char>(in), {}};
}
std::string Utf8(const fs::path& p) {
    const auto cp = p.generic_u8string();
    return {cp.begin(), cp.end()};
}
void Open(const fs::path& p, const std::string& value) {
    UnaCodeSpaceWindow::OpenFile(p);
    CHECK(s_State.StandaloneFilePath == p && !s_State.BufferDirty && s_State.Buffer == value);
}
void Edit(const std::string& value) {
    s_State.Buffer = value;
    s_State.BufferDirty = true;
}
void Poll() {
    s_State.NextFileWatchTime = {};
    ReloadIfChangedOnDisk();
}
void AlterSameTime(const fs::path& p, const std::string& value) {
    const auto stamp = fs::last_write_time(p);
    Put(p, value);
    fs::last_write_time(p, stamp);
    CHECK(fs::last_write_time(p) == stamp);
}
int main() {
    const auto primary = fs::path(u8"\u5143\u30b9\u30af\u30ea\u30d7\u30c8.una");
    Put(primary, "A\n");
    Open(primary, "A\n");
    Edit("B\n");
    AlterSameTime(primary, "C\n"); // Not spotted by last_write_time polling.
    const auto writesBeforeConflict = ScriptSystem::Writes;
    SaveCurrentCodeToFile(false); // Before any poll.
    CHECK(ScriptSystem::Writes == writesBeforeConflict);
    CHECK(Get(primary) == "C\n" && s_State.Buffer == "B\n" && s_State.BufferDirty && !s_State.StatusMessage.empty());
    const auto conflict = s_State.StatusMessage;
    OpenCurrentCodeInVisualStudio();
    CHECK(s_State.StatusMessage == conflict && s_State.BufferDirty);

    ProceduralIO::Requested = fs::absolute(fs::path(".") / primary);
    SaveCurrentCodeToFile(true);
    CHECK(Get(primary) == "C\n" && s_State.BufferDirty);
    std::error_code linkError;
    fs::create_hard_link(primary, "alias.una", linkError);
    if (!linkError) {
        ProceduralIO::Requested = "alias.una";
        SaveCurrentCodeToFile(true);
        CHECK(Get(primary) == "C\n" && Get("alias.una") == "C\n" && s_State.BufferDirty);
    } else {
        std::cout << "SKIP hardlink: not supported in test workspace\n";
    }

    ProceduralIO::Requested = "backup.una";
    SaveCurrentCodeToFile(true);
    CHECK(Get("backup.una") == "B\n" && Get(primary) == "C\n" && !s_State.BufferDirty);
    Edit("D\n");
    SaveCurrentCodeToFile(false);
    CHECK(Get("backup.una") == "D\n" && !s_State.BufferDirty);

    const std::string bom = "\xef\xbb\xbf";
    Put(primary, bom + "one\r\n");
    Open(primary, "one\n");
    Edit("two\n");
    SaveCurrentCodeToFile(false);
    CHECK(Get(primary) == "two\n" && !s_State.BufferDirty);
    Put(primary, bom + "two\r\n"); // normalized source identical, raw representation changed.
    fs::last_write_time(primary, fs::file_time_type::clock::now() + std::chrono::seconds(2));
    Poll(); // Clean reload must update the accepted raw snapshot even if normalized text is unchanged.
    Edit("three\n");
    SaveCurrentCodeToFile(false);
    CHECK(Get(primary) == "three\n" && !s_State.BufferDirty);

    Edit("local edit\n");
    Put(primary, "external edit\n");
    fs::last_write_time(primary, fs::file_time_type::clock::now() + std::chrono::seconds(3));
    Poll();
    SaveCurrentCodeToFile(false);
    CHECK(Get(primary) == "external edit\n" && s_State.Buffer == "local edit\n" && s_State.BufferDirty);

    Put("opened.una", "");
    Open("opened.una", ""); // New open must not carry over the old dirty flag, including empty source.
    Edit("not lost\n");
    fs::rename("opened.una", "original.una");
    SaveCurrentCodeToFile(false);
    CHECK(!fs::exists("opened.una") && s_State.BufferDirty && s_State.Buffer == "not lost\n");
    ProceduralIO::Requested.clear();
    const auto beforeCancel = s_State.StatusMessage;
    SaveCurrentCodeToFile(true);
    CHECK(s_State.StatusMessage == beforeCancel && s_State.BufferDirty);
    ProceduralIO::Requested = "rescue.una";
    SaveCurrentCodeToFile(true);
    CHECK(Get("rescue.una") == "not lost\n" && Get("original.una").empty());

    auto& bound = ComponentManager::Component;
    s_State.BoundEntity = 42;
    s_State.StandaloneFilePath.clear();
    bound = {Utf8(primary), "external edit\n", true};
    SyncBufferFromBoundTarget();
    CHECK(s_State.Buffer == "external edit\n" && !s_State.BufferDirty);
    Edit("bound editor\n");
    AlterSameTime(primary, "independent edit\n");
    SaveCurrentCodeToFile(false);
    CHECK(Get(primary) == "independent edit\n" && s_State.BufferDirty && s_State.Buffer == "bound editor\n");
    bound.SourceCode = "old component\n";
    SyncBufferFromBoundTarget();
    SaveCurrentCodeToFile(false); // Must not certify stale in-memory contents as the current disk snapshot.
    CHECK(Get(primary) == "independent edit\n" && s_State.Buffer == "old component\n");
    // Reading the original fails while a real exclusive Windows handle is held.
    Put("locked.una", "saved\n");
    Open("locked.una", "saved\n");
    Edit("buffer\n");
    HANDLE lock = CreateFileW(L"locked.una", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    const auto writesBeforeLock = ScriptSystem::Writes;
    SaveCurrentCodeToFile(false);
    CHECK(ScriptSystem::Writes == writesBeforeLock && CloseHandle(lock) && s_State.BufferDirty);
    CHECK(Get("locked.una") == "saved\n");
    Put("chosen-existing.una", "old target\n");
    ProceduralIO::Requested = "chosen-existing.una"; // User intentionally confirmed a distinct existing file.
    SaveCurrentCodeToFile(true);
    CHECK(Get("chosen-existing.una") == "buffer\n" && Get("locked.una") == "saved\n" && !s_State.BufferDirty);
    std::cout << "PASS: raw conflict, dirty/poll, Save As, reload, deletion, read errors, Japanese path, bound source\n";
}
"""

build = root / "build/obj"
build.mkdir(parents=True, exist_ok=True)
with TemporaryDirectory(prefix="codespace-conflict-", dir=build) as temp:
    scratch = Path(temp)
    (scratch / "conflict.cpp").write_text(program, encoding="utf-8")
    subprocess.run(["cl", "/nologo", "/EHsc", "/O2", "/std:c++20", "/utf-8", "conflict.cpp"],
                   cwd=scratch, check=True)
    subprocess.run([str(scratch / "conflict.exe")], cwd=scratch, check=True)


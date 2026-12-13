"""MSVC x64: python tools/una_atomic_save_test.py.

Run the real UNA save function on temporary files, with injected short writes,
flush/close errors and a genuine Windows sharing violation on replacement.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
source = (root / "source/systems/scriptsystem.cpp").read_text(encoding="utf-8-sig")
start = source.index("bool ScriptSystem::SaveSourceToFile(")
save_implementation = source[start:source.index("\n}", start) + 2]

PROGRAM = r"""
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <string>

enum class Fault { None, Create, ShortWrite, Flush, Close };
Fault fault = Fault::None;
int failures;
bool makeSiblingCollision;
std::filesystem::path collidingFile;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); ++failures; } } while(false)

HANDLE HookCreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                       DWORD disposition, DWORD attributes, HANDLE templateFile) {
    if (fault == Fault::Create) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    if (makeSiblingCollision) {
        makeSiblingCollision = false;
        collidingFile = path;
        std::ofstream(collidingFile, std::ios::binary) << "another writer";
    }
    return CreateFileW(path, access, share, security, disposition, attributes, templateFile);
}
BOOL HookWriteFile(HANDLE file, LPCVOID bytes, DWORD count, LPDWORD written, LPOVERLAPPED ov) {
    if (fault == Fault::ShortWrite) count /= 2;
    return WriteFile(file, bytes, count, written, ov);
}
BOOL HookFlushFileBuffers(HANDLE file) {
    if (fault != Fault::Flush) return FlushFileBuffers(file);
    SetLastError(ERROR_DISK_FULL);
    return FALSE;
}
BOOL HookCloseHandle(HANDLE file) {
    const BOOL closed = CloseHandle(file);
    if (fault != Fault::Close) return closed;
    SetLastError(ERROR_WRITE_FAULT);
    return FALSE;
}

struct ScriptSystem {
    static bool SaveSourceToFile(const std::filesystem::path&, const std::string&, std::string&);
    static bool IsUnaBlueprintPath(const std::filesystem::path& path) { return path.extension() == L".unabp"; }
};

#define CreateFileW HookCreateFileW
#define WriteFile HookWriteFile
#define FlushFileBuffers HookFlushFileBuffers
#define CloseHandle HookCloseHandle
""" + save_implementation + r"""
#undef CreateFileW
#undef WriteFile
#undef FlushFileBuffers
#undef CloseHandle

#define SaveSourceToFile ScriptSystem::SaveSourceToFile

std::string Read(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
size_t FileCount(const std::filesystem::path& folder) {
    return std::distance(std::filesystem::directory_iterator(folder), std::filesystem::directory_iterator());
}
int main() {
    namespace fs = std::filesystem;
    const auto path = fs::path(L"文書/反射.una");
    const auto dir = path.parent_path();
    const std::string original = "\xEF\xBB\xBF" "初期コード\r\n";
    const std::string updated = "\xEF\xBB\xBF" "変更後のコード\r\n\r\n";
    std::string error;
    CHECK(SaveSourceToFile(path, original, error) && error.empty() && Read(path) == original);
    CHECK(FileCount(dir) == 1);

    for (const auto inject : {Fault::Create, Fault::ShortWrite, Fault::Flush, Fault::Close}) {
        fault = inject;
        CHECK(!SaveSourceToFile(path, updated, error) && !error.empty());
        fault = Fault::None;
        CHECK(Read(path) == original && FileCount(dir) == 1);
        // Reset the same original for the next injection even if a regression clobbered it.
        CHECK(SaveSourceToFile(path, original, error));
    }

    // Allow direct writes but deny delete/rename. Old code overwrites it; the new code reports failure.
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!SaveSourceToFile(path, updated, error) && !error.empty());
    CHECK(Read(path) == original && FileCount(dir) == 1);
    CHECK(CloseHandle(held));

    const auto missing = dir / L"missing.una";
    fault = Fault::Flush;
    CHECK(!SaveSourceToFile(missing, updated, error) && !fs::exists(missing) && FileCount(dir) == 1);
    fault = Fault::None;

    makeSiblingCollision = true;
    CHECK(SaveSourceToFile(path, updated, error) && Read(path) == updated && error.empty());
    CHECK(!collidingFile.empty() && Read(collidingFile) == "another writer" && FileCount(dir) == 2);
    fs::remove(collidingFile);
    CHECK(SaveSourceToFile(path, {}, error) && fs::file_size(path) == 0 && error.empty());
    auto blueprint = dir / L"Keep.unabp";
    std::ofstream(blueprint, std::ios::binary) << "original blueprint";
    CHECK(!SaveSourceToFile(blueprint, updated, error) && Read(blueprint) == "original blueprint");
    CHECK(FileCount(dir) == 2);
    CHECK(!SaveSourceToFile(path / L"impossible.una", updated, error) && !error.empty());

    const std::string first = updated + std::string(1200000, 'A');
    const std::string second = updated + std::string(1200000, 'B');
    const auto write = [&path](const std::string& bytes) {
        std::string error;
        return SaveSourceToFile(path, bytes, error);
    };
    auto a = std::async(std::launch::async, write, std::cref(first));
    auto b = std::async(std::launch::async, write, std::cref(second));
    const bool wroteA = a.get();
    const bool wroteB = b.get();
    const auto actual = Read(path);
    CHECK((wroteA && actual == first) || (wroteB && actual == second));
    CHECK(FileCount(dir) == 2);
    printf("UNA atomic save: %d failures\n", failures);
    return failures ? 1 : 0;
}
"""

if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "test.cpp").write_text(PROGRAM, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++23", "/utf-8", "/EHsc", "/O2", "test.cpp"],
                       cwd=folder, check=True)
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=20)

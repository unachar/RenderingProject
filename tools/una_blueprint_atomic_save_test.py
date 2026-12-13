"""MSVC x64 developer prompt: python tools/una_blueprint_atomic_save_test.py.

Build the real Blueprint serializer, save/load code and UNA compiler against
the lightweight language-server headers. All test files are private temporaries.
"""
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "source/scripting"

HOOKS = r"""
#define NOMINMAX
#include <windows.h>
BOOL BlueprintTestWriteFile(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
BOOL BlueprintTestFlushFileBuffers(HANDLE);
BOOL BlueprintTestCloseHandle(HANDLE);
#define WriteFile BlueprintTestWriteFile
#define FlushFileBuffers BlueprintTestFlushFileBuffers
#define CloseHandle BlueprintTestCloseHandle
"""

TEST = r"""
#include "pch.h"
#include "scripting/unablueprint.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <stdexcept>
using namespace Una::Blueprint;
namespace fs = std::filesystem;
enum class Fault { None, ShortWrite, Flush, Close };
Fault fault = Fault::None;
unsigned failures;
#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #condition); ++failures; } } while(false)

BOOL BlueprintTestWriteFile(HANDLE file, LPCVOID data, DWORD count, LPDWORD written, LPOVERLAPPED ov) {
    if (fault == Fault::ShortWrite) count /= 2;
    return WriteFile(file, data, count, written, ov);
}
BOOL BlueprintTestFlushFileBuffers(HANDLE file) {
    if (fault != Fault::Flush) return FlushFileBuffers(file);
    SetLastError(ERROR_DISK_FULL);
    return FALSE;
}
BOOL BlueprintTestCloseHandle(HANDLE file) {
    const BOOL closed = CloseHandle(file);
    if (fault != Fault::Close) return closed;
    SetLastError(ERROR_WRITE_FAULT);
    return FALSE;
}

std::string Read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
size_t EntryCount(const fs::path& folder) {
    return std::distance(fs::directory_iterator(folder), fs::directory_iterator());
}
void CheckReopen(const fs::path& file, const Asset& expected) {
    Asset actual;
    std::string error;
    CHECK(LoadFromFile(file, actual, error));
    CHECK(actual.Description == expected.Description);
    CHECK(GenerateSource(actual).Code == GenerateSource(expected).Code);
}

int main() {
    Asset first = MakeDefaultAsset();
    first.Description = "テスト: 初版";
    Asset second = first;
    second.Description = "更新版のアセット";
    AddFunctionGraph(second, "NewAction");
    const auto dir = fs::path(L"isolated");
    const auto path = dir / L"Graph.unabp";
    const auto original = Serialize(first);
    std::string error;
    CHECK(SaveToFile(path, first, error) && Read(path) == original);
    CheckReopen(path, first);

    // Existing user files are not staging files, even when the names resemble them.
    const auto neighbor = dir / L"Graph.unabp.tmp";
    std::ofstream(neighbor, std::ios::binary) << "foreign staging bytes";
    for (const auto inject : {Fault::ShortWrite, Fault::Flush, Fault::Close}) {
        fault = inject;
        CHECK(!SaveToFile(path, second, error) && !error.empty());
        fault = Fault::None;
        CHECK(Read(path) == original && Read(neighbor) == "foreign staging bytes" && EntryCount(dir) == 2);
        // Restore the original inside this isolated fixture if the candidate destroyed it.
        std::ofstream(path, std::ios::binary) << original;
        std::ofstream(neighbor, std::ios::binary) << "foreign staging bytes";
    }

    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!SaveToFile(path, second, error) && !error.empty());
    CHECK(Read(path) == original && Read(neighbor) == "foreign staging bytes" && EntryCount(dir) == 2);
    CHECK(CloseHandle(held));

    const auto folder = dir / L"Folder.unabp";
    fs::create_directory(folder);
    CHECK(!SaveToFile(folder, second, error) && !error.empty());
    CHECK(fs::is_directory(folder) && fs::is_empty(folder) && EntryCount(dir) == 3);
    CHECK(SaveToFile(path, second, error) && error.empty() && Read(path) == Serialize(second));
    CheckReopen(path, second);
    CHECK(Read(neighbor) == "foreign staging bytes" && EntryCount(dir) == 3);

    const auto unicode = dir / L"日本語-🌥" / L"反射.unabp";
    try {
        CHECK(SaveToFile(unicode, second, error) && error.empty() && Read(unicode) == Serialize(second));
        CheckReopen(unicode, second);
        CHECK(EntryCount(unicode.parent_path()) == 1);
    } catch (const std::exception&) {
        CHECK(false); // An implementation that converts to a narrow locale string can throw on the emoji.
    }

    printf("UNA Blueprint atomic save: %u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
"""


def run(folder, *args):
    subprocess.run(args, cwd=folder, check=True)


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder / "test.cpp").write_text(TEST, encoding="utf-8")
        (folder / "hooks.h").write_text(HOOKS, encoding="utf-8")
        cc = ("cl", "/nologo", "/O2", "/std:c++20", "/EHsc", "/utf-8",
              f"/I{ROOT / 'tools/UnaLanguage/Server'}", f"/I{ROOT / 'source'}", f"/I{ROOT / 'source/ecs'}")
        run(folder, *cc, "/c", f"/FI{folder / 'hooks.h'}", str(SCRIPT / "unablueprint.cpp"))
        sources = [str(SCRIPT / f"{unit}.cpp") for unit in ("unaapi", "unalexer", "unacompiler", "unablueprintcodegen")]
        run(folder, *cc, "/Fe:test.exe", "test.cpp", *sources, "unablueprint.obj")
        subprocess.run([str(folder / "test.exe")], cwd=folder, check=True, timeout=20)

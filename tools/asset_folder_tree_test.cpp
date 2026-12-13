// Standalone: cl /std:c++20 /EHsc /W4 /WX /utf-8 tools\asset_folder_tree_test.cpp
#include "../source/editor/editorassets.h"
#include <fstream>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace AssetFolders;

int main()
{
    const auto base = fs::temp_directory_path() / ("asset-tree-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(base))
        return 1;
    struct Cleanup
    {
        fs::path Path;
        ~Cleanup()
        {
            std::error_code error;
            fs::remove_all(Path, error);
        }
    } cleanup{base};

    const auto first = base / "first";
    const auto second = base / "second";
    fs::create_directories(first / "zeta" / L"雲");
    fs::create_directories(first / "Alpha");
    fs::create_directories(first / ".hidden");
    fs::create_directories(first / "material_graphBAKE");
    std::ofstream(first / "image.png") << "not a directory";
    fs::create_directories(second / "other");

    FolderTreeCache tree;
    const auto waitFor = [&](const fs::path& path, double time, size_t count) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto* view = tree.Update(path, false, time);
            if (view && view->Children.size() == count)
                return view;
            std::this_thread::sleep_for(1ms);
        }
        return static_cast<const FolderNode*>(nullptr);
    };

    // First frame only submits work. Never expose a half-built or unsorted tree.
    if (tree.Update(first, false, 0.0))
        return 2;
    const auto* view = waitFor(first, 0.0, 2);
    if (!view || view->Name != "asset" || view->Children[0].Name != "Alpha" || view->Children[1].Name != "zeta" ||
        view->Children[1].Children.size() != 1 || view->Children[1].Children[0].Name != "雲" ||
        view->Children[1].Children[0].Key != AssetListKey(first / "zeta" / L"雲"))
        return 3;

    // Periodic scans keep the complete snapshot available until the replacement is ready.
    fs::create_directories(first / "beta");
    if (tree.Update(first, false, 1.9) != view || tree.Update(first, false, 2.0) != view)
        return 4;
    view = waitFor(first, 2.0, 3);
    if (!view || view->Children[1].Name != "beta")
        return 5;

    // Invalidate an outstanding scan before it can publish, even if the root changes back.
    if (tree.Update(first, false, 4.0) != view || tree.Update(second, false, 4.0))
        return 6;
    fs::rename(first / "beta", first / "gamma");
    if (tree.Update(first, true, 4.0) || tree.Update(first, true, 4.0))
        return 7;
    view = waitFor(first, 4.0, 3);
    if (!view || view->Path != first || view->Children[1].Name != "gamma")
        return 8;
    if (tree.Update(second, false, 4.1))
        return 9;
    view = waitFor(second, 4.1, 1);
    if (!view || view->Path != second || view->Children[0].Name != "other")
        return 10;
    std::cout << "asset folder tree: initial, periodic, forced, stale and root-switch scans passed\n";
}

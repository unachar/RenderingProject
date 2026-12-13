// Isolated MSVC x64: cl /O2 /std:c++20 /EHsc /utf-8 /Isource/editor tools/outliner_folder_index_test.cpp
#include "outlinerfolderindex.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <unordered_set>

namespace
{
    using Entity = unsigned;
    enum class Edit { None, RenameFolder, DeleteFolder, RevertRow, RenameDisplayName };
    struct Sample
    {
        std::vector<Entity> All;
        std::vector<Entity> Roots;
        std::unordered_map<Entity, std::vector<Entity>> Children;
        std::vector<std::string> Paths;
        std::vector<std::string> Names;
        std::vector<std::string> EmptyFolders;
        std::unordered_set<std::string> ClosedFolders;
        std::unordered_set<Entity> ClosedRows;
        std::string Search;
        bool TypeFilter = false;
        unsigned RenameEntity = 0;
        Edit Mutation = Edit::None;
    };
    struct Result
    {
        std::vector<std::string> Folders;
        std::vector<Entity> Rows;
        std::vector<Entity> ShiftRange;
        size_t FolderLookups = 0;
        bool Mutated = false;
    };

    void Check(bool ok, const char* reason)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", reason);
            std::exit(1);
        }
    }

    Result Draw(Sample& input, bool indexed)
    {
        Result result;
        OutlinerFolderIndex index;
        std::unordered_set<Entity> drawn;
        std::set<std::string> folderSet;
        const auto addFolderPath = [&](const std::string& path) {
            for (size_t slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1))
                folderSet.insert(path.substr(0, slash));
            if (!path.empty())
                folderSet.insert(path);
        };
        for (const auto entity : input.Roots)
            addFolderPath(input.Paths[entity]);
        for (const auto& name : input.EmptyFolders)
            addFolderPath(name);
        const std::vector<std::string> outlinerFolders(folderSet.begin(), folderSet.end());

        const auto folderOf = [&](Entity entity) -> const std::string& {
            ++result.FolderLookups;
            return input.Paths[entity];
        };
        const bool anyFilterActive = !input.Search.empty() || input.TypeFilter;
        std::function<void(Entity)> drawEntity = [&](Entity entity) {
            if (!drawn.insert(entity).second)
                return;
            if (!input.Search.empty() && input.Names[entity].find(input.Search) == std::string::npos &&
                input.RenameEntity != entity)
                return;
            if (input.TypeFilter && (entity & 1u))
                return;
            result.Rows.push_back(entity);
            if (input.Mutation == Edit::RevertRow && entity == 24)
            {
                // A save-baseline restore can rewrite the folder during row traversal.
                // Also move a later synthetic root to prove fallback resumes from the right offset.
                input.Paths[24] = "A";
                input.Paths[27] = "B";
                index.InvalidateRoots();
                result.Mutated = true;
            }
            if (input.Mutation == Edit::RenameDisplayName && entity == 24)
            {
                input.Names[24] = "renamed";
                result.Mutated = true;
            }
            const auto list = input.Children.find(entity);
            if (!anyFilterActive && list != input.Children.end() && !input.ClosedRows.contains(entity))
            {
                for (const auto child : list->second)
                    drawEntity(child);
            }
        };
        std::function<void(const std::string&)> drawFolder = [&](const std::string& folder) {
            result.Folders.push_back(folder);
            if (folder == "B" && input.Mutation == Edit::RenameFolder)
            {
                index.InvalidateRoots();
                for (auto& path : input.Paths)
                    if (path == folder || path.starts_with(folder + "/"))
                        path = "C" + path.substr(folder.size());
                result.Mutated = true;
            }
            if (folder == "B" && input.Mutation == Edit::DeleteFolder)
            {
                index.InvalidateRoots();
                for (auto& path : input.Paths)
                    if (path == folder || path.starts_with(folder + "/"))
                        path = path.size() == folder.size() ? "" : path.substr(folder.size() + 1);
                result.Mutated = true;
            }
            if (input.ClosedFolders.contains(folder))
                return;
            if (indexed)
            {
                index.VisitChildFolders(outlinerFolders, folder, drawFolder);
                index.VisitRoots(input.Roots, folder, folderOf, drawEntity);
            }
            else
            {
                // The pre-index loops in DrawHierarchyWindow.
                for (const auto& sub : outlinerFolders)
                    if (sub.size() > folder.size() + 1 && sub.starts_with(folder + "/") &&
                        sub.find('/', folder.size() + 1) == std::string::npos)
                        drawFolder(sub);
                for (Entity entity : input.Roots)
                    if (folderOf(entity) == folder)
                        drawEntity(entity);
            }
        };

        if (anyFilterActive)
        {
            for (const auto entity : input.All)
                drawEntity(entity);
        }
        else
        {
            for (const auto& folder : outlinerFolders)
                if (folder.find('/') == std::string::npos)
                    drawFolder(folder);
            if (indexed)
                index.VisitRoots(input.Roots, {}, folderOf, drawEntity, false);
            else
                for (Entity entity : input.Roots)
                    if (folderOf(entity).empty())
                        drawEntity(entity);
        }

        // Shift selection consumes the emitted order, not the root-array order.
        auto first = std::find(result.Rows.begin(), result.Rows.end(), 22u);
        auto last = std::find(result.Rows.begin(), result.Rows.end(), 26u);
        if (first != result.Rows.end() && last != result.Rows.end())
        {
            if (first > last) std::swap(first, last);
            result.ShiftRange.assign(first, last + 1);
        }
        return result;
    }

    Sample MakeSmall()
    {
        Sample scene;
        scene.Roots = {21, 22, 24, 23, 27, 26, 25, 28, 29, 41, 42, 43, 44};
        scene.All = {21, 32, 24, 22, 26, 27, 23, 25, 28, 29, 31, 41, 42, 43, 44};
        scene.Paths.resize(45);
        scene.Names.resize(45, "target");
        scene.Paths[21] = "A/d";
        scene.Paths[22] = "A";
        scene.Paths[24] = "B";
        scene.Paths[23] = "B";
        scene.Paths[27] = "C";
        scene.Paths[28] = "B/Sub";
        scene.Paths[29] = "C";
        scene.Paths[41] = "A/";
        scene.Paths[42] = "/Leading";
        scene.Paths[43] = "A//Double";
        scene.Paths[44] = "日本語/葉";
        scene.Names[29] = "unmatched";
        scene.Names[26] = "renaming";
        scene.Children.emplace(22, std::vector<Entity>{32, 31});
        scene.EmptyFolders = {"Empty/Slot", "B/Sub/Empty", "C"};
        return scene;
    }

    void Compare(Sample sample)
    {
        auto copy = sample;
        const auto before = Draw(sample, false);
        const auto after = Draw(copy, true);
        Check(before.Folders == after.Folders && before.Rows == after.Rows && before.ShiftRange == after.ShiftRange,
              "folder, visible or Shift order changed");
        Check(before.Mutated == after.Mutated && sample.Paths == copy.Paths && sample.Names == copy.Names,
              "same-frame mutation was missed");
        if (sample.Mutation != Edit::None)
            Check(after.Mutated, "mutation fixture was not exercised");
    }

    void Regressions()
    {
        for (const auto action : {Edit::None, Edit::RenameFolder, Edit::DeleteFolder,
                                  Edit::RevertRow, Edit::RenameDisplayName})
        {
            auto sample = MakeSmall();
            sample.Mutation = action;
            Compare(sample);
            sample.ClosedFolders = {"A/d", "B/Sub", "C", "Empty"};
            sample.ClosedRows = {22};
            Compare(sample);
        }
        auto search = MakeSmall();
        search.Search = "target";
        search.RenameEntity = 26;
        Compare(search);
        search.TypeFilter = true;
        Compare(search);
        search.Search.clear();
        Compare(search);
    }

    void Benchmark(unsigned n)
    {
        Sample input;
        input.Paths.resize(n);
        input.Names.resize(n);
        for (unsigned i = 0; i < n; ++i)
        {
            input.Roots.push_back(i);
            if ((i % 16) != 0)
                input.Paths[i] = "Region" + std::to_string(i % 16) + "/Folder" + std::to_string(i % 512);
        }
        auto copy = input;
        const auto before = Draw(input, false);
        const auto after = Draw(copy, true);
        Check(before.Rows == after.Rows && before.Folders == after.Folders, "large-outliner draw order");
        Check(after.FolderLookups <= 2 * n, "repeated live scans of unmodified roots");
        std::array<double, 17> samples[2]{};
        for (int i = -4; i < 17; ++i)
        {
            for (unsigned side = 0; side < 2; ++side)
            {
                const unsigned j = side ^ (static_cast<unsigned>(i) & 1u);
                const auto start = std::chrono::steady_clock::now();
                const auto result = Draw(input, j != 0);
                const auto elapsed = std::chrono::steady_clock::now() - start;
                Check(result.Rows.size() == n, "benchmark lost rows");
                if (i >= 0)
                    samples[j][i] = std::chrono::duration<double, std::milli>(elapsed).count();
            }
        }
        for (auto& series : samples)
            std::sort(series.begin(), series.end());
        std::printf("roots=%u folders=%zu lookups=%zu->%zu median=%.3f->%.3f ms (CPU only)\n",
                    n, before.Folders.size(), before.FolderLookups, after.FolderLookups, samples[0][8], samples[1][8]);
    }
}

int main()
{
    Regressions();
    auto collapsed = MakeSmall();
    collapsed.ClosedFolders = {"", "A", "B", "C", "Empty", "日本語"};
    Compare(collapsed);
    auto oneOpen = collapsed;
    oneOpen.ClosedFolders.erase("B");
    oneOpen.ClosedFolders.emplace("B/Sub");
    Compare(oneOpen);
    for (const unsigned n : {1000u, 3000u, 15000u})
        Benchmark(n);
    std::puts("Outliner folder traversal regression passed");
}

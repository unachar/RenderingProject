#pragma once
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <future>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace AssetFolders
{
    inline bool IsGraphBakeDirectory(const std::string& name)
    {
        constexpr char suffix[] = "_GraphBake";
        constexpr std::size_t suffixLength = sizeof(suffix) - 1;
        return name.size() >= suffixLength &&
               _stricmp(name.c_str() + name.size() - suffixLength, suffix) == 0;
    }

    inline std::string AssetListKey(const std::filesystem::path& path)
    {
        const auto u8 = path.lexically_normal().generic_u8string();
        return std::string(u8.begin(), u8.end());
    }

    struct FolderNode
    {
        std::filesystem::path Path;
        std::string Name;
        std::string Key;
        std::vector<FolderNode> Children;
    };

    inline void BuildFolderTree(FolderNode& node, int depth)
    {
        node.Key = AssetListKey(node.Path);
        node.Children.clear();
        if (depth > 12)
        {
            return;
        }
        std::error_code ec;
        for (std::filesystem::directory_iterator it(node.Path, std::filesystem::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec))
        {
            if (!it->is_directory(ec))
            {
                continue;
            }
            FolderNode child;
            child.Path = it->path();
            const auto u8 = child.Path.filename().u8string();
            child.Name.assign(u8.begin(), u8.end());
            if ((!child.Name.empty() && child.Name[0] == '.') || IsGraphBakeDirectory(child.Name))
            {
                continue;
            }
            BuildFolderTree(child, depth + 1);
            node.Children.push_back(std::move(child));
        }
        std::sort(node.Children.begin(), node.Children.end(),
                  [](const FolderNode& a, const FolderNode& b) {
                      return _stricmp(a.Name.c_str(), b.Name.c_str()) < 0;
                  });
    }

    // UI reads only a complete snapshot. A forced refresh invalidates even a ready-but-unpublished
    // scan. Coalesce repeated requests without replacing a running future (its destructor can block).
    class FolderTreeCache
    {
      public:
        const FolderNode* Update(const std::filesystem::path& root, bool force, double now)
        {
            if (root != m_Root || force)
            {
                m_Root = root;
                m_Visible.reset();
                m_Dirty = true;
            }
            if (m_Pending.valid() && m_Pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                auto result = m_Pending.get();
                if (!m_Dirty)
                {
                    m_Visible = std::move(result);
                    m_NextScan = now + 2.0;
                }
            }
            if (!m_Pending.valid() && (m_Dirty || now >= m_NextScan))
            {
                m_Pending = std::async(std::launch::async, [root] {
                    FolderNode tree;
                    tree.Path = root;
                    tree.Name = "asset";
                    BuildFolderTree(tree, 0);
                    return tree;
                });
                m_Dirty = false;
            }
            return m_Visible ? &*m_Visible : nullptr;
        }

      private:
        std::filesystem::path m_Root;
        std::optional<FolderNode> m_Visible;
        std::future<FolderNode> m_Pending;
        double m_NextScan = 0.0;
        bool m_Dirty = true;
    };
}

#pragma once
#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

// One DrawHierarchyWindow call. Folder names and root order are snapshots, but
// EditorFolder on each live entity may change while drawing a popup or row.
class OutlinerFolderIndex
{
  public:
    template <class Draw>
    void VisitChildFolders(const std::vector<std::string>& folders, const std::string& parent, const Draw& draw)
    {
        if (!m_HasFolderIndex && m_ScannedFolder)
        {
            m_ChildFolders.reserve(folders.size());
            for (size_t i = 0; i < folders.size(); ++i)
            {
                const auto& folder = folders[i];
                const size_t slash = folder.rfind('/');
                if (slash != std::string::npos && slash + 1 < folder.size())
                {
                    m_ChildFolders[folder.substr(0, slash)].push_back(i);
                }
            }
            m_HasFolderIndex = true;
        }
        if (!m_HasFolderIndex)
        {
            // Avoid building an index if the user has opened only one folder.
            m_ScannedFolder = true;
            const auto prefix = parent + "/";
            for (const auto& folder : folders)
            {
                if (folder.size() > prefix.size() && folder.starts_with(prefix) &&
                    folder.find('/', prefix.size()) == std::string::npos)
                {
                    draw(folder);
                }
            }
            return;
        }

        const auto found = m_ChildFolders.find(parent);
        if (found != m_ChildFolders.end())
        {
            for (const size_t i : found->second)
            {
                draw(folders[i]);
            }
        }
    }

    void InvalidateRoots()
    {
        // Do not clear any buckets: a recursive draw can be iterating one.
        m_UseLiveFolders = true;
    }

    template <class Entity, class FolderOf, class Draw>
    void VisitRoots(const std::vector<Entity>& roots, const std::string& folder, const FolderOf& folderOf,
                    const Draw& draw, bool insideFolder = true)
    {
        if (!m_UseLiveFolders && !m_HasRootIndex && insideFolder && m_ScannedRoots)
        {
            for (size_t i = 0; i < roots.size(); ++i)
            {
                m_RootsByFolder[folderOf(roots[i])].push_back(i);
            }
            m_HasRootIndex = true;
        }
        size_t next = 0;
        if (!m_UseLiveFolders && m_HasRootIndex)
        {
            const auto found = m_RootsByFolder.find(folder);
            if (found == m_RootsByFolder.end())
            {
                return;
            }
            for (const size_t i : found->second)
            {
                draw(roots[i]);
                if (m_UseLiveFolders)
                {
                    // Continue the old live scan at this point in the original root order.
                    next = i + 1;
                    break;
                }
            }
            if (!m_UseLiveFolders)
            {
                return;
            }
        }

        m_ScannedRoots = true;
        for (; next < roots.size(); ++next)
        {
            const auto entity = roots[next];
            if (folderOf(entity) == folder)
            {
                draw(entity);
            }
        }
    }

  private:
    std::unordered_map<std::string, std::vector<size_t>> m_ChildFolders;
    std::unordered_map<std::string, std::vector<size_t>> m_RootsByFolder;
    bool m_ScannedFolder = false;
    bool m_ScannedRoots = false;
    bool m_HasFolderIndex = false;
    bool m_HasRootIndex = false;
    bool m_UseLiveFolders = false;
};

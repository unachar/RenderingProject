#pragma once
#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <future>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

struct AssetBrowserItem
{
    std::filesystem::path Path;
    std::string Name;
    std::string Key;
    bool IsDirectory = false;
    std::filesystem::file_time_type MetadataTime{};

    bool operator==(const AssetBrowserItem&) const = default;

    const std::filesystem::path& path() const
    {
        return Path;
    }
};

// Only the worker touches the filesystem. Published snapshots belong to the UI thread.
class AssetBrowserListing
{
  public:
    bool Update(const std::filesystem::path& directory, bool force, double now)
    {
        bool changed = false;
        if (directory != m_Directory || force)
        {
            m_Directory = directory;
            m_Items.clear();
            m_Error.clear();
            m_HasSnapshot = false;
            m_Dirty = true;
            // 変更前に開始したスキャンで古い名前を再表示しない。
            m_DiscardPending = m_Pending.valid();
            changed = true;
        }
        m_Dirty = m_Dirty || force;
        if (m_Pending.valid() && m_Pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto result = m_Pending.get();
            if (!m_DiscardPending && result.Directory == m_Directory)
            {
                if (m_Items != result.Items || m_Error != result.Error)
                {
                    m_Items = std::move(result.Items);
                    changed = true;
                }
                m_Error = result.Error;
                m_HasSnapshot = true;
                m_NextScan = now + 0.5;
            }
            m_DiscardPending = false;
        }
        if (!m_Pending.valid() && (m_Dirty || now >= m_NextScan))
        {
            m_Dirty = false;
            m_Pending = std::async(std::launch::async, [directory] {
                return Scan(directory);
            });
        }
        return changed;
    }

    const std::vector<AssetBrowserItem>& Items() const
    {
        return m_Items;
    }

    const std::error_code& Error() const
    {
        return m_Error;
    }

    // A periodic refresh keeps the published snapshot, including an empty directory
    // or an error. Only changing directories or explicitly rescanning clears it.
    bool HasSnapshot() const
    {
        return m_HasSnapshot;
    }

    bool Loading() const
    {
        return m_Dirty || m_Pending.valid();
    }

  private:
    struct Result
    {
        std::filesystem::path Directory;
        std::vector<AssetBrowserItem> Items;
        std::error_code Error;
    };

    static Result Scan(const std::filesystem::path& directory)
    {
        Result result;
        result.Directory = directory;
        try
        {
            std::unordered_map<std::filesystem::path, std::filesystem::file_time_type> metadataTimes;
            std::filesystem::directory_iterator iterator(directory, result.Error);
            if (result.Error)
            {
                // Windows directory enumeration can report a different native code for a file.
                std::error_code statusError;
                const auto status = std::filesystem::status(directory, statusError);
                if (!statusError && std::filesystem::exists(status) && !std::filesystem::is_directory(status))
                {
                    result.Error = std::make_error_code(std::errc::not_a_directory);
                }
            }
            const std::filesystem::directory_iterator end;
            while (!result.Error && iterator != end)
            {
                const auto& entry = *iterator;
                std::error_code statusError;
                const bool isDirectory = entry.is_directory(statusError);
                const auto utf8Name = entry.path().filename().generic_u8string();
                const std::string name(utf8Name.begin(), utf8Name.end());
                const auto utf8Extension = entry.path().extension().generic_u8string();
                std::string extension(utf8Extension.begin(), utf8Extension.end());
                std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char letter) {
                    return static_cast<char>(std::tolower(letter));
                });
                if (extension == ".meta")
                {
                    const auto source = entry.path().parent_path() / entry.path().stem();
                    std::error_code timeError;
                    metadataTimes[source] = entry.last_write_time(timeError);
                }
                bool hidden =
                    extension == ".meta" || extension == ".tmp" || extension == ".mtl" || extension == ".vgderived";
                if (isDirectory)
                {
                    hidden = hidden || name == "virtualgeometry-cache";
                    for (const char* prefix : {"__material_validation_", "__temporal_lighting_", "__gi_validation_",
                                               "__thumbnail_validation_"})
                    {
                        hidden = hidden || name.starts_with(prefix);
                    }
                }
                if (!hidden && !statusError)
                {
                    const auto utf8Key = entry.path().generic_u8string();
                    result.Items.push_back({entry.path(), name, std::string(utf8Key.begin(), utf8Key.end()), isDirectory});
                }
                iterator.increment(result.Error);
            }
            for (auto& item : result.Items)
            {
                const auto metadata = metadataTimes.find(item.path());
                if (metadata != metadataTimes.end())
                {
                    item.MetadataTime = metadata->second;
                }
            }
            std::sort(result.Items.begin(), result.Items.end(), [](const auto& first, const auto& second) {
                if (first.IsDirectory != second.IsDirectory)
                {
                    return first.IsDirectory > second.IsDirectory;
                }
                return first.Name < second.Name;
            });
        }
        catch (const std::filesystem::filesystem_error& error)
        {
            result.Error = error.code();
        }
        return result;
    }

    std::filesystem::path m_Directory;
    std::vector<AssetBrowserItem> m_Items;
    std::error_code m_Error;
    std::future<Result> m_Pending;
    double m_NextScan = 0.0;
    bool m_HasSnapshot = false;
    bool m_Dirty = false;
    bool m_DiscardPending = false;
};

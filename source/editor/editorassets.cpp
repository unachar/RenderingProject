#include "pch.h"
#include "niagarawindow.h"
#include "geometrynodewindow.h"
#include "unacodespacewindow.h"
#include "unablueprintwindow.h"
#include "../effects/niagara.h"
#include "../systems/scriptsystem.h"
#include "editorpreferences.h"
#include "editoricons.h"
#include "editorvectoricons.h"
#include "editormenus.h"
#include "proceduralio.h"
#include <chrono>
#include <ctime>
#include <functional>
#include "editorworkspace.h"
#include "materialmanager.h"
#include "materialgrapheditor.h"
#include "assetthumbnailmanager.h"
#include "assetbrowserlisting.h"
#include "editorassets.h"
#include "assetplacementpreview.h"
#include "fieldgraphplacement.h"
#include "graphicslog.h"
#include "thumbnailvalidation.h"
#include "imguimanager.h"
#include "proceduralstudiowindow.h"
#include "proceduralstudio.h"
#include "editorwidgets.h"
#include "materialsystem.h"
#include "modelmanager.h"
#include "projectmanager.h"
#include "staticmeshbake.h"
#include "virtualgeometry/virtualgeometrypagecache.h"
#include "virtualgeometry/virtualgeometrydebug.h"
#include "texturemanager.h"
#include "world.h"
#include "scenefile.h"
#include "scenehierarchy.h"
#include "assetregistry.h"
#include <json/json.h>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <DirectXCollision.h>
#include <ImGuizmo.h>
#include <imgui_internal.h>
#include <cstring>
#include <future>
#include "../../External/meshoptimizer/src/meshoptimizer.h"
#include <string_view>

using namespace EditorWidgets;

// コンテンツブラウザーの右クリックメニューの大きさ（文字・アイコン・余白の倍率）
static constexpr float kAssetMenuScale = 1.3f;

namespace
{
    AssetBrowserListing startupListing;
    int assetBrowserSubmittedFrame = -1;
    // アセットブラウザ内でフォルダをドラッグするときのペイロード（wchar_t のパス、終端込み）
    constexpr const char* kAssetDirectoryPayload = "ASSET_DIR";
    // 複数選択をまとめてドラッグするときのペイロード（中身は件数。パスは m_DraggedAssetPaths）
    constexpr const char* kAssetMultiPayload = "ASSET_MULTI";

    // ImGui の入力（UTF-8）→ path。u8path は C++20 で非推奨のため自前で変換
    filesystem::path Utf8ToPath(const char* text)
    {
        if (!text || text[0] == '\0')
        {
            return {};
        }
        const int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
        if (length <= 1)
        {
            return {};
        }
        wstring wide(static_cast<size_t>(length - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
        return filesystem::path(wide);
    }

    // ---- サムネイルの無いアセットのアイコン（cellSize 四方。サムネイル画像と同じ大きさ）
    //  UE5 のコンテンツブラウザーと同じく、暗いタイルの中央に種類の色で単色アイコンを描く
    void DrawAssetIcon(ImDrawList* drawList, const ImVec2& origin, float size, const VectorIcons::AssetVisual& visual,
                       bool isDirectory)
    {
        const ImVec2 maxCorner(origin.x + size, origin.y + size);
        const float rounding = (std::max)(2.0f, size * 0.04f);
        if (isDirectory)
        {
            // フォルダはタイルを敷かず、大きなフォルダの形だけ（UE5 と同じ）
            const float unit = size / 16.0f;
            const auto at = [&](float x, float y) { return ImVec2(origin.x + x * unit, origin.y + y * unit); };
            const ImU32 back = VectorIcons::Shade(visual.Color, 0.78f);
            const ImU32 front = visual.Color;
            drawList->AddRectFilled(at(1.5f, 3.0f), at(6.8f, 5.2f), back, unit * 0.8f, ImDrawFlags_RoundCornersTop);
            drawList->AddRectFilled(at(1.5f, 4.2f), at(14.5f, 13.2f), back, unit * 0.8f);
            drawList->AddRectFilled(at(1.5f, 5.8f), at(14.5f, 13.2f), front, unit * 0.8f);
            drawList->AddRectFilled(at(1.5f, 5.8f), at(14.5f, 6.3f), VectorIcons::Shade(front, 1.18f));
            return;
        }
        // 種類の色をほんのり混ぜた、上から下へ暗くなるタイル
        const ImVec4 tint = ImGui::ColorConvertU32ToFloat4(visual.Color);
        const ImU32 top = ImGui::ColorConvertFloat4ToU32(
            ImVec4(0.13f + tint.x * 0.10f, 0.13f + tint.y * 0.10f, 0.14f + tint.z * 0.10f, 1.0f));
        const ImU32 bottom = ImGui::ColorConvertFloat4ToU32(ImVec4(0.085f, 0.085f, 0.09f, 1.0f));
        drawList->AddRectFilled(origin, maxCorner, bottom, rounding);
        drawList->AddRectFilledMultiColor(ImVec2(origin.x, origin.y + rounding), ImVec2(maxCorner.x, maxCorner.y - rounding),
                                          top, top, bottom, bottom);
        drawList->AddRectFilled(origin, ImVec2(maxCorner.x, origin.y + rounding + 1.0f), top, rounding,
                                ImDrawFlags_RoundCornersTop);
        // 中央のアイコン（小さいセルでは大きめに見せる）
        const float iconSize = size < 40.0f ? size * 0.78f : size * 0.46f;
        const ImVec2 iconMin(origin.x + (size - iconSize) * 0.5f, origin.y + (size - iconSize) * 0.5f);
        VectorIcons::Draw(drawList, iconMin, iconSize, visual.Glyph, VectorIcons::Shade(visual.Color, 1.12f));
    }

    string PathToUtf8(const filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return string(text.begin(), text.end());
    }

    filesystem::path CanonicalOf(const filesystem::path& path)
    {
        error_code ec;
        const filesystem::path absolute = filesystem::absolute(path, ec);
        if (ec)
        {
            return path.lexically_normal();
        }
        filesystem::path canonical = filesystem::weakly_canonical(absolute, ec);
        return ec ? absolute.lexically_normal() : canonical;
    }

    // child が parent と同じ、または parent の中にあるか（字句比較。両方 CanonicalOf 済みを想定）
    bool IsSameOrInside(const filesystem::path& child, const filesystem::path& parent)
    {
        const filesystem::path relative = child.lexically_relative(parent);
        if (relative.empty())
        {
            return false;
        }
        const auto first = *relative.begin();
        return first != "..";
    }

    // 作業フォルダからの相対パス（ブラウザが扱う "asset/..." 形式に揃える）
    filesystem::path ToWorkingRelative(const filesystem::path& path)
    {
        error_code ec;
        const filesystem::path relative = filesystem::relative(path, filesystem::current_path(ec), ec);
        return ec || relative.empty() ? path.lexically_normal() : relative;
    }

    // oldPrefix 自身、または oldPrefix/ 以下を指す文字列パスを newPrefix に付け替える
    bool RemapPathString(string& value, const string& oldPrefix, const string& newPrefix)
    {
        if (value.empty() || oldPrefix.empty())
        {
            return false;
        }
        string normalized = value;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        if (normalized == oldPrefix)
        {
            value = newPrefix;
            return true;
        }
        if (normalized.size() > oldPrefix.size() && normalized.compare(0, oldPrefix.size(), oldPrefix) == 0 &&
            normalized[oldPrefix.size()] == '/')
        {
            value = newPrefix + normalized.substr(oldPrefix.size());
            return true;
        }
        return false;
    }
}

bool ImGuiManager::StartupAssetBrowserReady()
{
    // 復元直後の寸法計測だけで描かれたタブは、その後一覧をポーリングしない。
    // 表示中の一覧も、定期更新中に前の結果を描けるならもう待たなくてよい。
    return assetBrowserSubmittedFrame != ImGui::GetFrameCount() || startupListing.HasSnapshot();
}

namespace
{
    using AssetFolders::AssetListKey;
    using AssetFolders::FolderNode;
    using AssetFolders::IsGraphBakeDirectory;

    int g_AssetBrowserItemCount = 0; // 前のフレームの一覧の件数（ツールバーの行に表示）

    // #8 付属ファイル（元のアセットの横に自動で作られるもの）
    bool IsCompanionFile(const string& name)
    {
        const auto endsWith = [&](const char* suffix) {
            const size_t length = strlen(suffix);
            return name.size() >= length && _stricmp(name.c_str() + name.size() - length, suffix) == 0;
        };
        return endsWith(".graph.json") || endsWith(".graph.recovery.json") || endsWith(".meta");
    }

    bool IsSceneAsset(const filesystem::path& path)
    {
        return _wcsicmp(path.extension().c_str(), L".scene") == 0;
    }

    // #8 種類フィルター
    bool PassAssetTypeFilter(const AssetBrowserItem& item, EditorPreferences::AssetFilter filter)
    {
        using EditorPreferences::AssetFilter;
        if (filter == AssetFilter::All)
        {
            return true;
        }
        if (item.IsDirectory)
        {
            return filter == AssetFilter::Folder;
        }
        const AssetType type = AssetRegistry::Classify(item.Path);
        switch (filter)
        {
            case AssetFilter::Material:
                return type == AssetType::Material;
            case AssetFilter::Texture:
                return type == AssetType::Texture;
            case AssetFilter::Mesh:
                return type == AssetType::Mesh;
            case AssetFilter::Scene:
                return IsSceneAsset(item.Path);
            case AssetFilter::Other:
                return type == AssetType::Prefab || (type == AssetType::Unknown && !IsSceneAsset(item.Path));
            default:
                return false;
        }
    }

    const char* AssetTypeLabel(const AssetBrowserItem& item, const VectorIcons::AssetVisual& visual)
    {
        if (!item.IsDirectory && IsCompanionFile(item.Name))
        {
            return "付属ファイル";
        }
        return visual.TypeName;
    }

    // #9 お気に入り / 最近使ったもの（EditorPreferences に '|' 区切りの UTF-8 パスで保存）
    const unordered_set<string>& CachedFavoriteAssetKeys()
    {
        static string cachedRawFavorites;
        static unordered_set<string> cachedFavoriteSet;
        const string& currentFavorites = EditorPreferences::Get().AssetFavorites;
        if (cachedRawFavorites != currentFavorites)
        {
            cachedRawFavorites = currentFavorites;
            cachedFavoriteSet.clear();
            const auto favorites = EditorPreferences::SplitList(currentFavorites);
            cachedFavoriteSet.reserve(favorites.size());
            for (const string& key : favorites)
            {
                cachedFavoriteSet.insert(key);
            }
        }
        return cachedFavoriteSet;
    }

    bool IsFavoriteAssetKey(const string& normalizedKey)
    {
        return CachedFavoriteAssetKeys().contains(normalizedKey);
    }

    bool IsFavoriteAsset(const filesystem::path& path)
    {
        return IsFavoriteAssetKey(AssetListKey(path));
    }

    void ToggleFavoriteAsset(const filesystem::path& path)
    {
        auto favorites = EditorPreferences::SplitList(EditorPreferences::Get().AssetFavorites);
        const string key = AssetListKey(path);
        const auto found = std::find(favorites.begin(), favorites.end(), key);
        if (found != favorites.end())
        {
            favorites.erase(found);
        }
        else
        {
            favorites.push_back(key);
        }
        EditorPreferences::Get().AssetFavorites = EditorPreferences::JoinList(favorites);
    }

    void PushRecentAsset(const filesystem::path& path)
    {
        auto recent = EditorPreferences::SplitList(EditorPreferences::Get().AssetRecent);
        const string key = AssetListKey(path);
        recent.erase(std::remove(recent.begin(), recent.end(), key), recent.end());
        recent.insert(recent.begin(), key);
        if (recent.size() > 12)
        {
            recent.resize(12);
        }
        EditorPreferences::Get().AssetRecent = EditorPreferences::JoinList(recent);
    }

    filesystem::path AssetListPath(const string& key)
    {
        return filesystem::path(std::u8string(key.begin(), key.end()));
    }

    string FormatFileSize(uintmax_t bytes)
    {
        char text[32];
        if (bytes < 1024)
            snprintf(text, sizeof(text), "%llu B", static_cast<unsigned long long>(bytes));
        else if (bytes < 1024ull * 1024)
            snprintf(text, sizeof(text), "%.1f KB", bytes / 1024.0);
        else if (bytes < 1024ull * 1024 * 1024)
            snprintf(text, sizeof(text), "%.1f MB", bytes / (1024.0 * 1024.0));
        else
            snprintf(text, sizeof(text), "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
        return text;
    }

    string FormatFileTime(filesystem::file_time_type time)
    {
        if (time == filesystem::file_time_type{})
        {
            return "-";
        }
        const auto system = std::chrono::clock_cast<std::chrono::system_clock>(time);
        const std::time_t value = std::chrono::system_clock::to_time_t(system);
        std::tm local{};
        localtime_s(&local, &value);
        char text[32];
        strftime(text, sizeof(text), "%Y/%m/%d %H:%M", &local);
        return text;
    }

    struct CachedShortcutEntry
    {
        string Key;
        filesystem::path Path;
        string DisplayName;
        bool Exists = false;
        bool IsDirectory = false;
    };

    struct CachedShortcutList
    {
        string RawList;
        double NextRefreshTime = 0.0;
        vector<CachedShortcutEntry> Items;
    };

    void RefreshShortcutListIfNeeded(CachedShortcutList& cache, const string& rawList, double currentTime, bool forceRefresh)
    {
        const bool listChanged = cache.RawList != rawList;
        const bool expired = currentTime >= cache.NextRefreshTime;
        if (!listChanged && !expired && !forceRefresh)
        {
            return;
        }
        cache.RawList = rawList;
        cache.NextRefreshTime = currentTime + 2.0;
        cache.Items.clear();
        const auto keys = EditorPreferences::SplitList(rawList);
        cache.Items.reserve(keys.size());
        for (const string& key : keys)
        {
            CachedShortcutEntry entry;
            entry.Key = key;
            entry.Path = AssetListPath(key);
            error_code statusError;
            entry.Exists = filesystem::exists(entry.Path, statusError) && !statusError;
            if (entry.Exists)
            {
                error_code dirError;
                entry.IsDirectory = filesystem::is_directory(entry.Path, dirError) && !dirError;
                const auto fileNameUtf8 = entry.Path.filename().u8string();
                entry.DisplayName.assign(fileNameUtf8.begin(), fileNameUtf8.end());
            }
            cache.Items.push_back(std::move(entry));
        }
    }
}

void ImGuiManager::DrawAssetBrowserWindow()
{
    if (m_AssetBrowserStandalone && !EditorWorkspaceManager::Get().Registry().IsDrawingContentDrawer())
    {
        ImGui::SetNextWindowFocus();
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(40, 60), ImGuiCond_Once);
        ImGui::SetNextWindowSize(ImVec2(1000, 480), ImGuiCond_Once);
    }
    else
    {
        ImGui::SetNextWindowSize(ImVec2(720.0f, 260.0f), ImGuiCond_FirstUseEver);
    }
    if (!EditorWindowRegistry::BeginEditorWindow("プロジェクト", &m_ShowAssetBrowser))
    {
        ImGui::End();
        return;
    }
    m_AssetBrowserFocused |= ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    static filesystem::path revealedPrefab;
    static bool scrollToPrefab = false;
    filesystem::path createdPrefab;
    const auto acceptFolderDrop = [&](const filesystem::path& directory) {
        if (auto created = AcceptAssetMoveDrop(directory); !created.empty())
        {
            createdPrefab = std::move(created);
        }
    };

    error_code ec;
    static bool assetRootChecked = false;
    if (!assetRootChecked)
    {
        filesystem::create_directories(m_AssetRoot, ec);
        assetRootChecked = !ec;
    }
    if (m_CurrentAssetDirectory.empty())
    {
        m_CurrentAssetDirectory = m_AssetRoot;
    }

    ImGui::BeginDisabled(m_CurrentAssetDirectory == m_AssetRoot);
    if (ImGui::Button("上へ"))
    {
        m_CurrentAssetDirectory = m_CurrentAssetDirectory.parent_path();
        m_SelectedAssetPath.clear();
    }
    ImGui::EndDisabled();
    if (m_CurrentAssetDirectory != m_AssetRoot && ImGui::BeginDragDropTarget())
    {
        acceptFolderDrop(m_CurrentAssetDirectory.parent_path());
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine();
    if (ImGui::Button("再スキャン"))
    {
        MaterialManager::Refresh();
        m_AssetBrowserRescan = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("ルート"))
    {
        m_CurrentAssetDirectory = m_AssetRoot;
        m_SelectedAssetPath.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button("+ 作成"))
    {
        ImGui::OpenPopup("CreateAssetPopup");
    }

    // パンくずリスト：クリックで移動、アセットをドロップするとそのフォルダへ移動
    // （ツールバーと同じ行に置き、縦の行数を減らしてアセット一覧の高さを確保する）
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::AlignTextToFramePadding();
    {
        const filesystem::path relative = m_CurrentAssetDirectory.lexically_relative(m_AssetRoot);
        vector<filesystem::path> crumbs{m_AssetRoot};
        if (!relative.empty() && relative != "." && *relative.begin() != "..")
        {
            filesystem::path accumulated = m_AssetRoot;
            for (const auto& part : relative)
            {
                if (part.empty() || part == ".")
                {
                    continue;
                }
                accumulated /= part;
                crumbs.push_back(accumulated);
            }
        }
        filesystem::path navigateTo;
        for (size_t index = 0; index < crumbs.size(); ++index)
        {
            ImGui::PushID(static_cast<int>(index));
            if (index > 0)
            {
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::TextDisabled(">");
                ImGui::SameLine(0.0f, 2.0f);
            }
            const string label = PathToUtf8(crumbs[index].filename());
            if (ImGui::Button(label.empty() ? "asset" : label.c_str()))
            {
                navigateTo = crumbs[index];
            }
            if (ImGui::BeginDragDropTarget())
            {
                acceptFolderDrop(crumbs[index]);
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
        }
        if (!navigateTo.empty() && navigateTo != m_CurrentAssetDirectory)
        {
            m_CurrentAssetDirectory = navigateTo;
            m_SelectedAssetPath.clear();
        }
    }

    // ---- 件数（選択数）と操作ヒント：以前の最下行をツールバーの行へ移動
    {
        ImGui::SameLine(0.0f, 12.0f);
        const int selectedCount = static_cast<int>(m_SelectedAssetKeys.size());
        if (selectedCount > 1)
        {
            ImGui::TextDisabled("%d 件中 %d 個を選択", g_AssetBrowserItemCount, selectedCount);
        }
        else
        {
            ImGui::TextDisabled("%d 件", g_AssetBrowserItemCount);
        }
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::TextDisabled("(?)");
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(selectedCount > 1
                                  ? "Ctrl+クリック: 追加・解除\nShift+クリック: 範囲\nドラッグ: まとめて移動"
                                  : "ダブルクリック: 開く・適用\nCtrl・Shift+クリック: 複数選択\n"
                                    "ドラッグ: 配置・移動\n右クリック: 作成\nCtrl+ホイール: サムネイルサイズ");
        }
    }

    static char folderName[128] = "NewFolder";
    static char fileName[128] = "NewMaterial.material";
    static AssetHandle moveHandle = 0;
    static char movePath[512]{};
    bool moveRequested = false;
    if (ImGui::BeginPopup("CreateAssetPopup"))
    {
        ImGui::InputText("フォルダ名", folderName, IM_ARRAYSIZE(folderName));
        if (ImGui::Button("フォルダ作成") && folderName[0] != '\0')
        {
            const filesystem::path path = MakeUniqueAssetPath(m_CurrentAssetDirectory, Utf8ToPath(folderName), {});
            filesystem::create_directories(path, ec);
            if (!ec)
            {
                AddLog("フォルダ作成: %s", PathToUtf8(path).c_str());
            }
            m_AssetBrowserRescan = true;
        }
        ImGui::Separator();
        ImGui::InputText("ファイル名", fileName, IM_ARRAYSIZE(fileName));
        if (ImGui::Button("Material作成"))
        {
            filesystem::path stem = Utf8ToPath(fileName).stem();
            if (stem.empty())
            {
                stem = "NewMaterial";
            }
            const filesystem::path materialPath = MakeUniqueAssetPath(m_CurrentAssetDirectory, stem, ".material");
            CreateAssetFile(materialPath);
            m_SelectedAssetPath = materialPath;
            m_AssetBrowserRescan = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Scene作成"))
        {
            CreateSceneAsset(m_CurrentAssetDirectory);
            ImGui::CloseCurrentPopup();
        }

        if (ImGui::Button("ファイル作成") && fileName[0] != '\0')
        {
            const filesystem::path name = Utf8ToPath(fileName);
            const filesystem::path newPath =
                MakeUniqueAssetPath(m_CurrentAssetDirectory, name.stem(), name.extension());
            CreateAssetFile(newPath);
            m_AssetBrowserRescan = true;
        }
        ImGui::EndPopup();
    }

    // ---- 同じ行の右側：検索 / サムネイルサイズ / サムネイル更新（右寄せ）
    //  幅が足りないときだけ次の行へ折り返す
    const ImGuiStyle& style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    auto& browserPrefs = EditorPreferences::Get();
    // UI スケールを上げたときに文字だけ大きくなって欄からはみ出さないよう、幅もスケールする
    const float browserScale = browserPrefs.UiScale;
    const float sliderWidth = 120.0f * browserScale;
    const float iconButton = ImGui::GetFrameHeight() + style.FramePadding.x;
    const float refreshWidth = iconButton;
    const float typeWidth = 110.0f * browserScale;
    const float searchMin = 140.0f * browserScale, searchMax = 320.0f * browserScale;
    // 種類フィルター / 検索 / サイズ / 表示切り替え ×2 / サムネイル更新
    const float rightFixed = typeWidth + spacing + sliderWidth + spacing + iconButton * 2.0f + spacing * 2.0f +
                             refreshWidth + spacing;
    ImGui::SameLine(0.0f, 16.0f);
    float rightAvail = ImGui::GetContentRegionAvail().x;
    if (rightAvail < rightFixed + searchMin)
    {
        ImGui::NewLine(); // 狭いパネル：2 行目へ
        rightAvail = ImGui::GetContentRegionAvail().x;
    }
    const float searchWidth = (std::min)(searchMax, rightAvail - rightFixed);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(0.0f, rightAvail - rightFixed - searchWidth));

    static ImGuiTextFilter assetFilter;
    static vector<filesystem::path> pendingDeletePaths;
    bool deleteRequested = false;
    // #8 種類フィルター
    {
        using EditorPreferences::AssetFilter;
        ImGui::SetNextItemWidth(typeWidth);
        if (ImGui::BeginCombo("##AssetTypeFilter", EditorPreferences::AssetFilterName(browserPrefs.AssetTypeFilter)))
        {
            for (int i = 0; i < static_cast<int>(AssetFilter::Count); ++i)
            {
                const auto filter = static_cast<AssetFilter>(i);
                if (ImGui::Selectable(EditorPreferences::AssetFilterName(filter), browserPrefs.AssetTypeFilter == filter))
                {
                    browserPrefs.AssetTypeFilter = filter;
                }
            }
            ImGui::Separator();
            ImGui::Checkbox("付属ファイルを隠す", &browserPrefs.AssetHideCompanions);
            ImGui::SetItemTooltip(".graph.json などは元のアセットと一緒に移動・複製されます");
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("種類で絞り込み");
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    {
        // DrawSearchField は残り幅いっぱいに広がるので、子領域で幅を制限する
        ImGui::BeginChild("AssetSearchArea", ImVec2(searchWidth, ImGui::GetFrameHeight()), false,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                              ImGuiWindowFlags_NoBackground);
        DrawSearchField("AssetSearch", "ファイル名で検索...", assetFilter);
        ImGui::EndChild();
    }
    ImGui::EndGroup();
    ImGui::SameLine();
    int thumbnailSize = static_cast<int>(AssetThumbnailManager::Settings().Size);
    ImGui::SetNextItemWidth(sliderWidth);
    if (ImGui::SliderInt("##ThumbnailSize", &thumbnailSize, 32, 256, "サイズ %d px"))
    {
        AssetThumbnailManager::Settings().Size = static_cast<UINT>(thumbnailSize);
    }
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        SaveProjectSettings();
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("サムネイルサイズ（Ctrl+ホイールでも変更）");
    }
    // #9 表示切り替え（サムネイル / 一覧）、#7 フォルダツリー
    ImGui::SameLine();
    if (ImGui::Button(browserPrefs.AssetListView ? EditorIcons::GridView() : EditorIcons::ListView(),
                      ImVec2(iconButton, 0.0f)))
    {
        browserPrefs.AssetListView = !browserPrefs.AssetListView;
    }
    ImGui::SetItemTooltip(browserPrefs.AssetListView ? "サムネイル表示に切り替え" : "一覧表示に切り替え（名前 / 種類 / サイズ / 更新日）");
    ImGui::SameLine();
    if (ImGui::Button(EditorIcons::Folder(), ImVec2(iconButton, 0.0f)))
    {
        browserPrefs.AssetFolderTree = !browserPrefs.AssetFolderTree;
    }
    ImGui::SetItemTooltip(browserPrefs.AssetFolderTree ? "フォルダツリーを隠す" : "フォルダツリーを表示");
    ImGui::SameLine();
    if (ImGui::Button((std::string(EditorIcons::Refresh()) + "##ThumbRefresh").c_str(), ImVec2(refreshWidth, 0.0f)))
    {
        AssetThumbnailManager::Refresh();
    }
    ImGui::SetItemTooltip("サムネイル更新");

    // ---- #7 左：フォルダツリー（お気に入り / 最近使ったもの / フォルダ）
    if (browserPrefs.AssetFolderTree)
    {
        static AssetFolders::FolderTreeCache folderTree;
        static CachedShortcutList favoriteShortcutCache;
        static CachedShortcutList recentShortcutCache;
        const double currentTime = ImGui::GetTime();
        const FolderNode* root = folderTree.Update(m_AssetRoot, m_AssetBrowserRescan, currentTime);
        RefreshShortcutListIfNeeded(favoriteShortcutCache, browserPrefs.AssetFavorites, currentTime, m_AssetBrowserRescan);
        RefreshShortcutListIfNeeded(recentShortcutCache, browserPrefs.AssetRecent, currentTime, m_AssetBrowserRescan);
        ImGui::BeginChild("AssetFolderTree", ImVec2(browserPrefs.AssetTreeWidth, 0.0f), true);
        filesystem::path navigate;
        filesystem::path selectInFolder;
        const auto drawShortcutList = [&](const char* title, const CachedShortcutList& shortcutCache, bool favorites) {
            ImGui::SetNextItemOpen(true, ImGuiCond_Once);
            if (!ImGui::TreeNodeEx(title, ImGuiTreeNodeFlags_SpanAvailWidth))
            {
                return;
            }
            if (shortcutCache.Items.empty())
            {
                // ツリーは幅が狭いので、案内は切れずに折り返す
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextDisabled(favorites ? "アセットを右クリック →「お気に入りに追加」" : "まだありません");
                ImGui::PopTextWrapPos();
            }
            const char* icon = EditorIcons::History();
            if (favorites)
            {
                icon = EditorIcons::StarFill();
            }
            for (const CachedShortcutEntry& entry : shortcutCache.Items)
            {
                if (!entry.Exists)
                {
                    continue;
                }
                ImGui::PushID(entry.Key.c_str());
                char labelBuffer[512];
                snprintf(labelBuffer, sizeof(labelBuffer), "%s %s", icon, entry.DisplayName.c_str());
                if (ImGui::Selectable(labelBuffer))
                {
                    if (entry.IsDirectory)
                    {
                        navigate = entry.Path;
                    }
                    else
                    {
                        navigate = entry.Path.parent_path();
                        selectInFolder = entry.Path;
                    }
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !entry.IsDirectory)
                {
                    OpenAssetItem(entry.Path);
                }
                ImGui::SetItemTooltip("%s", entry.Key.c_str());
                if (favorites && ImGui::BeginPopupContextItem("FavoriteContext"))
                {
                    if (ImGui::MenuItem("お気に入りから外す"))
                    {
                        ToggleFavoriteAsset(entry.Path);
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            if (!favorites && !shortcutCache.Items.empty() && ImGui::SmallButton("履歴を消去"))
            {
                EditorPreferences::Get().AssetRecent.clear();
            }
            ImGui::TreePop();
        };
        drawShortcutList("お気に入り", favoriteShortcutCache, true);
        drawShortcutList("最近使ったもの", recentShortcutCache, false);
        ImGui::Separator();
        const string currentDirectoryKey = AssetListKey(m_CurrentAssetDirectory);
        std::function<void(const FolderNode&)> drawFolder = [&](const FolderNode& node) {
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick |
                                       ImGuiTreeNodeFlags_SpanAvailWidth;
            if (node.Children.empty())
            {
                flags |= ImGuiTreeNodeFlags_Leaf;
            }
            const bool current = node.Key == currentDirectoryKey;
            if (current)
            {
                flags |= ImGuiTreeNodeFlags_Selected;
            }
            // 今いるフォルダまでの親は開いておく（文字列プレフィックス比較で毎フレームのパス正規化を避ける）
            const bool isAncestor = !current &&
                                    currentDirectoryKey.size() > node.Key.size() &&
                                    currentDirectoryKey.compare(0, node.Key.size(), node.Key) == 0 &&
                                    currentDirectoryKey[node.Key.size()] == '/';
            if (isAncestor)
            {
                ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);
            }
            ImGui::PushID(node.Key.c_str());
            const bool open = ImGui::TreeNodeEx("##Folder", flags, "%s %s", EditorIcons::Folder(), node.Name.c_str());
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
            {
                navigate = node.Path;
            }
            if (ImGui::BeginDragDropTarget())
            {
                acceptFolderDrop(node.Path); // アセット / フォルダをドロップして移動
                ImGui::EndDragDropTarget();
            }
            if (EditorMenus::BeginLargePopupContextItem("FolderTreeContext", kAssetMenuScale))
            {
                const char* favoriteActionLabel = "お気に入りに追加";
                if (IsFavoriteAssetKey(node.Key))
                {
                    favoriteActionLabel = "お気に入りから外す";
                }
                if (ImGui::MenuItem(favoriteActionLabel))
                {
                    ToggleFavoriteAsset(node.Path);
                }
                if (EditorMenus::Menu(VectorIcons::Icon::Add, "このフォルダに作成"))
                {
                    DrawAssetCreateMenuItems(node.Path);
                    ImGui::EndMenu();
                }
                EditorMenus::EndLargePopup();
            }
            if (open)
            {
                for (const auto& child : node.Children)
                {
                    drawFolder(child);
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        };
        if (root)
        {
            ImGui::SetNextItemOpen(true, ImGuiCond_Once);
            drawFolder(*root);
        }
        else
        {
            ImGui::TextDisabled("フォルダを読み込み中...");
        }
        ImGui::EndChild();
        if (!navigate.empty())
        {
            m_CurrentAssetDirectory = navigate;
            if (!selectInFolder.empty())
            {
                SelectAssetOnly(selectInFolder);
            }
            else
            {
                m_SelectedAssetPath.clear();
            }
        }
        // ツリーと一覧の境界：ドラッグで幅を変える
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::InvisibleButton("##AssetTreeSplitter", ImVec2(5.0f, (std::max)(1.0f, ImGui::GetContentRegionAvail().y)));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        }
        if (ImGui::IsItemActive())
        {
            browserPrefs.AssetTreeWidth =
                std::clamp(browserPrefs.AssetTreeWidth + ImGui::GetIO().MouseDelta.x, 100.0f, 600.0f);
        }
        ImGui::SameLine(0.0f, 0.0f);
    }

    // #9 一覧表示：小さいアイコン + 名前 / 種類 / サイズ / 更新日の行
    const bool listView = browserPrefs.AssetListView;
    const float cellSize = listView ? ImGui::GetTextLineHeight() * 1.4f : static_cast<float>(thumbnailSize);
    // タイル：サムネイル + 種類の色の帯 + 名前 + 種類名（UE のコンテンツブラウザーと同じ 2 行）
    const float kTypeStripHeight = 3.0f;
    const float smallLineHeight = ImGui::GetTextLineHeight() * 0.85f;
    const float rowHeight = listView ? cellSize + 4.0f
                                     : cellSize + kTypeStripHeight + ImGui::GetTextLineHeight() + smallLineHeight + 14.0f;
    // 矢印キーは自前で処理するため、このリストでは ImGui のキーボードナビゲーションを止める
    ImGui::BeginChild("AssetList", ImVec2(0, 0), true,
                      ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoNavInputs |
                          (ImGui::GetIO().KeyCtrl ? ImGuiWindowFlags_NoScrollWithMouse : 0));
    const bool listFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    // Ctrl+ホイールでサムネイルサイズを変える（一覧の上だけ）
    if (!listView && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::GetIO().KeyCtrl &&
        ImGui::GetIO().MouseWheel != 0.0f)
    {
        const int resized = std::clamp(thumbnailSize + static_cast<int>(ImGui::GetIO().MouseWheel * 8.0f), 32, 256);
        if (resized != thumbnailSize)
        {
            AssetThumbnailManager::Settings().Size = static_cast<UINT>(resized);
            SaveProjectSettings();
        }
    }
    SyncAssetSelection();

    auto& listing = startupListing;
    assetBrowserSubmittedFrame = ImGui::GetFrameCount();
    static vector<AssetBrowserItem> entries;
    static unordered_map<string, AssetHandle> browserHandles;
    static filesystem::path listedDirectory;
    static string listedFilter;
    // 検索文字列 + 種類フィルター + 付属ファイルの表示（どれかが変わったら作り直す）
    if (!revealedPrefab.empty() &&
        (m_SelectedAssetPath != revealedPrefab || m_CurrentAssetDirectory != revealedPrefab.parent_path()))
    {
        revealedPrefab.clear();
        scrollToPrefab = false;
    }
    const string currentFilter = string(assetFilter.InputBuf) + "\x1F" +
                                 std::to_string(static_cast<int>(browserPrefs.AssetTypeFilter)) +
                                 (browserPrefs.AssetHideCompanions ? "h" : "s") + "\x1F" + PathToUtf8(revealedPrefab);
    const bool directoryChanged = listedDirectory != m_CurrentAssetDirectory;
    const bool forceScan = m_AssetBrowserRescan;
    m_AssetBrowserRescan = false;
    if (directoryChanged || forceScan)
    {
        browserHandles.clear();
    }
    const bool listingChanged = listing.Update(m_CurrentAssetDirectory, forceScan, ImGui::GetTime());
    if (listingChanged)
    {
        browserHandles.clear();
    }
    if (listingChanged || directoryChanged || listedFilter != currentFilter)
    {
        entries.clear();
        listedDirectory = m_CurrentAssetDirectory;
        listedFilter = currentFilter;
        for (const auto& entry : listing.Items())
        {
            const bool reveal = !revealedPrefab.empty() && entry.path() == revealedPrefab;
            if (!reveal && ((entry.IsDirectory && IsGraphBakeDirectory(entry.Name)) ||
                            !assetFilter.PassFilter(entry.Name.c_str()) ||
                            !PassAssetTypeFilter(entry, browserPrefs.AssetTypeFilter) ||
                            (browserPrefs.AssetHideCompanions && !entry.IsDirectory && IsCompanionFile(entry.Name))))
            {
                continue;
            }
            entries.push_back(entry);
        }
    }
    if (listing.Error())
    {
        ImGui::TextWrapped("フォルダを読み込めません: %s", listing.Error().message().c_str());
        if (m_CurrentAssetDirectory != m_AssetRoot &&
            (listing.Error() == errc::no_such_file_or_directory || listing.Error() == errc::not_a_directory))
        {
            m_CurrentAssetDirectory = m_AssetRoot;
            ClearAssetSelection();
        }
    }
    else if (entries.empty())
    {
        if (listing.Loading())
        {
            ImGui::TextUnformatted("フォルダを読み込み中...");
        }
        else
        {
            ImGui::TextWrapped("表示するアセットがありません。");
        }
    }

    const auto browserHandle = [&](const filesystem::path& path, AssetType type, const string* listedKey = nullptr) {
        // 一覧のキーは Scan 済みの汎用 UTF-8 パス。選択パスの単独要求だけはその場で変換する。
        auto [found, inserted] = listedKey ? browserHandles.try_emplace(*listedKey, 0)
                                           : browserHandles.try_emplace(PathToUtf8(path), 0);
        if (inserted)
        {
            string error;
            found->second = MaterialManager::Registry().Register(path, type, error);
            if (found->second == 0)
            {
                // 非同期の一覧には、移動・削除前の項目が残っていることがある。
                error_code statusError;
                if (!filesystem::exists(path, statusError) && !statusError)
                {
                    m_AssetBrowserRescan = true;
                    return AssetHandle{0};
                }
                AddLog("アセットの登録に失敗: %s (%s)", found->first.c_str(), error.c_str());
            }
        }
        return found->second;
    };
    if (!m_SelectedAssetPath.empty())
    {
        const auto selectedType = AssetRegistry::Classify(m_SelectedAssetPath);
        if (selectedType == AssetType::Mesh)
        {
            VirtualGeometryDebug::DrawAssetInspector(m_SelectedAssetPath);
        }
        if (selectedType != AssetType::Unknown)
        {
            const auto handle = browserHandle(m_SelectedAssetPath, selectedType);
            AssetThumbnailManager::Request(handle, ThumbnailPriority::Selected);
        }
    }
    const int columnCount =
        listView ? 1 : std::clamp(static_cast<int>(ImGui::GetContentRegionAvail().x / (cellSize + 16.0f)), 1, 64);
    // #9 一覧表示の列（名前の右に 種類 / サイズ / 更新日）
    const float listTypeWidth = 90.0f, listSizeWidth = 80.0f, listTimeWidth = 130.0f;
    if (listView)
    {
        const float x0 = ImGui::GetCursorScreenPos().x;
        const float right = x0 + ImGui::GetContentRegionAvail().x;
        const float y = ImGui::GetCursorScreenPos().y;
        ImDrawList* header = ImGui::GetWindowDrawList();
        const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        header->AddText(ImVec2(x0 + cellSize + 8.0f, y), dim, "名前");
        header->AddText(ImVec2(right - listTimeWidth - listSizeWidth - listTypeWidth, y), dim, "種類");
        header->AddText(ImVec2(right - listTimeWidth - listSizeWidth, y), dim, "サイズ");
        header->AddText(ImVec2(right - listTimeWidth, y), dim, "更新日");
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
        ImGui::Separator();
    }
    struct CachedListMetadata
    {
        bool HasSize = false;
        string SizeText;
        filesystem::file_time_type MetadataTime{};
        string TimeText;
    };
    static unordered_map<string, CachedListMetadata> listMetadata; // 一覧表示のサイズ・更新日テキストをキャッシュ
    if (directoryChanged || forceScan || listingChanged)
    {
        listMetadata.clear();
    }
    const float rowStride = rowHeight + ImGui::GetStyle().CellPadding.y * 2.0f;

    // 表示順のインデックス（Shift 範囲選択・矢印キー用）
    auto indexOf = [&](const filesystem::path& target) -> int {
        if (target.empty())
        {
            return -1;
        }
        const wstring key = AssetSelectionKey(target);
        for (size_t index = 0; index < entries.size(); ++index)
        {
            if (AssetSelectionKey(entries[index].path()) == key)
            {
                return static_cast<int>(index);
            }
        }
        return -1;
    };
    // anchor〜target を選択（additive=true なら既存選択に追加）
    auto selectRange = [&](int anchorIndex, int targetIndex, bool additive) {
        if (!additive)
        {
            ClearAssetSelection();
        }
        if (anchorIndex < 0)
        {
            anchorIndex = targetIndex;
        }
        const int first = (min)(anchorIndex, targetIndex);
        const int last = (max)(anchorIndex, targetIndex);
        for (int index = first; index <= last; ++index)
        {
            AddAssetToSelection(entries[index].path());
        }
        m_SelectedAssetPath = entries[targetIndex].path(); // フォーカス項目（最後に追加）
        AddAssetToSelection(m_SelectedAssetPath);
    };

    // ---- キーボード（Windows エクスプローラーと同じ割り当て）
    const ImGuiIO& io = ImGui::GetIO();
    int keyboardFocusIndex = -1;
    if (scrollToPrefab)
    {
        keyboardFocusIndex = indexOf(revealedPrefab);
        scrollToPrefab = keyboardFocusIndex < 0;
    }
    if (listFocused && !io.WantTextInput && !ImGui::IsAnyItemActive() && m_RenamingAssetPath.empty())
    {
        const bool ctrl = io.KeyCtrl, shift = io.KeyShift, alt = io.KeyAlt;
        if (ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_A, false))
        {
            ClearAssetSelection();
            for (const auto& entry : entries)
            {
                AddAssetToSelection(entry.path());
            }
            if (!entries.empty())
            {
                m_SelectedAssetPath = entries.front().path();
                m_AssetSelectionAnchor = m_SelectedAssetPath;
            }
        }
        else if (!ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ClearAssetSelection();
        }
        else if (!alt && ImGui::IsKeyPressed(ImGuiKey_Delete, false) && !m_SelectedAssetPath.empty())
        {
            pendingDeletePaths = GetSelectedAssetPaths();
            deleteRequested = !pendingDeletePaths.empty();
        }
        else if (!ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_F2, false) && !m_SelectedAssetPath.empty())
        {
            BeginAssetRename(m_SelectedAssetPath);
        }
        else if (ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_C, false))
        {
            CopyAssetsToClipboard(false);
        }
        else if (ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_X, false))
        {
            CopyAssetsToClipboard(true);
        }
        else if (ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_V, false))
        {
            PasteAssetClipboard(m_CurrentAssetDirectory);
        }
        else if (ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_D, false))
        {
            DuplicateSelectedAssets();
        }
        else if (!ctrl && !alt &&
                 (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) &&
                 !m_SelectedAssetPath.empty())
        {
            OpenAssetItem(m_SelectedAssetPath);
        }
        else if ((ImGui::IsKeyPressed(ImGuiKey_Backspace, true) && !ctrl && !alt) ||
                 (alt && ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)))
        {
            if (m_CurrentAssetDirectory != m_AssetRoot)
            {
                const filesystem::path previous = m_CurrentAssetDirectory;
                m_CurrentAssetDirectory = m_CurrentAssetDirectory.parent_path();
                SelectAssetOnly(previous); // 戻った先で元のフォルダを選択（エクスプローラーと同じ）
            }
        }
        else if (!alt && !entries.empty())
        {
            // 矢印 / Home / End：フォーカス移動。Shift で範囲拡張、Ctrl はフォーカスだけ動かす（Ctrl+Space で切り替え）
            const int count = static_cast<int>(entries.size());
            // 選択位置の検索は一覧を走査するので、相対移動と Ctrl+Space の入力時だけ行う。
            const auto stepFromFocus = [&](int delta) {
                const int current = indexOf(m_SelectedAssetPath);
                return current < 0 ? 0 : std::clamp(current + delta, 0, count - 1);
            };
            int target = -1;
            int toggleIndex = -1;
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow))
            {
                target = stepFromFocus(1);
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
            {
                target = stepFromFocus(-1);
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
            {
                target = stepFromFocus(columnCount);
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            {
                target = stepFromFocus(-columnCount);
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_Home, false))
            {
                target = 0;
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_End, false))
            {
                target = count - 1;
            }
            else if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Space, false))
            {
                toggleIndex = indexOf(m_SelectedAssetPath);
            }
            if (target >= 0)
            {
                if (shift)
                {
                    selectRange(indexOf(m_AssetSelectionAnchor), target, ctrl);
                }
                else if (ctrl)
                {
                    // Ctrl+矢印：選択は変えずにフォーカスだけ移動（フォーカス項目は選択に含める）
                    m_SelectedAssetPath = entries[target].path();
                    AddAssetToSelection(m_SelectedAssetPath);
                    m_AssetSelectionAnchor = m_SelectedAssetPath;
                }
                else
                {
                    SelectAssetOnly(entries[target].path());
                }
                keyboardFocusIndex = target;
            }
            else if (toggleIndex >= 0)
            {
                // Ctrl+Space：フォーカス項目の選択を切り替え
                const filesystem::path focus = entries[toggleIndex].path();
                if (IsAssetSelected(focus))
                {
                    RemoveAssetFromSelection(focus);
                    m_SelectedAssetPath =
                        m_SelectedAssetPaths.empty() ? filesystem::path{} : m_SelectedAssetPaths.back();
                }
                else
                {
                    AddAssetToSelection(focus);
                    m_SelectedAssetPath = focus;
                }
            }
        }
    }
    // キーボードで動かした項目が見えるようにスクロール（クリッパーで描画されない行もあるので位置を計算する）
    if (keyboardFocusIndex >= 0)
    {
        const float top = ImGui::GetCursorPosY() + static_cast<float>(keyboardFocusIndex / columnCount) * rowStride;
        const float viewHeight = ImGui::GetWindowHeight();
        if (top < ImGui::GetScrollY())
        {
            ImGui::SetScrollY(top);
        }
        else if (top + rowStride > ImGui::GetScrollY() + viewHeight)
        {
            ImGui::SetScrollY(top + rowStride - viewHeight);
        }
    }

    // 矩形（ラバーバンド）選択
    static bool boxPending = false, boxActive = false;
    static ImVec2 boxStart{};
    static vector<filesystem::path> boxBaseSelection;

    struct VisibleCell
    {
        int Index;
        ImVec2 Min, Max;
    };

    static vector<VisibleCell> visibleCells;
    visibleCells.clear();
    if (ImGui::BeginTable("AssetGrid", columnCount,
                          listView ? ImGuiTableFlags_SizingStretchSame : ImGuiTableFlags_SizingFixedSame))
    {
        for (int column = 0; column < columnCount; ++column)
        {
            if (listView)
            {
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
            }
            else
            {
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, cellSize + 8.0f);
            }
        }
        ImGuiListClipper clipper;
        clipper.Begin((static_cast<int>(entries.size()) + columnCount - 1) / columnCount,
                      rowHeight + ImGui::GetStyle().CellPadding.y * 2.0f);
        while (clipper.Step())
        {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
            {
                ImGui::TableNextRow(0, rowHeight);
                for (int column = 0; column < columnCount; ++column)
                {
                    const int i = row * columnCount + column;
                    if (i >= static_cast<int>(entries.size()))
                    {
                        break;
                    }
                    ImGui::TableSetColumnIndex(column);
                    const filesystem::path& path = entries[i].path();
                    const bool isDir = entries[i].IsDirectory;
                    const string& fileName = entries[i].Name;
                    const string& itemId = entries[i].Key;
                    const string& displayName = fileName.empty() ? itemId : fileName;

                    const bool selected = IsAssetSelected(path);

                    ImGui::PushID(itemId.c_str());

                    const ImVec2 cellPosition = ImGui::GetCursorScreenPos();
                    const VectorIcons::AssetVisual visual =
                        VectorIcons::ForExtension(path.extension().generic_string(), isDir);
                    if (!listView && !isDir)
                    {
                        // UE のタイル：少し明るいカードの上にサムネイルと名前を載せる
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            cellPosition, ImVec2(cellPosition.x + cellSize, cellPosition.y + rowHeight),
                            ImGui::GetColorU32(ImGuiCol_FrameBg), 4.0f);
                    }
                    const bool clicked = ImGui::Selectable(
                        "##AssetCell", selected, ImGuiSelectableFlags_AllowDoubleClick,
                        ImVec2(listView ? 0.0f : cellSize, rowHeight));
                    const float rowRight = ImGui::GetItemRectMax().x;
                    visibleCells.push_back({i, ImGui::GetItemRectMin(), ImGui::GetItemRectMax()});
                    // 右クリックした項目が選択外なら、その項目だけを選択（エクスプローラーと同じ）
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !selected)
                    {
                        SelectAssetOnly(path);
                    }
                    // フォルダはドロップ先：ファイル / フォルダをこの中へ移動
                    if (isDir && ImGui::BeginDragDropTarget())
                    {
                        acceptFolderDrop(path);
                        ImGui::EndDragDropTarget();
                    }
                    ThumbnailValidation::CaptureAssetCell(fileName.c_str(), cellPosition.x, cellPosition.y, selected);

                    ThumbnailHandle thumbnail;
                    if (!isDir)
                    {
                        const auto type = AssetRegistry::Classify(path);
                        if (type != AssetType::Unknown)
                        {
                            const auto handle = browserHandle(path, type, &itemId);
                            thumbnail = AssetThumbnailManager::Request(handle, selected ? ThumbnailPriority::Selected
                                                                                        : ThumbnailPriority::Visible);
                        }
                    }
                    if (thumbnail.State == ThumbnailState::Ready && thumbnail.Image)
                    {
                        const auto size = FitThumbnail(thumbnail.Image->Width, thumbnail.Image->Height, cellSize);
                        const ImVec2 top(cellPosition.x + (cellSize - size.Width) * 0.5f,
                                         cellPosition.y + (cellSize - size.Height) * 0.5f);
                        // Selectable の操作対象を置き換えず、セル上に描画する。
                        ImGui::GetWindowDrawList()->AddImage(
                            static_cast<ImTextureID>(thumbnail.GetImGuiTextureID().ptr), top,
                            ImVec2(top.x + size.Width, top.y + size.Height));
                    }
                    else
                    {
                        // サムネイルが無い（フォルダ / 未対応ファイル / 生成待ち / 失敗）ときは、
                        // モデル・マテリアルのサムネイルと同じ cellSize 四方のアイコンを描く
                        DrawAssetIcon(ImGui::GetWindowDrawList(), cellPosition, cellSize, visual, isDir);
                    }
                    if (thumbnail.State == ThumbnailState::Failed)
                    {
                        ImGui::GetWindowDrawList()->AddText(ImVec2(cellPosition.x + cellSize - 12, cellPosition.y),
                                                            IM_COL32(255, 110, 90, 255), "!");
                    }
                    // #9 一覧表示：アイコンの右に名前、右側に 種類 / サイズ / 更新日
                    const ImVec2 labelPosition =
                        listView ? ImVec2(cellPosition.x + cellSize + 8.0f,
                                          cellPosition.y + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f)
                                 : ImVec2(cellPosition.x + 5.0f, cellPosition.y + cellSize + kTypeStripHeight + 4.0f);
                    const float nameRight =
                        listView ? rowRight - listTimeWidth - listSizeWidth - listTypeWidth - 8.0f
                                 : cellPosition.x + cellSize - 4.0f;
                    if (!listView && !isDir)
                    {
                        // サムネイルの下に種類の色の帯（UE と同じ）、名前の下に種類名
                        ImDrawList* tileDraw = ImGui::GetWindowDrawList();
                        tileDraw->AddRectFilled(ImVec2(cellPosition.x, cellPosition.y + cellSize),
                                                ImVec2(cellPosition.x + cellSize, cellPosition.y + cellSize + kTypeStripHeight),
                                                visual.Color);
                        const char* typeName = AssetTypeLabel(entries[i], visual);
                        tileDraw->PushClipRect(ImVec2(labelPosition.x, labelPosition.y),
                                               ImVec2(nameRight, cellPosition.y + rowHeight), true);
                        tileDraw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.85f,
                                          ImVec2(labelPosition.x, labelPosition.y + ImGui::GetTextLineHeight() + 2.0f),
                                          ImGui::GetColorU32(ImGuiCol_TextDisabled), typeName);
                        tileDraw->PopClipRect();
                    }
                    else if (listView && !isDir)
                    {
                        // 一覧表示：アイコンの左端に種類の色の細い帯
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(cellPosition.x, cellPosition.y + 2.0f),
                            ImVec2(cellPosition.x + 2.0f, cellPosition.y + cellSize - 2.0f), visual.Color);
                    }
                    if (listView)
                    {
                        ImDrawList* rowDraw = ImGui::GetWindowDrawList();
                        const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
                        rowDraw->AddText(ImVec2(rowRight - listTimeWidth - listSizeWidth - listTypeWidth, labelPosition.y),
                                         dim, AssetTypeLabel(entries[i], visual));
                        auto [metaIter, inserted] = listMetadata.try_emplace(itemId);
                        CachedListMetadata& meta = metaIter->second;
                        if (!isDir)
                        {
                            if (!meta.HasSize)
                            {
                                error_code sizeError;
                                const auto bytes = filesystem::file_size(path, sizeError);
                                uintmax_t resolvedBytes = 0;
                                if (!sizeError)
                                {
                                    resolvedBytes = bytes;
                                }
                                meta.SizeText = FormatFileSize(resolvedBytes);
                                meta.HasSize = true;
                            }
                            rowDraw->AddText(ImVec2(rowRight - listTimeWidth - listSizeWidth, labelPosition.y), dim,
                                             meta.SizeText.c_str());
                        }
                        if (inserted || meta.MetadataTime != entries[i].MetadataTime)
                        {
                            meta.MetadataTime = entries[i].MetadataTime;
                            meta.TimeText = FormatFileTime(entries[i].MetadataTime);
                        }
                        rowDraw->AddText(ImVec2(rowRight - listTimeWidth, labelPosition.y), dim,
                                         meta.TimeText.c_str());
                    }
                    // #9 お気に入りの印
                    if (!CachedFavoriteAssetKeys().empty() && IsFavoriteAsset(path))
                    {
                        const ImVec2 starPosition = listView ? ImVec2(nameRight - ImGui::GetTextLineHeight(), labelPosition.y)
                                                             : ImVec2(cellPosition.x + 2.0f, cellPosition.y + 2.0f);
                        ImGui::GetWindowDrawList()->AddText(starPosition,
                                                            ImGui::GetColorU32(EditorPreferences::Favorite()),
                                                            EditorIcons::StarFill());
                    }
                    if (!listView && selected)
                    {
                        ImGui::GetWindowDrawList()->AddRect(
                            cellPosition, ImVec2(cellPosition.x + cellSize, cellPosition.y + rowHeight),
                            ImGui::GetColorU32(ImGuiCol_NavCursor), 4.0f, 0, 2.0f);
                    }
                    ImGui::GetWindowDrawList()->PushClipRect(
                        labelPosition, ImVec2(nameRight, labelPosition.y + ImGui::GetTextLineHeight()), true);
                    const bool renamingThis = !m_RenamingAssetPath.empty() && path == m_RenamingAssetPath;
                    if (!renamingThis)
                    {
                        ImU32 labelColor = ImGui::GetColorU32(ImGuiCol_Text);
                        if (IsPrefabFile(path))
                        {
                            labelColor = ImGui::GetColorU32(EditorPreferences::PrefabColor());
                        }
                        ImGui::GetWindowDrawList()->AddText(labelPosition, labelColor, displayName.c_str());
                    }
                    ImGui::GetWindowDrawList()->PopClipRect();
                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", displayName.c_str());
                    }
                    // 選択はクリックを離したときに確定する（AllowDoubleClick の Selectable は離した時に clicked）。
                    // そのため、選択済みの複数項目を掴んでドラッグしても選択は崩れない。
                    if (clicked)
                    {
                        const bool ctrl = ImGui::GetIO().KeyCtrl, shift = ImGui::GetIO().KeyShift;
                        const bool doubleClicked = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                        if (shift)
                        {
                            // Shift：起点〜クリック項目を範囲選択。Ctrl+Shift：既存選択に範囲を追加
                            selectRange(indexOf(m_AssetSelectionAnchor), i, ctrl);
                        }
                        else if (ctrl)
                        {
                            // Ctrl：1件ずつ追加 / 解除。起点もこの項目にする
                            if (IsAssetSelected(path))
                            {
                                RemoveAssetFromSelection(path);
                            }
                            else
                            {
                                AddAssetToSelection(path);
                                m_SelectedAssetPath = path;
                            }
                            m_AssetSelectionAnchor = path;
                        }
                        else
                        {
                            SelectAssetOnly(path);
                            if (doubleClicked)
                            {
                                OpenAssetItem(path);
                            }
                        }
                    }

                    if (EditorMenus::BeginLargePopupContextItem("AssetItemContext", kAssetMenuScale))
                    {
                        const size_t selectionCount = m_SelectedAssetKeys.size();
                        if (selectionCount > 1)
                        {
                            // 複数選択時のメニュー
                            ImGui::Text("%d 個の項目を選択中", static_cast<int>(selectionCount));
                            ImGui::Separator();
                            if (EditorMenus::Item(VectorIcons::Icon::Cut, "切り取り", "Ctrl+X"))
                            {
                                CopyAssetsToClipboard(true);
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Copy, "コピー", "Ctrl+C"))
                            {
                                CopyAssetsToClipboard(false);
                            }
                            if (isDir &&
                                EditorMenus::Item(VectorIcons::Icon::Paste, "このフォルダに貼り付け", "Ctrl+V", !m_AssetClipboard.empty()))
                            {
                                PasteAssetClipboard(path);
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D"))
                            {
                                DuplicateSelectedAssets();
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Star, "お気に入りに追加", nullptr, true, IM_COL32(240, 200, 60, 255)))
                            {
                                for (const auto& selectedPath : GetSelectedAssetPaths())
                                {
                                    if (!IsFavoriteAsset(selectedPath))
                                    {
                                        ToggleFavoriteAsset(selectedPath);
                                    }
                                }
                            }
                            ImGui::Separator();
                            if (EditorMenus::Item(VectorIcons::Icon::Delete, "削除", "Delete"))
                            {
                                pendingDeletePaths = GetSelectedAssetPaths();
                                deleteRequested = !pendingDeletePaths.empty();
                            }
                            EditorMenus::EndLargePopup();
                        }
                        else
                        {
                            ImGui::TextUnformatted(PathToUtf8(path.filename()).c_str());
                            ImGui::Separator();
                            if (EditorMenus::Item(VectorIcons::Icon::Cut, "切り取り", "Ctrl+X"))
                            {
                                CopyAssetsToClipboard(true);
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Copy, "コピー", "Ctrl+C"))
                            {
                                CopyAssetsToClipboard(false);
                            }
                            if (isDir &&
                                EditorMenus::Item(VectorIcons::Icon::Paste, "このフォルダに貼り付け", "Ctrl+V", !m_AssetClipboard.empty()))
                            {
                                PasteAssetClipboard(path);
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D"))
                            {
                                DuplicateSelectedAssets();
                            }
                            ImGui::Separator();
                            if (EditorMenus::Item(VectorIcons::Icon::Rename, "名前を変更", "F2"))
                            {
                                BeginAssetRename(path);
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Star, IsFavoriteAsset(path) ? "お気に入りから外す" : "お気に入りに追加", nullptr, true,
                                                  IM_COL32(240, 200, 60, 255)))
                            {
                                ToggleFavoriteAsset(path);
                            }
                            if (isDir && EditorMenus::Item(VectorIcons::Icon::Open, "開く"))
                            {
                                m_CurrentAssetDirectory = path;
                                m_SelectedAssetPath.clear();
                            }
                            if (isDir && EditorMenus::Menu(VectorIcons::Icon::Add, "このフォルダに作成"))
                            {
                                DrawAssetCreateMenuItems(path);
                                ImGui::EndMenu();
                            }
                            if (!isDir && IsSceneFile(path) && EditorMenus::Item(VectorIcons::Icon::Scene, "シーンを開く"))
                            {
                                RequestOpenScene(path);
                            }
                            if (!isDir && IsTextureFile(path) &&
                                EditorMenus::Item(VectorIcons::Icon::Texture, "選択中にテクスチャ適用"))
                            {
                                const string relative = MakeRelativeAssetPath(path);
                                if (m_SelectedEntity != g_kINVALID_ENTITY && Registry::IsAlive(m_SelectedEntity))
                                {
                                    MaterialSystem::SetTexture(m_SelectedEntity, relative.c_str());
                                    AddLog("テクスチャ適用: %s", relative.c_str());
                                }
                            }
                            if (!isDir && AssetRegistry::Classify(path) == AssetType::Material)
                            {
                                string error;
                                const auto handle =
                                    MaterialManager::Registry().Register(path, AssetType::Material, error);
                                if (EditorMenus::Item(VectorIcons::Icon::Material, "マテリアルを編集"))
                                {
                                    OpenMaterialAsset(handle);
                                }
                                if (EditorMenus::Item(VectorIcons::Icon::Duplicate, "マテリアルを複製"))
                                {
                                    auto copyPath = path.parent_path() / (path.stem().string() + "_Copy.material");
                                    unsigned int suffix = 1;
                                    while (filesystem::exists(copyPath))
                                    {
                                        copyPath = path.parent_path() /
                                                   (path.stem().string() + "_Copy" + to_string(suffix++) + ".material");
                                    }
                                    if (!MaterialManager::Registry().Duplicate(handle, copyPath, error))
                                    {
                                        AddLog("Duplicate failed: %s", error.c_str());
                                    }
                                }
                                if (EditorMenus::Item(VectorIcons::Icon::Rename, "名前変更 / 移動"))
                                {
                                    moveHandle = handle;
                                    strncpy_s(movePath, path.generic_string().c_str(), _TRUNCATE);
                                    moveRequested = true;
                                }
                            }
                            if (!isDir && AssetRegistry::Classify(path) != AssetType::Unknown &&
                                AssetRegistry::Classify(path) != AssetType::Material &&
                                EditorMenus::Item(VectorIcons::Icon::Rename, "名前変更 / 移動"))
                            {
                                string error;
                                moveHandle =
                                    MaterialManager::Registry().Register(path, AssetRegistry::Classify(path), error);
                                strncpy_s(movePath, path.generic_string().c_str(), _TRUNCATE);
                                moveRequested = moveHandle != 0;
                            }
                            if (EditorMenus::Item(VectorIcons::Icon::Delete, "削除", "Delete"))
                            {
                                pendingDeletePaths = {path};
                                deleteRequested = true;
                            }
                            EditorMenus::EndLargePopup();
                        }
                    }

                    BeginAssetDragSource(path, isDir);

                    // リネーム入力欄はセルの最後に描く（右クリック / ドラッグの対象を Selectable のままにするため）
                    if (renamingThis)
                    {
                        DrawAssetRenameField(path, isDir, labelPosition, (std::max)(cellSize, nameRight - labelPosition.x));
                    }

                    ImGui::PopID();
                }
            }
        }
        ImGui::EndTable();
    }

    // ---- 背景クリック：選択解除 / 矩形選択の開始（Ctrl を押していれば既存選択に追加）
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        m_RenamingAssetPath.empty())
    {
        boxPending = true;
        boxActive = false;
        boxStart = ImGui::GetMousePos();
        boxBaseSelection = ImGui::GetIO().KeyCtrl ? GetSelectedAssetPaths() : vector<filesystem::path>{};
        if (!ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift)
        {
            ClearAssetSelection();
        }
    }
    if (boxPending)
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            boxPending = boxActive = false;
        }
        else
        {
            const ImVec2 mouse = ImGui::GetMousePos();
            if (!boxActive && (fabsf(mouse.x - boxStart.x) > 4.0f || fabsf(mouse.y - boxStart.y) > 4.0f))
            {
                boxActive = true;
            }
            if (boxActive)
            {
                const ImVec2 boxMin((min)(boxStart.x, mouse.x), (min)(boxStart.y, mouse.y));
                const ImVec2 boxMax((max)(boxStart.x, mouse.x), (max)(boxStart.y, mouse.y));
                ClearAssetSelection();
                for (const auto& base : boxBaseSelection)
                {
                    AddAssetToSelection(base);
                }
                int lastHit = -1;
                for (const auto& cell : visibleCells)
                {
                    if (cell.Max.x >= boxMin.x && cell.Min.x <= boxMax.x && cell.Max.y >= boxMin.y &&
                        cell.Min.y <= boxMax.y)
                    {
                        AddAssetToSelection(entries[cell.Index].path());
                        lastHit = cell.Index;
                    }
                }
                if (lastHit >= 0)
                {
                    m_SelectedAssetPath = entries[lastHit].path();
                    m_AssetSelectionAnchor = m_SelectedAssetPath;
                }
                else if (!boxBaseSelection.empty())
                {
                    m_SelectedAssetPath = boxBaseSelection.back();
                }
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                drawList->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(ImGuiCol_Header, 0.35f));
                drawList->AddRect(boxMin, boxMax, ImGui::GetColorU32(ImGuiCol_HeaderActive));
                // 端に寄せたら自動スクロール
                const ImVec2 windowMin = ImGui::GetWindowPos();
                const float windowBottom = windowMin.y + ImGui::GetWindowHeight();
                if (mouse.y < windowMin.y + 8.0f)
                {
                    ImGui::SetScrollY(ImGui::GetScrollY() - rowStride * 0.25f);
                }
                else if (mouse.y > windowBottom - 8.0f)
                {
                    ImGui::SetScrollY(ImGui::GetScrollY() + rowStride * 0.25f);
                }
            }
        }
    }

    // 背景の右クリック（アイテム上では開かない）。アイテムの後に呼ぶことで、ホバー判定がこのフレームの結果になる
    if (EditorMenus::BeginLargePopupContextWindow("AssetBackgroundContext",
                                                  ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems,
                                                  kAssetMenuScale))
    {
        if (EditorMenus::Item(VectorIcons::Icon::Paste, "貼り付け", "Ctrl+V", !m_AssetClipboard.empty()))
        {
            PasteAssetClipboard(m_CurrentAssetDirectory);
        }
        if (EditorMenus::Item(VectorIcons::Icon::SelectAll, "すべて選択", "Ctrl+A"))
        {
            ClearAssetSelection();
            for (const auto& entry : entries)
            {
                AddAssetToSelection(entry.path());
            }
            if (!entries.empty())
            {
                m_SelectedAssetPath = entries.front().path();
                m_AssetSelectionAnchor = m_SelectedAssetPath;
            }
        }
        ImGui::Separator();
        DrawAssetCreateMenuItems(m_CurrentAssetDirectory);
        EditorMenus::EndLargePopup();
    }
    // 背景へのドロップ：表示中のフォルダへ移動（フォルダセルの上はセル側が優先）
    if (ImGuiWindow* listWindow = ImGui::GetCurrentWindow())
    {
        if (ImGui::BeginDragDropTargetCustom(listWindow->InnerRect, ImGui::GetID("AssetListBackgroundDrop")))
        {
            acceptFolderDrop(m_CurrentAssetDirectory);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();
    if (moveRequested)
    {
        ImGui::OpenPopup("Rename / Move Asset");
    }
    if (ImGui::BeginPopupModal("Rename / Move Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::InputText("Destination", movePath, sizeof(movePath));
        if (ImGui::Button("Move"))
        {
            string error;
            if (MaterialManager::Registry().Move(moveHandle, movePath, error))
            {
                MaterialManager::Refresh();
                ImGui::CloseCurrentPopup();
            }
            else
            {
                AddLog("Move failed: %s", error.c_str());
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel"))
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (deleteRequested)
    {
        ImGui::OpenPopup("アセットを削除");
    }
    if (ImGui::BeginPopupModal("アセットを削除", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        if (pendingDeletePaths.size() > 1)
        {
            ImGui::Text("%d 個の項目を削除します", static_cast<int>(pendingDeletePaths.size()));
        }
        for (size_t index = 0; index < pendingDeletePaths.size() && index < 10; ++index)
        {
            ImGui::BulletText("%s", PathToUtf8(pendingDeletePaths[index]).c_str());
        }
        if (pendingDeletePaths.size() > 10)
        {
            ImGui::TextDisabled("…ほか %d 件", static_cast<int>(pendingDeletePaths.size() - 10));
        }
        ImGui::TextUnformatted("フォルダ内のファイルも削除されます。この操作は元に戻せません。");
        ImGui::Separator();
        if (ImGui::Button("削除する") || ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        {
            for (const auto& target : pendingDeletePaths)
            {
                DeleteAssetPath(target);
            }
            MaterialManager::Refresh();
            pendingDeletePaths.clear();
            m_AssetBrowserRescan = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("キャンセル") || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            pendingDeletePaths.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    // 件数と操作ヒントはツールバーの行に出す（次のフレームで表示。一覧を最下部まで使う）
    if (!createdPrefab.empty())
    {
        m_CurrentAssetDirectory = createdPrefab.parent_path();
        SelectAssetOnly(createdPrefab);
        revealedPrefab = std::move(createdPrefab);
        scrollToPrefab = true;
        m_AssetBrowserRescan = true;
    }
    g_AssetBrowserItemCount = static_cast<int>(entries.size());
    ImGui::End();
}

void ImGuiManager::ProcessDroppedFiles()
{
    if (m_DroppedFiles.empty())
    {
        return;
    }

    vector<DroppedFile> dropped;
    dropped.swap(m_DroppedFiles);
    for (const DroppedFile& file : dropped)
    {
        if (AcceptTimelineAnimationFileDrop(file) || AcceptLiveMonitorFileDrop(file))
        {
            continue;
        }
        // プロシージャルスタジオの画像ドロップ領域に落とされた画像は、アセットへ取り込まずにそちらで使う。
        if (m_ShowProceduralStudioWindow && file.HasPoint &&
            ProceduralStudioWindow::AcceptDroppedFile(file.Path.c_str(), file.Point.x, file.Point.y))
        {
            continue;
        }
        ImportAssetFile(file.Path);
    }
}

void ImGuiManager::ImportAssetFile(const filesystem::path& sourcePath, const filesystem::path& destinationDirectory)
{
    error_code ec;
    if (!filesystem::exists(sourcePath, ec))
    {
        return;
    }

    const filesystem::path& targetDirectory =
        destinationDirectory.empty() ? m_CurrentAssetDirectory : destinationDirectory;
    filesystem::path destination = targetDirectory / sourcePath.filename();
    if (filesystem::equivalent(sourcePath, destination, ec))
    {
        return;
    }

    if (filesystem::is_directory(sourcePath, ec))
    {
        filesystem::copy(sourcePath, destination,
                         filesystem::copy_options::recursive | filesystem::copy_options::overwrite_existing, ec);
        if (!ec)
        {
            AddLog("アセット取り込み: %s", destination.generic_string().c_str());
        }
        return;
    }

    filesystem::copy_file(sourcePath, destination, filesystem::copy_options::overwrite_existing, ec);
    if (!ec && IsTextureFile(destination))
    {
        const string relative = MakeRelativeAssetPath(destination);
        TextureManager::LoadTexture(relative.c_str());
        AddLog("テクスチャ取り込み: %s", relative.c_str());
    }
    else if (!ec)
    {
        AddLog("アセット取り込み: %s", destination.generic_string().c_str());
    }
}

void ImGuiManager::CreateAssetFile(const filesystem::path& path)
{
    error_code ec;
    if (filesystem::exists(path, ec))
    {
        AddLog("作成スキップ（既に存在）: %s", path.generic_string().c_str());
        return;
    }

    if (ScriptSystem::IsUnaBlueprintPath(path))
    {
        string error;
        if (UnaBlueprintWindow::CreateAsset(path, error))
        {
            UnaBlueprintWindow::OpenFile(path);
        }
        else
        {
            AddLog("UNAブループリント作成失敗: %s", error.c_str());
        }
        return;
    }

    if (ScriptSystem::IsUnaScriptPath(path))
    {
        string error;
        if (ScriptSystem::SaveSourceToFile(path, Una::ApiCatalog::MakeDefaultScriptCode(), error))
        {
            ShowUnaScriptAsset(path);
        }
        else
        {
            AddLog("UNAスクリプト作成失敗: %s", error.c_str());
        }
        return;
    }

    if (AssetRegistry::Classify(path) == AssetType::Niagara)
    {
        string error;
        if (Niagara::Save(path, Niagara::MakeDefaultSystem(), error))
        {
            MaterialManager::Registry().Register(path, AssetType::Niagara, error);
            ShowNiagaraAsset(path);
        }
        if (!error.empty())
        {
            AddLog("Niagara作成失敗: %s", error.c_str());
        }
        return;
    }
    if (AssetRegistry::Classify(path) == AssetType::Material)
    {
        // 新規マテリアルは常に白のプレーン（既定の MaterialAssetData + 既定グラフ）から始める。
        // 以前は、削除したマテリアルと同じ名前で作ると残っていた付属ファイルを拾っていた：
        //  ・.meta（GUID）→ 同じハンドル → 前のグラフの復元データ / 編集中グラフ / ランタイムが復活
        //  ・.graph.json / _GraphBake → 前のノード配置やベイク画像がそのまま読み込まれる
        // .material が存在しない時点の付属ファイルは孤立しているので、作成前に消して新しい GUID を振る。
        {
            error_code companionError;
            for (const wchar_t* suffix : {L".meta", L".graph.json", L".graph.json.meta", L".graph.recovery.json"})
            {
                filesystem::remove(filesystem::path(path.wstring() + suffix), companionError);
            }
            const filesystem::path bakeDirectory =
                path.parent_path() / filesystem::path(path.stem().wstring() + L"_GraphBake");
            filesystem::remove_all(bakeDirectory, companionError);
        }
        string error;
        if (MaterialSerializer::Save(path, MaterialAssetData{}, error))
        {
            const auto handle = MaterialManager::Registry().Register(path, AssetType::Material, error);
            if (handle != 0)
            {
                // 念のため、同じハンドルに残っているキャッシュも初期状態にする
                MaterialGraphEditor::ForgetMaterial(handle);
                MaterialManager::Revert(handle); // ディスク上の既定値（白）を読み直す
                MaterialManager::Discard(handle);
                AddLog("Material created: %s", path.generic_string().c_str());
                OpenMaterialAsset(handle);
            }
        }
        if (!error.empty())
        {
            AddLog("Material creation failed: %s", error.c_str());
        }
        return;
    }
    ofstream file(path);
    if (!file)
    {
        AddLog("作成失敗: %s", path.generic_string().c_str());
        return;
    }

    file << "# 新規アセット\n";

    AddLog("ファイル作成: %s", path.generic_string().c_str());
}

void ImGuiManager::DeleteAssetPath(const filesystem::path& path)
{
    if (path.empty())
    {
        return;
    }

    error_code ec;
    const auto relative = filesystem::relative(path, m_AssetRoot, ec);
    const auto label = PathToUtf8(path);
    if (ec || relative.empty() || relative == "." || *relative.begin() == "..")
    {
        AddLog("削除中止（asset外）: %s", label.c_str());
        return;
    }

    const auto status = filesystem::symlink_status(path, ec);
    if (ec || !filesystem::exists(status))
    {
        AddLog("削除失敗: %s（対象を確認できません）", label.c_str());
        return;
    }

    const bool isDirectory = filesystem::is_directory(status);
    const bool removed = isDirectory ? filesystem::remove_all(path, ec) != 0 : filesystem::remove(path, ec);
    if (ec || !removed)
    {
        // A failed delete must not replace the surviving asset's GUID on the next registry refresh.
        if (ec)
        {
            AddLog("削除失敗: %s（エラー %d）", label.c_str(), ec.value());
        }
        else
        {
            AddLog("削除中止: %s（対象は削除されませんでした）", label.c_str());
        }
        return;
    }

    const auto removeCompanion = [&](const wchar_t* suffix) {
        auto companion = path;
        companion += suffix;
        filesystem::remove(companion, ec);
        if (ec)
        {
            AddLog("付属ファイルの削除失敗: %s（エラー %d）", PathToUtf8(companion).c_str(), ec.value());
        }
    };
    removeCompanion(L".meta");
    if (!isDirectory)
    {
        removeCompanion(L".graph.json");
        removeCompanion(L".graph.recovery.json");
    }

    const auto key = AssetSelectionKey(path);
    std::erase_if(m_AssetClipboard, [&](const filesystem::path& item) {
        return AssetSelectionKey(item) == key;
    });
    if (m_AssetClipboard.empty())
    {
        m_AssetClipboardCut = false;
    }
    RemoveAssetFromSelection(path);
    if (AssetSelectionKey(m_AssetSelectionAnchor) == key)
    {
        m_AssetSelectionAnchor.clear();
    }
    AddLog("削除: %s", label.c_str());
}

namespace
{
    using PlacementTriangles = std::vector<AssetPlacementPreview::Triangle>;

    FieldGraphPlacement::Controller graphDrop;
    std::uint64_t graphDropDelivery = 0;

    FieldGraphPlacement::Context GraphDropContext(std::uint64_t sceneEpoch, bool editable)
    {
        // A single editor-owned project asset browser (not the transient ImGui drag ID).
        return {sceneEpoch,ProjectManager::GetPlaySession(),1,editable};
    }

    bool IsSceneFieldGraph(const filesystem::path& path)
    {
        const auto suffix = path.extension().wstring();
        return CompareStringOrdinal(suffix.c_str(), -1, L".fieldgraph", -1, TRUE) == CSTR_EQUAL;
    }

    const char* FieldGraphPlacementError(FieldGraphPlacement::Status status, const FieldGraphPlacement::Result& detail)
    {
        using S = FieldGraphPlacement::Status;
        switch (status)
        {
        case S::OutsideRoot:
        case S::Symlink: return "アセットフォルダ内のリンクではないファイルを指定してください。";
        case S::FileLimit: return "レシピが 16 KiB の上限を超えています。";
        case S::ReadFailed:
        case S::NotRegular: return "レシピを読み込めませんでした。";
        case S::ParseFailed: return "レシピの形式かバージョンに対応していません。";
        case S::CompileFailed: return "グラフに有効な出力がありません。Field Studioで接続を確認してください。";
        case S::BakeFailed:
            if (detail.bake == UnifiedField::FieldGraphAuthoring::BakeStatus::OpenBoundary)
                return "形状が生成範囲の端に触れています。Field Studioで範囲を広げてください。";
            if (detail.bake == UnifiedField::FieldGraphAuthoring::BakeStatus::Empty)
                return "生成範囲に表面がありません。";
            if (detail.bake == UnifiedField::FieldGraphAuthoring::BakeStatus::LimitExceeded)
                return "8 MiB のメッシュ予算を超えました。Field Studioで解像度を下げてください。";
            return "表面を生成できませんでした。";
        case S::PublishFailed: return "メッシュを配置できませんでした。";
        default: return "フィールドグラフを処理できませんでした。";
        }
    }

    struct SceneModelPreview
    {
        ImGuiID Source = 0;
        uint64_t Revision = 0, JobRevision = 0;
        std::string Payload, Relative;
        std::filesystem::path Path;
        TransformComponent Transform;
        bool Model = false, Convert = false, FileExists = false, Finished = false;
        bool Cancelled = false, Delivered = false;
        PlacementTriangles Triangles;
        std::future<PlacementTriangles> Job;

        void Reset(ImGuiID source = 0)
        {
            Source = source;
            ++Revision;
            Payload.clear();
            Relative.clear();
            Path.clear();
            Finished = Model = FileExists = Cancelled = Delivered = false;
            Triangles.clear();
            // Keep an in-flight CPU future until it is ready: destroying it here could block the editor.
        }

        void Poll()
        {
            if (!Job.valid() || Job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return;
            }
            auto loaded = Job.get();
            if (JobRevision == Revision && !Cancelled && !Delivered)
            {
                Triangles = std::move(loaded);
                Finished = true;
            }
        }
    } modelPreview;

    TransformComponent ModelDropTransform(const filesystem::path& path, const string& relative, bool& convert)
    {
        const bool procedural = ProcStudio::IsProceduralObj(path);
        const auto relativePath = filesystem::u8path(relative);
        convert = !procedural && ShouldConvertModelByPath(relativePath);
        TransformComponent result{};
        result.Scale = procedural ? XMFLOAT3{1, 1, 1} : XMFLOAT3{0.03f, 0.03f, 0.03f};
        result.Rotation = procedural ? XMFLOAT3{} : GetDefaultModelRotationByPath(relativePath, convert);
        result.IsDirty = true;
        return result;
    }

    PlacementTriangles LoadPlacementTriangles(const filesystem::path& path, const string& relative, bool convert)
    {
        try
        {
            auto ext = path.extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            StaticMeshBake::Model model;
            if (AssetPlacementPreview::IsVirtualGeometryExtension(ext))
            {
                VirtualGeometryPageCache::PageManifest manifest;
                std::string error;
                if (!VirtualGeometryPageCache::Open(path, manifest, error))
                {
                    return {};
                }
                auto& mesh = model.Meshes.emplace_back();
                std::vector<uint8_t> page(VirtualGeometryPages::PageBytes);
                uint32_t lastPage = UINT32_MAX;
                for (auto root : manifest.Metadata.Roots)
                {
                    const auto& cluster = manifest.Metadata.Clusters.at(root);
                    if (lastPage != cluster.PageIndex)
                    {
                        if (!VirtualGeometryPageCache::ReadPage(manifest, cluster.PageIndex, page, error))
                        {
                            return {};
                        }
                        lastPage = cluster.PageIndex;
                    }
                    if (!AppendVirtualGeometryCluster(cluster, page, mesh.Vertices, mesh.Indices))
                    {
                        return {};
                    }
                }
            }
            else if (!StaticModelResource::ImportPlacementMesh(relative.c_str(), ext != ".obj" && convert, model))
            {
                return {};
            }
            size_t total = 0;
            for (const auto& mesh : model.Meshes)
            {
                total += mesh.Indices.size() / 3;
            }
            PlacementTriangles triangles;
            triangles.reserve((std::min)(total, AssetPlacementPreview::TriangleBudget));
            const auto light = XMVector3Normalize(XMVectorSet(0.35f, 1.0f, -0.7f, 0.0f));
            for (const auto& mesh : model.Meshes)
            {
                if (mesh.Vertices.empty() || mesh.Indices.size() < 3 ||
                    triangles.size() == AssetPlacementPreview::TriangleBudget)
                {
                    continue;
                }
                const size_t faces = mesh.Indices.size() / 3;
                const size_t share = (std::max)(size_t(1), AssetPlacementPreview::TriangleBudget * faces / total);
                const size_t count = (std::min)({faces, share, AssetPlacementPreview::TriangleBudget - triangles.size()});
                std::vector<uint32_t> reduced;
                std::span<const uint32_t> indices(mesh.Indices);
                if (count < faces)
                {
                    reduced.resize(indices.size());
                    const size_t indexCount = meshopt_simplifySloppy(
                        reduced.data(), indices.data(), indices.size(), &mesh.Vertices.front().Position.x,
                        mesh.Vertices.size(), sizeof(StaticModelVertex), count * 3, 1.0f);
                    if (indexCount >= 3)
                    {
                        indices = std::span<const uint32_t>(reduced.data(), indexCount);
                    }
                }
                const size_t samples = (std::min)(count, indices.size() / 3);
                for (size_t i = 0; i < samples; ++i)
                {
                    const size_t base = i * (indices.size() / 3) / samples * 3;
                    const auto a = indices[base], b = indices[base + 1], c = indices[base + 2];
                    if ((std::max)({a, b, c}) >= mesh.Vertices.size())
                    {
                        continue;
                    }
                    const auto p0 = XMLoadFloat3(&mesh.Vertices[a].Position);
                    const auto p1 = XMLoadFloat3(&mesh.Vertices[b].Position);
                    const auto p2 = XMLoadFloat3(&mesh.Vertices[c].Position);
                    const auto normal = XMVector3Normalize(XMVector3Cross(XMVectorSubtract(p1, p0), XMVectorSubtract(p2, p0)));
                    const float shade = std::abs(XMVectorGetX(XMVector3Dot(normal, light)));
                    triangles.push_back({{mesh.Vertices[a].Position, mesh.Vertices[b].Position, mesh.Vertices[c].Position},
                                         std::isfinite(shade) ? shade : 0.0f});
                }
            }
            return triangles;
        }
        catch (const std::exception&)
        {
            return {};
        }
    }

    void DrawPlacementGhost(const PlacementTriangles& triangles, FXMMATRIX transform, const ImVec2& origin,
                            const ImVec2& size)
    {
        auto* draw = ImGui::GetWindowDrawList();
        static std::vector<AssetPlacementPreview::ScreenFace> faces;
        faces.clear();
        faces.reserve(triangles.size());
        for (const auto& triangle : triangles)
        {
            AssetPlacementPreview::ScreenFace face;
            if (AssetPlacementPreview::Project(triangle, transform, {origin.x, origin.y}, {size.x, size.y}, face))
            {
                faces.push_back(face);
            }
        }
        // Scene uses reversed Z, so smaller depth is farther away.
        std::sort(faces.begin(), faces.end(), [](const auto& a, const auto& b) {
            return a.Depth < b.Depth;
        });
        draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
        for (const auto& face : faces)
        {
            ImVec2 points[9];
            for (unsigned i = 0; i < face.Count; ++i)
            {
                points[i] = ImVec2(face.Points[i].x, face.Points[i].y);
            }
            const int shade = static_cast<int>(face.Shade * 58.0f);
            draw->AddConvexPolyFilled(points, static_cast<int>(face.Count), IM_COL32(45 + shade, 133 + shade, 205 + shade / 2, 124));
        }
        draw->PopClipRect();
    }
}

bool ImGuiManager::GetAssetPlacementPosition(const ImVec2& sceneMouse, XMFLOAT3& position)
{
    if (sceneMouse.x < 0 || sceneMouse.y < 0 || sceneMouse.x >= m_SceneViewSize.x ||
        sceneMouse.y >= m_SceneViewSize.y)
    {
        return false;
    }
    XMVECTOR origin, direction;
    return GetSceneViewRay(sceneMouse, origin, direction) && AssetPlacementPreview::WorldPosition(origin, direction, position);
}

void ImGuiManager::BeginSceneAssetDragFrame()
{
    const auto* payload = ImGui::GetDragDropPayload();
    const bool pathDrag = payload && payload->IsDataType("ASSET_PATH");
    const ImGuiID source = pathDrag ? payload->SourceId : 0;
    if (modelPreview.Source != source)
    {
        modelPreview.Reset(source);
    }
    if (pathDrag && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        modelPreview.Cancelled = true;
        modelPreview.Triangles.clear();
    }
    modelPreview.Poll();

    const bool canPlace = !m_IsClosing && !ProjectManager::IsPlaying() &&
                          m_PendingSceneAction == SceneAction::None && !m_ExecuteSceneAction;
    graphDrop.SetContext(GraphDropContext(m_FieldGraphSceneEpoch,canPlace));
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape,false))
        graphDrop.Cancel();
    // Don't interrupt another widget's Undo edit. The CPU job can finish
    // independently; an accepted drop is applied here on the editor thread.
    if (ImGui::IsAnyItemActive() && canPlace)
        return;
    FieldGraphPlacement::Result detail;
    const auto result = graphDrop.Poll(PlaceFieldMesh,&detail);
    using S = FieldGraphPlacement::Status;
    if (result == S::Published)
        AddLog("フィールドをメッシュとして配置しました: %s",detail.name.c_str());
    else if (result != S::Idle && result != S::Pending && result != S::Stale)
        AddLog("フィールド配置: %s",FieldGraphPlacementError(result,detail));
}

EntityID ImGuiManager::UpdateSceneModelDrag(const ImVec2& mouse, bool delivery, const XMMATRIX* viewProjection)
{
    auto& state = modelPreview;
    if (state.Cancelled || state.Delivered || !state.FileExists)
    {
        return g_kINVALID_ENTITY;
    }
    auto placement = state.Transform;
    if (!GetAssetPlacementPosition(mouse, placement.Position))
    {
        return g_kINVALID_ENTITY;
    }
    if (delivery)
    {
        state.Delivered = true;
        state.Triangles.clear();
        return PlaceStaticModelInScene(state.Path, state.Relative, placement, state.Convert);
    }
    if (!state.Finished && !state.Job.valid())
    {
        try
        {
            state.Job = std::async(std::launch::async, LoadPlacementTriangles, state.Path, state.Relative, state.Convert);
            state.JobRevision = state.Revision;
        }
        catch (const std::system_error&)
        {
            state.Finished = true;
        }
    }
    if (viewProjection)
    {
        if (!state.Triangles.empty())
        {
            DrawPlacementGhost(state.Triangles, EditorWidgets::BuildWorldMatrix(placement) * *viewProjection,
                               m_SceneViewPos, m_SceneViewSize);
        }
        else
        {
            const ImVec2 pointer(m_SceneViewPos.x + mouse.x, m_SceneViewPos.y + mouse.y);
            auto* draw = ImGui::GetWindowDrawList();
            draw->PushClipRect(m_SceneViewPos, {m_SceneViewPos.x + m_SceneViewSize.x, m_SceneViewPos.y + m_SceneViewSize.y}, true);
            draw->AddCircle(pointer, 8.0f, IM_COL32(82, 188, 247, 235), 16, 2.0f);
            draw->AddText({pointer.x + 12, pointer.y + 12}, IM_COL32(210, 232, 245, 255),
                          state.Finished ? "モデルのプレビューなし" : "モデルを読み込み中…");
            draw->PopClipRect();
        }
    }
    return g_kINVALID_ENTITY;
}

void ImGuiManager::AcceptSceneAssetDrop(const XMMATRIX* viewProjection)
{
    if (!ImGui::BeginDragDropTarget())
    {
        return;
    }
    if (const auto* payload = ImGui::AcceptDragDropPayload("ASSET_PATH", ImGuiDragDropFlags_AcceptBeforeDelivery))
    {
        const auto key = AssetPlacementPreview::PathPayload(payload->Data, payload->DataSize);
        auto& state = modelPreview;
        if (state.Source != payload->SourceId)
        {
            state.Reset(payload->SourceId);
        }
        if (!key.empty() && !state.Cancelled)
        {
            if (state.Payload != key)
            {
                state.Reset(payload->SourceId);
                state.Payload = key;
                try
                {
                    state.Path = filesystem::u8path(key);
                    state.Model = IsModelFile(state.Path);
                    if (state.Model)
                    {
                        std::error_code error;
                        state.FileExists = filesystem::is_regular_file(state.Path, error);
                        if (state.FileExists)
                        {
                            state.Relative = MakeRelativeAssetPath(state.Path);
                            state.Transform = ModelDropTransform(state.Path, state.Relative, state.Convert);
                        }
                    }
                }
                catch (const filesystem::filesystem_error&)
                {
                    state.Path.clear();
                    state.FileExists = false;
                }
            }
            const auto pointer = ImGui::GetIO().MousePos;
            const ImVec2 mouse(pointer.x - m_SceneViewPos.x, pointer.y - m_SceneViewPos.y);
            if (state.Model && (payload->IsDelivery() || ImGui::IsMouseDown(ImGuiMouseButton_Left)))
            {
                UpdateSceneModelDrag(mouse, payload->IsDelivery(), viewProjection);
            }
            else if (!state.Model && payload->IsDelivery() && !state.Path.empty())
            {
                if (IsSceneFieldGraph(state.Path))
                {
                    if (!state.Delivered)
                    {
                        state.Delivered = true;
                        PlaceAssetInScene(state.Path, mouse);
                    }
                }
                else
                    PlaceAssetInScene(state.Path, mouse);
            }
        }
    }
    ImGui::EndDragDropTarget();
}

void ImGuiManager::ValidateSceneModelDrag(const XMMATRIX& viewProjection)
{
    static bool checked = false;
    if (checked)
    {
        return;
    }
    const ImVec2 first(m_SceneViewSize.x * 0.48f, m_SceneViewSize.y * 0.55f);
    const ImVec2 last(m_SceneViewSize.x * 0.53f, m_SceneViewSize.y * 0.59f);
    XMFLOAT3 a{}, b{};
    if (!GetAssetPlacementPosition(first, a) || !GetAssetPlacementPosition(last, b))
    {
        return;
    }
    checked = true;
    const auto previousSelection = m_SelectedEntities;
    const auto previousActive = m_SelectedEntity;
    const auto previousAnchor = m_EntitySelectionAnchor;
    const auto previousUndo = std::move(m_UndoStack);
    const auto previousRedo = std::move(m_RedoStack);
    const auto revision = m_EditRevision;
    m_UndoStack.clear();
    m_RedoStack.clear();
    const size_t initialCount = SceneHierarchy::Entities().size();
    const auto path = filesystem::path("build") /
                      ("editor-drag-fixture-" + std::to_string(GetCurrentProcessId()) + "-" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".obj");
    unsigned failures = 0;
    auto check = [&](bool condition, const char* label) {
        failures += !condition;
        WriteGraphicsLog("Editor model drag validation: %s %s\n", label, condition ? "PASS" : "FAIL");
    };
    EntityID entity = g_kINVALID_ENTITY;
    try
    {
        std::error_code ec;
        filesystem::create_directories(path.parent_path(), ec);
        {
            std::ofstream fixture(path, std::ios::binary | std::ios::trunc);
            fixture << "v -50 0 0\nv 50 0 0\nv 0 80 -30\nv 0 0 80\nf 1 2 3\nf 1 4 2\nf 2 4 3\nf 3 4 1\n";
        }
        auto& state = modelPreview;
        state.Reset(ImGui::GetID("##AssetDragValidation"));
        state.Model = true;
        state.Path = path;
        state.FileExists = filesystem::is_regular_file(path, ec);
        state.Relative = MakeRelativeAssetPath(path);
        state.Transform = ModelDropTransform(path, state.Relative, state.Convert);
        const auto start = std::chrono::steady_clock::now();
        UpdateSceneModelDrag(first, false, nullptr);
        check(state.Job.valid(), "first hover queues preview worker");
        if (state.Job.valid())
        {
            state.Job.wait();
            state.Poll();
        }
        const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        check(state.Finished && state.Triangles.size() == 4, "read-only OBJ builds actual mesh preview");
        check(SceneHierarchy::Entities().size() == initialCount && m_UndoStack.empty() && m_SelectedEntity == previousActive,
              "hover does not create, select or record undo");
        auto* draw = ImGui::GetWindowDrawList();
        const int before = draw->VtxBuffer.Size;
        const auto drawStart = std::chrono::steady_clock::now();
        UpdateSceneModelDrag(first, false, &viewProjection);
        UpdateSceneModelDrag(last, false, &viewProjection);
        const double drawMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart).count();
        check(draw->VtxBuffer.Size > before && XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&a) - XMLoadFloat3(&b))) > 1e-6f,
              "ghost geometry follows a moving pointer");
        check(!state.Job.valid(), "pointer movement reuses geometry");
        check(!filesystem::exists(filesystem::path(path.wstring() + L".meta")), "hover creates no asset metadata");
        check(UpdateSceneModelDrag({-1, -1}, true, nullptr) == g_kINVALID_ENTITY && m_UndoStack.empty(),
              "outside viewport cannot place");
        state.Cancelled = true;
        check(UpdateSceneModelDrag(last, true, nullptr) == g_kINVALID_ENTITY && m_UndoStack.empty(),
              "cancelled drag cannot place");
        state.Cancelled = false;
        entity = UpdateSceneModelDrag(last, true, nullptr);
        check(entity != g_kINVALID_ENTITY && SceneHierarchy::Entities().size() == initialCount + 1 &&
                  m_UndoStack.size() == 1 && m_SelectedEntity == entity,
              "delivery creates exactly one entity and undo entry");
        if (entity != g_kINVALID_ENTITY)
        {
            const auto& placed = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            check(std::memcmp(&placed.Position, &b, sizeof(b)) == 0, "delivery matches the last preview position");
            check(UpdateSceneModelDrag(last, true, nullptr) == g_kINVALID_ENTITY && m_UndoStack.size() == 1,
                  "duplicate delivery cannot place twice");
            Undo();
            check(!Registry::IsAlive(entity) && SceneHierarchy::Entities().size() == initialCount, "one undo removes placement");
        }
        WriteGraphicsLog("Editor model drag validation: OBJ prep %.3f ms, two ghost draws %.3f ms\n", loadMs, drawMs);
    }
    catch (const std::exception& error)
    {
        ++failures;
        WriteGraphicsLog("Editor model drag validation exception: %s\n", error.what());
    }
    if (entity != g_kINVALID_ENTITY && Registry::IsAlive(entity))
    {
        World::DestroyEntity(Entity(entity));
    }
    modelPreview.Reset();
    m_SelectedEntities = previousSelection;
    m_SelectedEntity = previousActive;
    m_EntitySelectionAnchor = previousAnchor;
    m_UndoStack = previousUndo;
    m_RedoStack = previousRedo;
    m_EditRevision = revision;
    std::error_code ec;
    filesystem::remove(path, ec);
    filesystem::remove(filesystem::path(path.wstring() + L".meta"), ec);
    WriteGraphicsLog("Editor model drag validation: complete, %u failures\n", failures);
}

void ImGuiManager::PlaceAssetInScene(const filesystem::path& path, const ImVec2& sceneMouse)
{
    if (IsSceneFieldGraph(path))
    {
        const bool canPlace = !m_IsClosing && !ProjectManager::IsPlaying() &&
                              m_PendingSceneAction == SceneAction::None && !m_ExecuteSceneAction;
        const auto context = GraphDropContext(m_FieldGraphSceneEpoch,canPlace);
        graphDrop.SetContext(context);
        if (!canPlace)
        {
            AddLog("フィールドはシーンの編集中に配置してください。");
            return;
        }
        XMFLOAT3 pos{};
        if (!GetAssetPlacementPosition(sceneMouse, pos))
            return;

        // Capture only the absolute paths and the release point on this
        // thread. Canonical containment, link checks and the bounded file
        // read run in the worker; no registry metadata or temporary file.
        std::error_code error;
        auto root = filesystem::absolute(m_AssetRoot,error);
        if (error)
        {
            AddLog("アセットフォルダを確認できませんでした。");
            return;
        }
        auto source = filesystem::absolute(path,error);
        if (error)
        {
            AddLog("フィールドのパスを確認できませんでした。");
            return;
        }
        const auto queued = graphDrop.Queue({context,++graphDropDelivery,std::move(root),std::move(source),
                                              {pos.x,pos.y,pos.z}});
        using S = FieldGraphPlacement::Status;
        if (queued == S::Accepted)
            AddLog("フィールドの表面を生成中です。");
        else if (queued == S::Busy)
            AddLog("別のフィールドを生成中です。完了後にもう一度ドロップしてください。");
        else
            AddLog("フィールドの生成を開始できませんでした。");
        return;
    }
    const string relative = MakeRelativeAssetPath(path);
    if (IsTextureFile(path))
    {
        TextureManager::LoadTexture(relative.c_str());
        if (m_SelectedEntity != g_kINVALID_ENTITY && Registry::IsAlive(m_SelectedEntity))
        {
            MaterialSystem::SetTexture(m_SelectedEntity, relative.c_str());
            AddLog("ドラッグ&ドロップでテクスチャ適用: %s", relative.c_str());
        }
        return;
    }

    const bool prefab = IsPrefabFile(path);
    const bool niagara = AssetRegistry::Classify(path) == AssetType::Niagara;
    const bool geometryGraph = GeometryNodeWindow::IsGraphFile(path);
    if (!prefab && !niagara && !geometryGraph && !IsModelFile(path))
    {
        AddLog("シーンD&D無視: %s", relative.c_str());
        return;
    }

    XMFLOAT3 pos{};
    if (!GetAssetPlacementPosition(sceneMouse, pos))
    {
        return;
    }

    if (niagara || geometryGraph)
    {
        const auto entity = niagara ? PlaceNiagaraAsset(path) : GeometryNodeWindow::Place(path);
        if (Registry::IsAlive(entity))
        {
            ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position = pos;
        }
        return;
    }
    if (prefab)
    {
        LoadPrefabInstance(path, g_kINVALID_ENTITY, nullptr, &pos);
        return;
    }
    bool convert = false;
    auto placement = ModelDropTransform(path, relative, convert);
    placement.Position = pos;
    PlaceStaticModelInScene(path, relative, placement, convert);
}

EntityID ImGuiManager::PlaceStaticModelInScene(const filesystem::path& path, const string& relative,
                                              const TransformComponent& transform, bool convert)
{
    std::error_code error;
    if (!filesystem::is_regular_file(path, error))
    {
        return g_kINVALID_ENTITY;
    }
    const int modelId = ModelManager::LoadStaticModel(relative.c_str(), convert);
    if (modelId < 0)
    {
        AddLog("モデル読み込み失敗: %s", relative.c_str());
        return g_kINVALID_ENTITY;
    }
    auto entity = World::CreateEntity()
                      .Add<NameComponent>()
                      .Add<TransformComponent>()
                      .Add<MeshComponent>()
                      .Add<AABBComponent>()
                      .Add<MaterialComponent>()
                      .Add<StaticModelComponent>();

    {
        const auto stem = path.stem().u8string(); // ImGui とシーンファイルは UTF-8。
        entity.SetName(string(stem.begin(), stem.end()));
    }
    entity.Get<TransformComponent>() = transform;
    auto& modelComponent = entity.Get<StaticModelComponent>();
    modelComponent.IsConvert = convert;
    modelComponent.ModelPath = relative;
    modelComponent.ModelId = modelId;
    if (auto* model = ModelManager::GetStaticModel(modelId))
    {
        entity.Get<AABBComponent>().Center = model->GetAabbCenter();
        entity.Get<AABBComponent>().Extents = model->GetAabbExtents();
    }
    else
    {
        entity.Get<AABBComponent>().Center = {0.0f, 1.0f, 0.0f};
        entity.Get<AABBComponent>().Extents = {0.7f, 1.0f, 0.7f};
    }

    auto& material = entity.Get<MaterialComponent>();
    material.TextureID = TextureManager::GetDefaultTextureIndex();
    material.UseTexture = true;
    material.ReceivingPostProcess = true;

    EntitySnapshot missing{};
    missing.Entity = entity.GetID();
    PushUndoSnapshot(missing);
    SelectEntity(entity.GetID());
    const auto& pos = transform.Position;
    AddLog("モデル配置: %s at %.2f %.2f %.2f", relative.c_str(), pos.x, pos.y, pos.z);
    return entity.GetID();
}

bool ImGuiManager::IsTextureFile(const filesystem::path& path)
{
    string ext = path.extension().generic_string();
    transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(tolower(c));
    });
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga" || ext == ".dds" ||
           ext == ".ktx2";
}

bool ImGuiManager::IsModelFile(const filesystem::path& path)
{
    string ext = path.extension().generic_string();
    transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(tolower(c));
    });
    return ext == ".fbx" || ext == ".obj" || ext == ".vrm" || ext == ".pmx" || ext == ".gltf" || ext == ".glb" ||
           AssetPlacementPreview::IsVirtualGeometryExtension(ext);
}

string ImGuiManager::MakeRelativeAssetPath(const filesystem::path& path)
{
    // モデルとテクスチャは u8path で UTF-8 を復号する。generic_string() は ANSI（CP932）を返し、
    // 日本語名のファイルがドラッグ＆ドロップ後に読み込めなくなっていた。
    const auto utf8 = [](const filesystem::path& value) {
        const auto text = value.generic_u8string();
        return string(text.begin(), text.end());
    };
    if (path.is_relative())
    {
        return utf8(path);
    }

    error_code ec;
    filesystem::path relative = filesystem::relative(path, filesystem::current_path(), ec);
    if (ec)
    {
        relative = path;
    }
    return utf8(relative);
}

// ============================================================================
// アセットブラウザ：作成メニュー / ユニーク名 / D&D 移動
// ============================================================================
filesystem::path ImGuiManager::MakeUniqueAssetPath(const filesystem::path& directory, const filesystem::path& stem,
                                                   const filesystem::path& extension)
{
    error_code ec;
    const filesystem::path baseStem = stem.empty() ? filesystem::path("New") : stem;
    auto occupied = [&](const filesystem::path& candidate) {
        return filesystem::exists(candidate, ec) ||
               filesystem::exists(filesystem::path(candidate.wstring() + L".meta"), ec);
    };
    filesystem::path candidate = directory / baseStem;
    candidate += extension;
    for (unsigned int suffix = 1; occupied(candidate) && suffix < 10000; ++suffix)
    {
        candidate = directory / baseStem;
        candidate += L" " + to_wstring(suffix);
        candidate += extension;
    }
    return candidate;
}

void ImGuiManager::DrawAssetCreateMenuItems(const filesystem::path& directory)
{
    using VectorIcons::Icon;
    const auto typeColor = [](const char* extension) {
        return VectorIcons::ForExtension(extension, false).Color;
    };

    EditorMenus::Section("フォルダ");
    if (EditorMenus::Item(Icon::NewFolder, "新規フォルダ"))
    {
        CreateFolderAsset(directory);
    }

    EditorMenus::Section("アセットをインポート");
    const string importLabel = "インポート先: /" + PathToUtf8(directory.lexically_relative(m_AssetRoot.parent_path()));
    if (EditorMenus::Item(Icon::Import, importLabel.c_str()))
    {
        filesystem::path source;
        if (ProceduralIO::OpenFileDialog(L"すべてのファイル (*.*)\0*.*\0", source))
        {
            ImportAssetFile(source, directory);
            m_AssetBrowserRescan = true;
        }
    }

    EditorMenus::Section("基本アセットを作成");
    if (EditorMenus::LargeItem("CreateBlueprint", Icon::Blueprint, typeColor(".unabp"), "ブループリント",
                               "ノードでロジックを組む UNA ブループリントを作成します。"))
    {
        CreateBlueprintAsset(directory);
    }
    if (EditorMenus::LargeItem("CreateScene", Icon::Scene, typeColor(".scene"), "シーン",
                               "カメラと太陽だけの空のシーンを作成します。"))
    {
        CreateSceneAsset(directory);
    }
    if (EditorMenus::LargeItem("CreateMaterial", Icon::Material, typeColor(".material"), "マテリアル",
                               "表面の見た目を決めるマテリアルを作成し、マテリアルエディターで開きます。"))
    {
        CreateMaterialAsset(directory);
    }

    if (EditorMenus::LargeItem("CreateGeometryGraph", Icon::Node, typeColor(".geograph"), "ジオメトリグラフ",
                               "ノードで形状や配置を作るグラフを作成し、ジオメトリノードで開きます。"))
    {
        GeometryNodeWindow::Create(MakeUniqueAssetPath(directory, "NewGeometryGraph", ".geograph"));
        m_AssetBrowserRescan = true;
    }

    EditorMenus::Section("高度なアセットを作成");
    if (EditorMenus::Menu(Icon::Niagara, "エフェクト", true, typeColor(".naiagara")))
    {
        if (EditorMenus::Item(Icon::Niagara, "Niagara システム", nullptr, true, typeColor(".naiagara")))
        {
            CreateNiagaraAsset(directory);
        }
        ImGui::EndMenu();
    }
    if (EditorMenus::Menu(Icon::Script, "スクリプト", true, typeColor(".una")))
    {
        if (EditorMenus::Item(Icon::Script, "UNA スクリプト (.una)", nullptr, true, typeColor(".una")))
        {
            CreateUnaScriptAsset(directory);
        }
        if (EditorMenus::Item(Icon::Blueprint, "UNA ブループリント (.unabp)", nullptr, true, typeColor(".unabp")))
        {
            CreateBlueprintAsset(directory);
        }
        ImGui::EndMenu();
    }
    if (EditorMenus::Menu(Icon::File, "その他"))
    {
        if (EditorMenus::Item(Icon::File, "空のテキストファイル"))
        {
            const filesystem::path path = MakeUniqueAssetPath(directory, "NewFile", ".txt");
            CreateAssetFile(path);
            m_SelectedAssetPath = path;
            m_AssetBrowserRescan = true;
        }
        ImGui::EndMenu();
    }
}

void ImGuiManager::CreateFolderAsset(const filesystem::path& directory)
{
    error_code ec;
    const filesystem::path path = MakeUniqueAssetPath(directory, "NewFolder", {});
    if (filesystem::create_directories(path, ec) && !ec)
    {
        AddLog("フォルダ作成: %s", PathToUtf8(path).c_str());
        m_SelectedAssetPath = path;
    }
    else
    {
        AddLog("フォルダ作成失敗: %s", PathToUtf8(path).c_str());
    }
    m_AssetBrowserRescan = true;
}

void ImGuiManager::CreateNiagaraAsset(const filesystem::path& directory)
{
    const auto path = MakeUniqueAssetPath(directory, "NewNiagara", ".naiagara");
    auto system = Niagara::MakeDefaultSystem();
    string error;
    if (Niagara::Save(path, system, error))
    {
        MaterialManager::Registry().Register(path, AssetType::Niagara, error);
        m_SelectedAssetPath = path;
        m_AssetBrowserRescan = true;
        ShowNiagaraAsset(path);
    }
    else
    {
        AddLog("Niagara作成失敗: %s", error.c_str());
    }
}

void ImGuiManager::CreateUnaScriptAsset(const filesystem::path& directory)
{
    const auto path = MakeUniqueAssetPath(directory, "NewScript", ".una");
    string error;
    if (ScriptSystem::SaveSourceToFile(path, Una::ApiCatalog::MakeDefaultScriptCode(), error))
    {
        m_SelectedAssetPath = path;
        m_AssetBrowserRescan = true;
        ShowUnaScriptAsset(path);
    }
    else
    {
        AddLog("UNAスクリプト作成失敗: %s", error.c_str());
    }
}

void ImGuiManager::CreateBlueprintAsset(const filesystem::path& directory)
{
    const auto path = MakeUniqueAssetPath(directory, "NewBlueprint", ".unabp");
    string error;
    if (UnaBlueprintWindow::CreateAsset(path, error))
    {
        m_SelectedAssetPath = path;
        m_AssetBrowserRescan = true;
        UnaBlueprintWindow::OpenFile(path);
    }
    else
    {
        AddLog("UNAブループリント作成失敗: %s", error.c_str());
    }
}

void ImGuiManager::CreateMaterialAsset(const filesystem::path& directory)
{
    error_code ec;
    filesystem::create_directories(directory, ec);
    const filesystem::path path = MakeUniqueAssetPath(directory, "NewMaterial", ".material");
    CreateAssetFile(path); // 保存 → GUID 登録 → マテリアルエディターを開く
    if (filesystem::exists(path, ec))
    {
        m_SelectedAssetPath = path;
    }
    m_AssetBrowserRescan = true;
}

void ImGuiManager::CreateSceneAsset(const filesystem::path& directory)
{
    error_code ec;
    filesystem::create_directories(directory, ec);
    const filesystem::path path = MakeUniqueAssetPath(directory, "NewScene", SceneFile::kExtension);

    // 空のシーン。createDefaults=true のシーンは、開いたときにエンティティが無ければ
    // 「新規シーン」と同じ既定のカメラと太陽を作る（Unity の新規シーンと同じ構成）。
    Json::Value root(Json::objectValue);
    root["format"] = "DX12Scene";
    root["version"] = SceneFile::kVersion;
    root["createDefaults"] = true;
    root["entities"] = Json::Value(Json::arrayValue);
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    string error;
    if (!WriteAssetFile(path, Json::writeString(writer, root), error))
    {
        AddLog("シーン作成失敗: %s", error.c_str());
        return;
    }
    m_SelectedAssetPath = path;
    m_AssetBrowserRescan = true;
    AddLog("シーン作成: %s（ダブルクリックで開く）", PathToUtf8(path).c_str());
}

bool ImGuiManager::IsInsideAssetRoot(const filesystem::path& path)
{
    const filesystem::path root = CanonicalOf(m_AssetRoot);
    const filesystem::path target = CanonicalOf(path);
    const filesystem::path relative = target.lexically_relative(root);
    return !relative.empty() && relative != "." && *relative.begin() != "..";
}

void ImGuiManager::BeginAssetDragSource(const filesystem::path& path, bool isDirectory)
{
    if (!ImGui::BeginDragDropSource())
    {
        return;
    }
    const string label = PathToUtf8(path.filename());
    if (m_SelectedAssetKeys.size() > 1 && IsAssetSelected(path))
    {
        // 複数選択中の項目を掴んだ：選択全体をまとめて運ぶ。
        m_DraggedAssetPaths = GetSelectedAssetPaths();
        const int count = static_cast<int>(m_DraggedAssetPaths.size());
        ImGui::SetDragDropPayload(kAssetMultiPayload, &count, sizeof(count));
        ImGui::Text("%d 個の項目", count);
    }
    else if (isDirectory)
    {
        const wstring wide = path.wstring();
        ImGui::SetDragDropPayload(kAssetDirectoryPayload, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
        ImGui::Text("フォルダ: %s", label.c_str());
    }
    else
    {
        // Preserve the literal field path: filesystem::relative canonicalizes
        // an absolute input and can hide links from the drop worker's checks.
        const string relative = IsSceneFieldGraph(path) ? PathToUtf8(path) : MakeRelativeAssetPath(path);
        const auto type = AssetRegistry::Classify(path);
        bool sent = false;
        if (type == AssetType::Material || type == AssetType::Texture || type == AssetType::Noise)
        {
            string error;
            const AssetDragPayload payload{MaterialManager::Registry().Register(path, type, error), type};
            if (payload.Handle != 0)
            {
                ImGui::SetDragDropPayload(AssetPayloadType, &payload, sizeof(payload));
                sent = true;
            }
        }
        if (!sent)
        {
            // シーンへの配置（モデル）とフォルダ移動の両方が受け取る
            ImGui::SetDragDropPayload("ASSET_PATH", relative.c_str(), relative.size() + 1);
        }
        ImGui::TextUnformatted(label.c_str());
    }
    ImGui::TextDisabled("フォルダにドロップで移動");
    ImGui::EndDragDropSource();
}

filesystem::path ImGuiManager::CreatePrefabFromDrop(const Registry::EntityRef& root,
                                                    const filesystem::path& directory)
{
    if (root.Id == g_kINVALID_ENTITY)
    {
        AddLog("プレハブ作成: 共通の親を選択してからドロップしてください");
        return {};
    }
    if (!Registry::IsCurrent(root) || !IsEditableEntity(root.Id))
    {
        AddLog("プレハブ作成中止: ドラッグしたオブジェクトは現在のシーンにありません");
        return {};
    }

    const auto destination = CanonicalOf(directory);
    error_code error;
    if (!filesystem::is_directory(destination, error) ||
        (destination != CanonicalOf(m_AssetRoot) && !IsInsideAssetRoot(destination)))
    {
        AddLog("プレハブ作成中止（保存先が不正）: %s", PathToUtf8(directory).c_str());
        return {};
    }

    string name = GetEntityDisplayName(root.Id);
    for (char& character : name)
    {
        if (static_cast<unsigned char>(character) < 32 || std::string_view("<>:\"/\\|?*").find(character) != string::npos)
        {
            character = '_';
        }
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '.'))
    {
        name.pop_back();
    }
    const auto target = MakeUniqueAssetPath(destination, filesystem::u8path(name.empty() ? "Prefab" : name), ".prefab");
    return SavePrefabAsset(root.Id, target, true) ? target : filesystem::path{};
}

filesystem::path ImGuiManager::AcceptAssetMoveDrop(const filesystem::path& destinationDirectory)
{
    if (const auto* payload = ImGui::AcceptDragDropPayload("SCENE_ENTITIES"))
    {
        Registry::EntityRef root{};
        if (!payload->Data || payload->DataSize != static_cast<int>(sizeof(root)))
        {
            return {};
        }
        memcpy(&root, payload->Data, sizeof(root));
        return CreatePrefabFromDrop(root, destinationDirectory);
    }

    if (ImGui::AcceptDragDropPayload(kAssetMultiPayload))
    {
        const vector<filesystem::path> sources = m_DraggedAssetPaths;
        m_DraggedAssetPaths.clear();
        vector<filesystem::path> moved;
        for (const auto& item : sources)
        {
            if (MoveAssetPath(item, destinationDirectory))
            {
                moved.push_back(m_LastRelocatedAssetPath);
            }
        }
        // 移動先フォルダを表示中なら、移動した項目を選択したままにする
        if (!moved.empty())
        {
            ClearAssetSelection();
            if (CanonicalOf(destinationDirectory) == CanonicalOf(m_CurrentAssetDirectory))
            {
                for (const auto& item : moved)
                {
                    AddAssetToSelection(item);
                }
                m_SelectedAssetPath = moved.back();
                m_AssetSelectionAnchor = moved.front();
            }
        }
        return {};
    }
    filesystem::path source;
    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(AssetPayloadType))
    {
        if (payload->DataSize == sizeof(AssetDragPayload))
        {
            AssetDragPayload asset{};
            memcpy(&asset, payload->Data, sizeof(asset));
            source = MaterialManager::Registry().Resolve(asset.Handle);
        }
    }
    else if (const ImGuiPayload* pathPayload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
    {
        const char* text = static_cast<const char*>(pathPayload->Data);
        if (text && text[0] != '\0')
        {
            source = filesystem::u8path(text); // ペイロードは UTF-8。
        }
    }
    else if (const ImGuiPayload* directoryPayload = ImGui::AcceptDragDropPayload(kAssetDirectoryPayload))
    {
        const wchar_t* text = static_cast<const wchar_t*>(directoryPayload->Data);
        if (text && text[0] != L'\0')
        {
            source = filesystem::path(text);
        }
    }
    if (!source.empty())
    {
        MoveAssetPath(source, destinationDirectory);
    }
    return {};
}

bool ImGuiManager::MoveAssetPath(const filesystem::path& source, const filesystem::path& destinationDirectory)
{
    error_code ec;
    const filesystem::path root = CanonicalOf(m_AssetRoot);
    const filesystem::path from = CanonicalOf(source);
    const filesystem::path toDirectory = CanonicalOf(destinationDirectory);

    if (!filesystem::exists(from, ec) || !IsInsideAssetRoot(from))
    {
        AddLog("移動中止（asset外または存在しない）: %s", PathToUtf8(source).c_str());
        return false;
    }
    if (!filesystem::is_directory(toDirectory, ec) || !(toDirectory == root || IsInsideAssetRoot(toDirectory)))
    {
        AddLog("移動中止（移動先が不正）: %s", PathToUtf8(destinationDirectory).c_str());
        return false;
    }
    if (from.parent_path() == toDirectory)
    {
        return false; // 同じフォルダ：何もしない
    }
    const bool isDirectory = filesystem::is_directory(from, ec);
    if (isDirectory && IsSameOrInside(toDirectory, from))
    {
        AddLog("フォルダを自分自身の中へは移動できません: %s", PathToUtf8(from.filename()).c_str());
        return false;
    }

    // 同名があれば "名前 1" のように連番を付ける
    filesystem::path target = toDirectory / from.filename();
    if (filesystem::exists(target, ec) || filesystem::exists(filesystem::path(target.wstring() + L".meta"), ec))
    {
        target = isDirectory ? MakeUniqueAssetPath(toDirectory, from.filename(), {})
                             : MakeUniqueAssetPath(toDirectory, from.stem(), from.extension());
    }
    return RelocateAssetPath(from, target, isDirectory, "移動");
}

// from（正規化済み）→ target へ実際に動かし、.meta・ブラウザ状態・シーン内参照を付け替える。移動とリネームで共用
bool ImGuiManager::RelocateAssetPath(const filesystem::path& from, const filesystem::path& target, bool isDirectory,
                                     const char* verb)
{
    error_code ec;
    // 大文字小文字だけの変更（Windows では同じファイル扱い）にも対応するため、一時名を経由する
    const bool caseOnly = filesystem::equivalent(from, target, ec) && from.filename() != target.filename();
    ec.clear();
    if (caseOnly)
    {
        filesystem::path temporary = from;
        temporary += L".renaming";
        filesystem::rename(from, temporary, ec);
        if (!ec)
        {
            filesystem::rename(temporary, target, ec);
        }
        if (ec)
        {
            error_code rollback;
            filesystem::rename(temporary, from, rollback);
        }
    }
    else
    {
        filesystem::rename(from, target, ec);
    }
    if (ec)
    {
        AddLog("%s失敗: %s (%s)", verb, PathToUtf8(from).c_str(), ec.message().c_str());
        return false;
    }
    // ファイルの .meta（GUID）も一緒に動かす。GUID が変わらないので、マテリアル・テクスチャの参照は切れない
    if (!isDirectory)
    {
        const filesystem::path fromMeta(from.wstring() + L".meta");
        if (filesystem::exists(fromMeta, ec))
        {
            filesystem::rename(fromMeta, filesystem::path(target.wstring() + L".meta"), ec);
            if (ec)
            {
                error_code rollback;
                filesystem::rename(target, from, rollback);
                AddLog("%s失敗（.meta）: %s (%s)", verb, PathToUtf8(from).c_str(), ec.message().c_str());
                return false;
            }
        }
        // #8 付属ファイル（マテリアルグラフ）も一緒に動かす。一覧で隠していても取り残さない
        for (const wchar_t* suffix : {L".graph.json", L".graph.recovery.json"})
        {
            const filesystem::path fromCompanion(from.wstring() + suffix);
            error_code companionError;
            if (filesystem::exists(fromCompanion, companionError))
            {
                filesystem::rename(fromCompanion, filesystem::path(target.wstring() + suffix), companionError);
                if (companionError)
                {
                    AddLog("%s: 付属ファイルを移動できません: %s", verb, PathToUtf8(fromCompanion).c_str());
                }
            }
        }
    }

    // ブラウザの状態を付け替える（パスは "asset/..." の作業フォルダ相対で保持している）
    const filesystem::path oldRelative = ToWorkingRelative(from);
    const filesystem::path newRelative = ToWorkingRelative(target);
    const string oldText = oldRelative.generic_string();
    const string newText = newRelative.generic_string();
    auto remap = [&](filesystem::path& value) {
        if (value.empty())
        {
            return false;
        }
        const filesystem::path canonical = CanonicalOf(value);
        if (canonical == from || (isDirectory && IsSameOrInside(canonical, from)))
        {
            value = newRelative / ToWorkingRelative(canonical).lexically_relative(oldRelative);
            value = value.lexically_normal();
            return true;
        }
        return false;
    };
    // 移動元自身は存在しないので CanonicalOf では比較できない場合がある → 文字列でも判定
    auto remapByText = [&](filesystem::path& value) {
        string text = value.generic_string();
        if (RemapPathString(text, oldText, newText))
        {
            value = filesystem::path(text);
            return true;
        }
        return remap(value);
    };
    remapByText(m_SelectedAssetPath);
    remapByText(m_CurrentAssetDirectory);
    if (remapByText(m_ScenePath))
    {
        SaveProjectSettings(); // cfg の scene= を新しい場所に
    }

    // シーン内の文字列パス参照（モデル・テクスチャ）を付け替える。次回保存で新しいパスが書かれる
    int remappedReferences = 0;
    for (EntityID entity : CollectSceneEntities())
    {
        if (ComponentManager::HasComponent<NameComponent>(entity))
        {
            auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
            remappedReferences += RemapPathString(name.PrefabAssetPath, oldText, newText) ? 1 : 0;
        }
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            auto& model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
            remappedReferences += RemapPathString(model.ModelPath, oldText, newText) ? 1 : 0;
        }
        if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            auto& model = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
            remappedReferences += RemapPathString(model.ModelPath, oldText, newText) ? 1 : 0;
            for (auto& animationPath : model.AnimationPaths)
            {
                remappedReferences += RemapPathString(animationPath, oldText, newText) ? 1 : 0;
            }
        }
        if (ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
            remappedReferences += RemapPathString(material.TexturePath, oldText, newText) ? 1 : 0;
            remappedReferences += RemapPathString(material.NormalMapPath, oldText, newText) ? 1 : 0;
        }
    }

    MaterialManager::Refresh(); // .meta から GUID → 新しいパスを再登録
    m_AssetBrowserRescan = true;
    m_LastRelocatedAssetPath = newRelative;
    // 複数選択・クリップボード内のパスも付け替える
    {
        vector<filesystem::path> selection = m_SelectedAssetPaths;
        const filesystem::path focus = m_SelectedAssetPath;
        for (auto& item : selection)
        {
            remapByText(item);
        }
        m_SelectedAssetKeys.clear();
        m_SelectedAssetPaths.clear();
        for (const auto& item : selection)
        {
            AddAssetToSelection(item);
        }
        if (!focus.empty())
        {
            AddAssetToSelection(m_SelectedAssetPath);
        }
        for (auto& item : m_AssetClipboard)
        {
            remapByText(item);
        }
        remapByText(m_AssetSelectionAnchor);
    }
    if (remappedReferences > 0)
    {
        AddLog("%s: %s → %s（シーン内参照 %d 件を更新）", verb, oldText.c_str(), newText.c_str(), remappedReferences);
    }
    else
    {
        AddLog("%s: %s → %s", verb, oldText.c_str(), newText.c_str());
    }
    return true;
}

// ============================================================================
// アセットブラウザ：F2 / 右クリック「名前を変更」によるその場リネーム
//  ・ファイルは拡張子を除いた名前だけを編集（拡張子を変えると種類が変わり参照が切れるため）
//  ・Enter / 他をクリック（フォーカス外れ）で確定、Esc で取り消し
//  ・.meta（GUID）も一緒にリネームするので、マテリアル・テクスチャ参照は切れない
// ============================================================================
void ImGuiManager::BeginAssetRename(const filesystem::path& path)
{
    error_code ec;
    if (path.empty() || !filesystem::exists(path, ec) || !IsInsideAssetRoot(path))
    {
        return;
    }
    const bool isDirectory = filesystem::is_directory(path, ec);
    const string name = PathToUtf8(isDirectory ? path.filename() : path.stem());
    strncpy_s(m_AssetRenameBuffer, name.c_str(), _TRUNCATE);
    m_RenamingAssetPath = path;
    m_SelectedAssetPath = path;
    m_AssetRenameFrames = 0;
}

void ImGuiManager::DrawAssetRenameField(const filesystem::path& path, bool isDirectory, const ImVec2& position,
                                        float width)
{
    const ImVec2 restore = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(position.x, position.y - 2.0f));
    ImGui::SetNextItemWidth(width);
    if (m_AssetRenameFrames == 0)
    {
        ImGui::SetKeyboardFocusHere();
    }
    const bool entered = ImGui::InputText("##AssetRename", m_AssetRenameBuffer, IM_ARRAYSIZE(m_AssetRenameBuffer),
                                          ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const bool active = ImGui::IsItemActive();
    const bool deactivated = ImGui::IsItemDeactivated();
    const bool cancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    ImGui::SetCursorScreenPos(restore);
    ImGui::Dummy(ImVec2(0.0f, 0.0f)); // 復元した位置までレイアウト境界を確定する。
    ++m_AssetRenameFrames;

    if (cancelled)
    {
        m_RenamingAssetPath.clear();
        return;
    }
    if (entered || deactivated)
    {
        const string newName = m_AssetRenameBuffer;
        const filesystem::path source = path;
        m_RenamingAssetPath.clear();
        RenameAssetPath(source, newName, isDirectory);
        return;
    }
    // フォーカスを取れなかった（別ウィンドウのクリック等）場合は取り消す
    if (!active && m_AssetRenameFrames > 2)
    {
        m_RenamingAssetPath.clear();
    }
}

bool ImGuiManager::RenameAssetPath(const filesystem::path& source, const string& newNameUtf8, bool isDirectory)
{
    // 前後の空白を除く
    const size_t first = newNameUtf8.find_first_not_of(" \t");
    const size_t last = newNameUtf8.find_last_not_of(" \t.");
    if (first == string::npos || last == string::npos || last < first)
    {
        AddLog("名前が空のためリネームを取り消しました");
        return false;
    }
    const string trimmed = newNameUtf8.substr(first, last - first + 1);
    if (trimmed.find_first_of("\\/:*?\"<>|") != string::npos)
    {
        AddLog("名前に使えない文字が含まれています（\\ / : * ? \" < > |）: %s", trimmed.c_str());
        return false;
    }
    string upper = trimmed;
    transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) {
        return static_cast<char>(toupper(c));
    });
    for (const char* reserved : {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "LPT1", "LPT2", "LPT3"})
    {
        if (upper == reserved)
        {
            AddLog("Windows の予約名は使えません: %s", trimmed.c_str());
            return false;
        }
    }

    error_code ec;
    const filesystem::path from = CanonicalOf(source);
    if (!filesystem::exists(from, ec) || !IsInsideAssetRoot(from))
    {
        AddLog("リネーム中止（asset外または存在しない）: %s", PathToUtf8(source).c_str());
        return false;
    }
    filesystem::path newFileName = Utf8ToPath(trimmed.c_str());
    if (!isDirectory)
    {
        newFileName += from.extension(); // 拡張子は維持
    }
    if (newFileName == from.filename())
    {
        return false; // 変更なし
    }
    const filesystem::path target = from.parent_path() / newFileName;
    const bool caseOnly = filesystem::equivalent(from, target, ec);
    ec.clear();
    if (!caseOnly &&
        (filesystem::exists(target, ec) || filesystem::exists(filesystem::path(target.wstring() + L".meta"), ec)))
    {
        AddLog("同じ名前のファイル / フォルダが既にあります: %s", PathToUtf8(newFileName).c_str());
        return false;
    }
    return RelocateAssetPath(from, target, isDirectory, "リネーム");
}

// ============================================================================
// アセットブラウザ：複数選択とクリップボード（Windows エクスプローラー準拠）
//  クリック            : 単一選択          Ctrl+クリック : 追加 / 解除
//  Shift+クリック      : 範囲選択          Ctrl+Shift+クリック : 範囲を追加
//  背景ドラッグ        : 矩形選択（Ctrl で追加）
//  Ctrl+A すべて選択 / Esc 解除 / 矢印・Home・End 移動（Shift で範囲）/ Ctrl+Space 切替
//  Ctrl+C コピー / Ctrl+X 切り取り / Ctrl+V 貼り付け / Ctrl+D 複製 / Delete 削除 / F2 名前変更
//  Enter 開く / Backspace・Alt+↑ 上のフォルダ
// ============================================================================
wstring ImGuiManager::AssetSelectionKey(const filesystem::path& path)
{
    wstring key = path.lexically_normal().generic_wstring();
    // Windows のファイル名は大文字小文字を区別しない
    transform(key.begin(), key.end(), key.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(towlower(c));
    });
    while (key.size() > 1 && key.back() == L'/')
    {
        key.pop_back();
    }
    return key;
}

bool ImGuiManager::IsAssetSelected(const filesystem::path& path)
{
    return !m_SelectedAssetKeys.empty() && m_SelectedAssetKeys.contains(AssetSelectionKey(path));
}

void ImGuiManager::ClearAssetSelection()
{
    m_SelectedAssetPaths.clear();
    m_SelectedAssetKeys.clear();
    m_SelectedAssetPath.clear();
}

void ImGuiManager::SelectAssetOnly(const filesystem::path& path)
{
    ClearAssetSelection();
    AddAssetToSelection(path);
    m_SelectedAssetPath = path;
    m_AssetSelectionAnchor = path;
}

void ImGuiManager::AddAssetToSelection(const filesystem::path& path)
{
    if (path.empty())
    {
        return;
    }
    if (m_SelectedAssetKeys.insert(AssetSelectionKey(path)).second)
    {
        m_SelectedAssetPaths.push_back(path);
    }
    if (m_SelectedAssetPath.empty())
    {
        m_SelectedAssetPath = path;
    }
}

void ImGuiManager::RemoveAssetFromSelection(const filesystem::path& path)
{
    const wstring key = AssetSelectionKey(path);
    if (m_SelectedAssetKeys.erase(key) == 0)
    {
        return;
    }
    m_SelectedAssetPaths.erase(remove_if(m_SelectedAssetPaths.begin(), m_SelectedAssetPaths.end(),
                                         [&](const filesystem::path& item) {
                                             return AssetSelectionKey(item) == key;
                                         }),
                               m_SelectedAssetPaths.end());
    if (AssetSelectionKey(m_SelectedAssetPath) == key)
    {
        m_SelectedAssetPath = m_SelectedAssetPaths.empty() ? filesystem::path{} : m_SelectedAssetPaths.back();
    }
}

// 他の処理が m_SelectedAssetPath を直接書き換えた場合（作成・フォルダ移動など）に複数選択を合わせる
void ImGuiManager::SyncAssetSelection()
{
    if (m_SelectedAssetPath.empty())
    {
        if (!m_SelectedAssetKeys.empty())
        {
            m_SelectedAssetPaths.clear();
            m_SelectedAssetKeys.clear();
        }
        return;
    }
    if (!IsAssetSelected(m_SelectedAssetPath))
    {
        const filesystem::path focus = m_SelectedAssetPath;
        SelectAssetOnly(focus);
    }
}

vector<filesystem::path> ImGuiManager::GetSelectedAssetPaths()
{
    vector<filesystem::path> result;
    result.reserve(m_SelectedAssetPaths.size());
    error_code ec;
    for (const auto& path : m_SelectedAssetPaths)
    {
        if (filesystem::exists(path, ec))
        {
            result.push_back(path);
        }
    }
    return result;
}

void ImGuiManager::OpenAssetItem(const filesystem::path& path)
{
    error_code ec;
    if (filesystem::is_directory(path, ec))
    {
        m_CurrentAssetDirectory = path;
        ClearAssetSelection();
        return;
    }
    if (IsPrefabFile(path))
    {
        LoadPrefabInstance(path);
        return;
    }
    if (!filesystem::is_directory(path))
    {
        PushRecentAsset(path); // #9 最近使ったもの
    }
    if (IsSceneFile(path))
    {
        RequestOpenScene(path); // 未保存なら確認ポップアップ
        return;
    }
    if (ScriptSystem::IsUnaScriptPath(path))
    {
        ShowUnaScriptAsset(path);
        return;
    }
    if (ScriptSystem::IsUnaBlueprintPath(path))
    {
        UnaBlueprintWindow::OpenFile(path);
        return;
    }
    if (AssetRegistry::Classify(path) == AssetType::Niagara)
    {
        ShowNiagaraAsset(path);
        return;
    }
    if (GeometryNodeWindow::IsGraphFile(path))
    {
        GeometryNodeWindow::Open(path);
        return;
    }
    if (AssetRegistry::Classify(path) == AssetType::Material)
    {
        string error;
        OpenMaterialAsset(MaterialManager::Registry().Register(path, AssetType::Material, error));
        return;
    }
    if (IsTextureFile(path))
    {
        const string relative = MakeRelativeAssetPath(path);
        TextureManager::LoadTexture(relative.c_str());
        if (m_SelectedEntity != g_kINVALID_ENTITY && Registry::IsAlive(m_SelectedEntity))
        {
            MaterialSystem::SetTexture(m_SelectedEntity, relative.c_str());
        }
    }
}

void ImGuiManager::CopyAssetsToClipboard(bool cut)
{
    m_AssetClipboard = GetSelectedAssetPaths();
    m_AssetClipboardCut = cut && !m_AssetClipboard.empty();
    if (!m_AssetClipboard.empty())
    {
        AddLog("%s: %d 個の項目", cut ? "切り取り" : "コピー", static_cast<int>(m_AssetClipboard.size()));
    }
}

// ファイル / フォルダを destinationDirectory にコピーする。.meta はコピーしない（GUID の重複を防ぐ。新しい GUID
// が振られる）
bool ImGuiManager::CopyAssetPath(const filesystem::path& source, const filesystem::path& destinationDirectory,
                                 filesystem::path* outTarget)
{
    error_code ec;
    const filesystem::path from = CanonicalOf(source);
    const filesystem::path toDirectory = CanonicalOf(destinationDirectory);
    if (!filesystem::exists(from, ec) || !IsInsideAssetRoot(from))
    {
        AddLog("コピー中止（asset外または存在しない）: %s", PathToUtf8(source).c_str());
        return false;
    }
    if (!filesystem::is_directory(toDirectory, ec) ||
        !(toDirectory == CanonicalOf(m_AssetRoot) || IsInsideAssetRoot(toDirectory)))
    {
        AddLog("コピー中止（コピー先が不正）: %s", PathToUtf8(destinationDirectory).c_str());
        return false;
    }
    const bool isDirectory = filesystem::is_directory(from, ec);
    if (isDirectory && IsSameOrInside(toDirectory, from))
    {
        AddLog("フォルダを自分自身の中へはコピーできません: %s", PathToUtf8(from.filename()).c_str());
        return false;
    }
    // 同じ場所なら "名前 1"（Unity の複製と同じ）
    const filesystem::path target = isDirectory ? MakeUniqueAssetPath(toDirectory, from.filename(), {})
                                                : MakeUniqueAssetPath(toDirectory, from.stem(), from.extension());

    if (!isDirectory)
    {
        filesystem::copy_file(from, target, filesystem::copy_options::none, ec);
        // #8 付属ファイル（マテリアルグラフ）も複製する
        const filesystem::path graph(from.wstring() + L".graph.json");
        error_code graphError;
        if (!ec && filesystem::exists(graph, graphError))
        {
            filesystem::copy_file(graph, filesystem::path(target.wstring() + L".graph.json"),
                                  filesystem::copy_options::skip_existing, graphError);
        }
    }
    else
    {
        filesystem::create_directories(target, ec);
        for (auto iterator = filesystem::recursive_directory_iterator(from, ec);
             !ec && iterator != filesystem::recursive_directory_iterator(); iterator.increment(ec))
        {
            const filesystem::path relative = iterator->path().lexically_relative(from);
            const filesystem::path destination = target / relative;
            error_code itemError;
            if (iterator->is_directory(itemError))
            {
                filesystem::create_directories(destination, itemError);
                continue;
            }
            const auto extension = iterator->path().extension();
            if (extension == ".meta" || extension == ".tmp")
            {
                continue;
            }
            filesystem::copy_file(iterator->path(), destination, filesystem::copy_options::skip_existing, itemError);
            if (itemError)
            {
                AddLog("コピー失敗: %s (%s)", PathToUtf8(iterator->path()).c_str(), itemError.message().c_str());
            }
        }
    }
    if (ec)
    {
        AddLog("コピー失敗: %s (%s)", PathToUtf8(from).c_str(), ec.message().c_str());
        return false;
    }
    if (outTarget)
    {
        *outTarget = ToWorkingRelative(target);
    }
    return true;
}

void ImGuiManager::PasteAssetClipboard(const filesystem::path& destinationDirectory)
{
    if (m_AssetClipboard.empty())
    {
        return;
    }
    const vector<filesystem::path> sources = m_AssetClipboard;
    vector<filesystem::path> created;
    int failed = 0;
    for (const auto& item : sources)
    {
        if (m_AssetClipboardCut)
        {
            if (MoveAssetPath(item, destinationDirectory))
            {
                created.push_back(m_LastRelocatedAssetPath);
            }
            else
            {
                ++failed;
            }
        }
        else
        {
            filesystem::path target;
            if (CopyAssetPath(item, destinationDirectory, &target))
            {
                created.push_back(target);
            }
            else
            {
                ++failed;
            }
        }
    }
    if (m_AssetClipboardCut)
    {
        // 切り取りは一度貼り付けたら終わり（エクスプローラーと同じ）
        m_AssetClipboard.clear();
        m_AssetClipboardCut = false;
    }
    MaterialManager::Refresh(); // コピーしたマテリアルに新しい GUID を振る
    m_AssetBrowserRescan = true;
    if (!created.empty() && CanonicalOf(destinationDirectory) == CanonicalOf(m_CurrentAssetDirectory))
    {
        ClearAssetSelection();
        for (const auto& item : created)
        {
            AddAssetToSelection(item);
        }
        m_SelectedAssetPath = created.back();
        m_AssetSelectionAnchor = created.front();
    }
    AddLog("貼り付け: %d 個%s", static_cast<int>(created.size()), failed > 0 ? "（一部失敗。ログを確認）" : "");
}

void ImGuiManager::DuplicateSelectedAssets()
{
    const vector<filesystem::path> sources = GetSelectedAssetPaths();
    if (sources.empty())
    {
        return;
    }
    vector<filesystem::path> created;
    for (const auto& item : sources)
    {
        filesystem::path target;
        if (CopyAssetPath(item, item.parent_path(), &target))
        {
            created.push_back(target);
        }
    }
    MaterialManager::Refresh();
    m_AssetBrowserRescan = true;
    if (!created.empty())
    {
        ClearAssetSelection();
        for (const auto& item : created)
        {
            AddAssetToSelection(item);
        }
        m_SelectedAssetPath = created.back();
        m_AssetSelectionAnchor = created.front();
        AddLog("複製: %d 個", static_cast<int>(created.size()));
    }
}



void ImGuiManager::ShowNiagaraAsset(const filesystem::path& path)
{
    m_ShowNiagaraWindow = true;
    NiagaraWindow::Open(path);
}

void ImGuiManager::ShowUnaScriptAsset(const filesystem::path& path)
{
    // Unity と同じく外部 IDE で開く設定なら Visual Studio 2026 を使う。起動できなければ Code Space で開く
    if (EditorPreferences::Get().CodeEditor.OpenInVisualStudio && UnaCodeSpaceWindow::OpenInVisualStudio(path))
    {
        return;
    }
    m_ShowUnaCodeSpaceWindow = true;
    UnaCodeSpaceWindow::OpenFile(path);
}

void ImGuiManager::OpenEntityInUnaCodeSpace(EntityID entity)
{
    m_ShowUnaCodeSpaceWindow = true;
    UnaCodeSpaceWindow::OpenForEntity(entity);
}


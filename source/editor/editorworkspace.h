#pragma once
#include <functional>
#include <string>
#include <vector>
#include <unordered_map>
#include <cstdint>
#include <imgui.h>

// ウィンドウメニューの見出し。メニューはこの順に並ぶ（DrawWindowMenu）
namespace EditorWindowGroup
{
    inline constexpr const char* kScene = "シーン編集";
    inline constexpr const char* kAuthoring = "制作ツール";
    inline constexpr const char* kRendering = "レンダリング";
    inline constexpr const char* kSettings = "設定";
    inline constexpr const char* kDebug = "解析・デバッグ"; // 項目が多く使用頻度が低いのでサブメニューにする
} // namespace EditorWindowGroup

// Window IDs are persistence keys; labels can be translated without changing them.
struct EditorWindowDefinition
{
    std::string Id;
    std::string Label;
    std::string DockTitle;
    bool* Visible = nullptr;
    std::function<void()> Draw;
    std::string MenuGroup;   // EditorWindowGroup のいずれか。空なら「その他」に並ぶ
    std::string SearchAlias; // コマンド検索で英語名でも見つけられるようにする（例: "3D Viewport"）
};

class EditorWindowRegistry
{
  public:
    void RegisterWindow(EditorWindowDefinition definition);
    void UnregisterWindow(const std::string& id);
    void ShowWindow(const std::string& id);
    void ShowEditorType(const std::string& id);
    void HideWindow(const std::string& id);
    void DrawVisibleWindows();
    void DrawWindowMenu();
    void HandleContentBrowserShortcut(bool available);
    // Begin/End still follow ImGui's contract. Only the primary panel window uses this entry point.
    static bool BeginEditorWindow(const char* title, bool* open = nullptr, ImGuiWindowFlags flags = 0);
    // ドロワーの切り替えボタンを押したフレームは「外側クリックで閉じる」を行わない
    inline static bool s_DrawerToggleClicked = false;
    std::string AreaTitle(const EditorWindowDefinition& area) const;

    const std::unordered_map<std::string, std::string>& AreaTypes() const
    {
        return m_AreaTypes;
    }

    void RestoreAreaTypes(const std::unordered_map<std::string, std::string>& types);
    void ApplyPendingTypes();
    bool IsTypeVisible(const std::string& id) const;

    const std::vector<EditorWindowDefinition>& Windows() const
    {
        return m_Windows;
    }

    bool IsDrawingContentDrawer() const
    {
        return m_DrawingContentDrawer;
    }

    bool IsContentDrawerOpen() const
    {
        return m_ContentDrawerOpen;
    }

    // UE のドロワー：画面下からせり出す一時表示（Content Browser = Ctrl+Space / Output Log）
    //  同じドロワーを開いていれば閉じ、別のドロワーなら切り替える
    void ToggleDrawer(const std::string& id);
    bool IsDrawerOpen(const std::string& id) const
    {
        return m_ContentDrawerOpen && m_DrawerId == id;
    }

  private:
    std::vector<EditorWindowDefinition> m_Windows;
    std::unordered_map<std::string, std::string> m_AreaTypes;
    std::unordered_map<std::string, std::string> m_PendingTypes;
    const EditorWindowDefinition* m_DrawingArea = nullptr;
    bool m_ContentDrawerOpen = false;
    bool m_DrawingContentDrawer = false;
    bool m_FocusContentDrawer = false;
    std::string m_DrawerId = "assets"; // ドロワーに出すウィンドウ（assets / console）
};

class EditorWorkspaceManager
{
  public:
    static EditorWorkspaceManager& Get();

    EditorWindowRegistry& Registry()
    {
        return m_Registry;
    }

    void Initialize(bool persistent);

    size_t WorkspaceCount() const
    {
        return m_Workspaces.size();
    }

    const std::string& WorkspaceName(size_t index) const
    {
        static const std::string empty;
        return index < m_Workspaces.size() ? m_Workspaces[index].Name : empty;
    }

    size_t ActiveWorkspace() const
    {
        return m_Active;
    }

    void RequestSwitch(size_t index);
    // Apply queued changes before NewFrame, never while docking windows are being submitted.
    void BeginFrame();
    // Workspace タブ（Blender / UE 風）を現在のウィンドウ内に描く。reserveRight は右側に残す幅
    void DrawTabs(float reserveRight = 0.0f);
    // ツールバーの下（ドッキング領域の直上）に Workspace タブ専用のバーを作って描く
    void DrawTabBar();
    void DrawDockSpace();
    void RequestReset();
    void RequestMaximize(const std::string& area);
    bool IsAreaDrawn(const std::string& area) const;
    bool IsMaximized(const std::string& area) const;

    ImVec2 AreaWorkPosition() const
    {
        return m_AreaWorkPosition;
    }

    ImVec2 AreaWorkSize() const
    {
        return m_AreaWorkSize;
    }

    void AutoSave();
    void Shutdown();

    // ---- レイアウト（メニューバー右上のレイアウトボタン）
    //  プリセット（組み込み）とユーザーが保存したレイアウトを、アクティブなワークスペースに反映する。
    //  ユーザーのレイアウトはワークスペースをまたいで共有する（Save/editor_layouts.json）。
    //  キーは "preset:<id>" または "user:<名前>"
    struct LayoutEntry
    {
        std::string Key;
        std::string Name;
        bool BuiltIn = false;
    };
    std::vector<LayoutEntry> LayoutEntries() const;
    void RequestApplyLayout(const std::string& key);
    void RequestSaveLayoutAs(const std::string& name);
    // ボタンとドロップダウン。メニューバーの右側で、検索ボタンの左に置く
    void DrawLayoutButton();
    float LayoutButtonWidth() const;
    // ドロップダウンとウィンドウメニューで共通の中身
    void DrawLayoutMenuContents();

  private:
    struct Workspace
    {
        std::string Id;
        std::string Name;
        std::string Preset;
        // Layout が空のとき（初回 / リセット / プリセット適用）に組み立てるプリセットの id
        std::string LayoutPreset;
        // 最後に反映したレイアウトの表示名（ボタンに出す）
        std::string LayoutName;
        std::string Layout;
        std::string MaximizedArea;
        std::vector<std::string> VisibleWindows;
        std::unordered_map<std::string, std::string> AreaTypes;
        // 各ドックノードで最後に表示していたタブ（ウィンドウ名）。切り替えで戻ってきたときに復元する
        std::vector<std::string> SelectedTabs;
        // #15 ユーザーが保存したレイアウト（「保存したレイアウトに戻す」で復元。空 = 未保存）
        std::string SavedLayout;
        std::vector<std::string> SavedVisibleWindows;
        std::unordered_map<std::string, std::string> SavedAreaTypes;
    };
    enum class Action
    {
        None,
        Switch,
        Add,
        Duplicate,
        Delete,
        MoveLeft,
        MoveRight,
        Reset,
        Maximize,
        SaveLayout,
        RestoreSaved,
        ApplyLayout,
        SaveLayoutAs
    };
    struct UserLayout
    {
        std::string Name;
        std::string Layout;
        std::vector<std::string> VisibleWindows;
        std::unordered_map<std::string, std::string> AreaTypes;
        std::vector<std::string> SelectedTabs;
    };
    void ApplyLayoutAction(const std::string& key);
    void SaveLayoutAsAction(const std::string& name);
    void ResetWorkspaceLayout(Workspace& workspace, const std::string& presetId);
    UserLayout* FindUserLayout(const std::string& name);
    void LoadLayoutLibrary();
    void SaveLayoutLibrary();
    // レイアウト改訂（既定の配置を変えたとき）に、旧配置をライブラリへ退避してから新しい既定に置き換える
    void MigrateDefaultLayout();
    void AddMissingWorkspaces();
    std::string DisplayedLayoutName() const;
    void CaptureActive();
    void ApplyActive();
    void Save();
    bool Load();
    Workspace MakeWorkspace(const std::string& name, const std::string& preset);
    void Queue(Action action, const std::string& id);
    ImGuiID DockspaceId() const;
    uint64_t VisibilitySignature() const;
    // ドックノードごとの選択中タブ（ウィンドウ名）
    std::vector<std::string> CaptureSelectedTabs() const;
    // 選択タブの復元は、ドックスペースを提出する直前に行う。
    void BeginTabRestore(const std::vector<std::string>& names);
    void UpdateTabRestore();

    EditorWindowRegistry m_Registry;
    std::vector<Workspace> m_Workspaces;
    size_t m_Active = 0;
    unsigned m_NextId = 1;
    bool m_Initialized = false;
    bool m_Persistent = true;
    bool m_BuildLayout = false;
    double m_NextSave = 0;
    uint64_t m_LastVisibilitySignature = 0;
    bool m_ForceSave = true;
    Action m_Action = Action::None;
    std::string m_ActionId;
    std::string m_LastSaved;
    std::string m_SaveError;
    bool m_RestoreDockTabs = false;
    struct TabRestore
    {
        bool Active = false;
        std::vector<std::string> Names;                 // まだウィンドウが無い（後から出てくる）名前
        std::unordered_map<ImGuiID, ImGuiID> Desired;   // ドックノード → 選ぶタブ
        std::unordered_map<ImGuiID, int> TabCounts;     // 前フレームのタブ数（増えたら ImGui が右端を選ぶ）
        int StableFrames = 0;
        double StartTime = 0.0;
    } m_TabRestore;
    ImVec2 m_AreaWorkPosition{};
    ImVec2 m_AreaWorkSize{};
    char m_Rename[128]{};

    std::vector<UserLayout> m_UserLayouts;
    std::string m_LibraryLastSaved;
    std::string m_LibraryError;
    int m_LayoutRevision = 0;           // 読み込んだワークスペースの既定配置の改訂番号
    char m_NewLayoutName[64]{};
    char m_RenameLayoutBuffer[64]{};
    std::string m_RenamingLayout;       // 名前変更中のユーザーレイアウト（空 = なし）
};




#pragma once
// Geometry Node Editor。ImGui と source/geometrynodes だけに依存し、エンジンへの接続は Host の関数で受ける。
#include "../geometrynodes/graphevaluator.h"
#include <imgui.h>
#include <deque>
#include <set>

class GeometryNodeEditor
{
  public:
    // 使う側が渡す関数。どれも省略できる
    struct Host
    {
        std::function<void(const std::shared_ptr<const GeoNodes::EvalResult>&)> OnResult; // 新しい評価結果が出た
        std::function<void(GeoNodes::EvalSettings&)> PrepareSettings;                     // 評価前の設定（時刻・シーンの参照など）
        std::function<std::vector<std::string>()> Materials, Objects, Collections;
        std::function<void()> DrawToolbarExtra;                                          // ツールバー右側（対象オブジェクトの表示など）
        std::function<void(const std::string& name)> BakeToScene;                        // 結果を通常のオブジェクトとして配置する
    };

    GeometryNodeEditor();
    ~GeometryNodeEditor();
    GeometryNodeEditor(const GeometryNodeEditor&) = delete;
    GeometryNodeEditor& operator=(const GeometryNodeEditor&) = delete;

    void SetHost(Host host) { m_Host = std::move(host); }
    // 今のウィンドウの中身として描く。Begin / End は呼び出し側
    void Draw();
    // ウィンドウが閉じていても、評価結果の受け取りと再生を進める
    void Tick(float deltaTime);

    // ---- 文書
    void New();
    bool Open(const std::string& path, std::string& error);
    bool Save(const std::string& path, std::string& error);
    void SetDocument(GeoNodes::Document document, const std::string& path = {});
    const GeoNodes::Document& Document() const { return m_Document; }
    const std::string& Path() const { return m_Path; }
    uint64_t Revision() const { return m_Revision; }
    bool Dirty() const { return m_SavedRevision != m_Revision; }
    std::map<std::string, GeoNodes::SocketValue>& Parameters() { return m_Parameters; }
    const std::shared_ptr<const GeoNodes::EvalResult>& Result() const { return m_Result; }
    bool Evaluating() const { return m_Evaluator.Busy(); }
    void Reevaluate() { m_NeedsEvaluation = true; }

    // ---- 操作（コマンド検索・ショートカット・テストから呼ぶ）
    void Undo();
    void Redo();
    bool CanUndo() const { return m_History > 0; }
    bool CanRedo() const { return m_History + 1 < m_Snapshots.size(); }
    void DeleteSelected(bool reconnect);
    void Duplicate();
    void CopySelected();
    void PasteClipboard();
    void ToggleMute();
    void ToggleCollapse();
    void FrameSelection(); // フレームで囲む
    void GroupSelected();
    void UngroupSelected();
    void EnterGroup();
    void ExitGroup();
    void AutoLayout();
    void Focus(bool selectedOnly);
    void ViewSelected();   // 選択ノードを Viewer につなぐ
    void OpenAddMenu();
    bool HasViewer() const { return m_ViewerNode != 0; }

    // 表示する／しない（ホストが記憶する）
    bool ShowSidebar = true, ShowSpreadsheet = false, ShowMinimap = true, ShowTiming = true, SnapToGrid = false;
    bool Playing = false;
    double Time = 0;
    std::set<std::string> Favorites;
    std::deque<std::string> Recent;
    const std::set<int>& Selection() const { return m_Selection; }
    void Select(int node) { m_Selection = {node}, m_Active = node; }
    ImVec2 NodeScreenPosition(int node) const; // テスト用
    ImVec2 SocketScreenPosition(int node, const std::string& socket, bool output) const;

  private:
    struct SocketView
    {
        GeoNodes::SocketDecl Decl;
        bool Output = false, Linked = false, Field = false;
        float Y = 0; // ノード上端からの距離（キャンバス単位）
    };
    struct NodeView
    {
        std::vector<SocketView> Inputs, Outputs;
        float Width = 0, Height = 0, PropertyY = 0;
        ImU32 Color = 0;
        const GeoNodes::NodeDesc* Desc = nullptr;
    };
    struct SocketRef
    {
        int Node = 0;
        std::string Socket;
        bool Output = false;
        explicit operator bool() const { return Node != 0; }
    };
    enum class Mode
    {
        Idle, Pan, Box, Move, Link, Cut, ResizeFrame
    };

    GeoNodes::Graph& Graph();
    const GeoNodes::Graph& Graph() const;
    uint64_t Path64() const;
    void Commit(const char* label, bool evaluate = true); // 編集の確定（履歴に積む）
    void Touch(bool evaluate = true);                     // 途中の変更（履歴に積まない）
    void RebuildViews();
    void DrawToolbar();
    void DrawBreadcrumb();
    void DrawCanvas(ImVec2 size);
    void DrawFrameNode(ImDrawList* draw, const GeoNodes::NodeData& node);
    void DrawZone(ImDrawList* draw, const GeoNodes::NodeData& input);
    void DrawTooltip();
    ImVec4 NodeRect(const GeoNodes::NodeData& node, int depth = 0) const; // 左・上・右・下（キャンバス座標）
    ImVec4 NodesRect(const std::function<bool(const GeoNodes::NodeData&)>& filter) const;
    void MoveWithChildren(int node, std::map<int, GeoNodes::Float2>& start) const;
    void FinishMove();
    void FinishLink();
    void FinishCut();
    void DrawLinks(ImDrawList* draw);
    void DrawNode(ImDrawList* draw, GeoNodes::NodeData& node);
    void DrawSocketWidget(GeoNodes::NodeData& node, const GeoNodes::SocketDecl& decl, float width, bool compact);
    void DrawStaticWidget(ImDrawList* draw, ImVec2 min, ImVec2 max, const GeoNodes::NodeData& node, const GeoNodes::SocketDecl& decl) const;
    bool EditValue(const char* id, GeoNodes::SocketType type, GeoNodes::SocketValue& value, float lo, float hi, bool angle, const char* label);
    bool DrawPropertyWidget(GeoNodes::NodeData& node, const GeoNodes::PropertyDecl& decl, float width, bool compact);
    void DrawMinimap(ImDrawList* draw);
    void DrawAddPopup();
    void DrawContextMenu();
    void DrawSidebar(float height);
    void DrawNodePanel(GeoNodes::NodeData& node);
    void DrawGraphPanel();
    void DrawInterfaceList(const char* id, std::vector<GeoNodes::InterfaceSocket>& list, bool values);
    void DrawSpreadsheet(float height);
    void DrawStatus();
    void HandleCanvasInput();
    void HandleShortcuts();
    SocketRef SocketAt(ImVec2 screen, bool snap) const;
    int NodeAt(ImVec2 screen) const;
    int LinkAt(ImVec2 screen) const;
    int AddNode(const std::string& type, ImVec2 canvas);
    void ConnectNew(int node);      // 線を空白に落として追加したとき、その線をつなぐ
    void InsertOnLink(int node, int link);
    void LinkViewerGeometry(int source, int viewer);
    void PushRecent(const std::string& type);
    void Submit();
    ImVec2 ToScreen(GeoNodes::Float2 p) const { return ImVec2(m_Origin.x + (p.x + m_Pan.x) * m_Zoom, m_Origin.y + (p.y + m_Pan.y) * m_Zoom); }
    GeoNodes::Float2 ToCanvas(ImVec2 p) const { return {(p.x - m_Origin.x) / m_Zoom - m_Pan.x, (p.y - m_Origin.y) / m_Zoom - m_Pan.y}; }
    ImVec2 SocketPosition(int node, const std::string& socket, bool output) const;
    void DrawSocketShape(ImDrawList* draw, ImVec2 p, float r, const SocketView& s, bool highlight) const;
    void DrawCurve(ImDrawList* draw, ImVec2 a, ImVec2 b, ImU32 color, float thickness, bool dashed) const;
    void Notify(const std::string& text, bool error = false);

    Host m_Host;
    GeoNodes::Document m_Document;
    std::string m_Path;
    std::map<std::string, GeoNodes::SocketValue> m_Parameters;
    std::vector<std::pair<std::string, int>> m_Trail; // 入っているグループ（グラフ id と、親でのノード id）
    std::string m_GraphId = "main";

    struct Snapshot
    {
        std::shared_ptr<const GeoNodes::Document> Doc;
        std::string Label;
        uint64_t Revision = 0;
    };
    std::vector<Snapshot> m_Snapshots;
    size_t m_History = 0;
    uint64_t m_Revision = 1, m_NextRevision = 2, m_SavedRevision = 1, m_ViewRevision = 0;

    std::unordered_map<int, NodeView> m_Views;
    std::set<int> m_Selection;
    int m_Active = 0;
    int m_ViewerNode = 0, m_HotNode = 0, m_InsertLink = 0;
    uint64_t m_ViewerPath = 0;
    std::string m_ViewerGraph;

    ImVec2 m_Origin, m_CanvasMin, m_CanvasMax, m_Pan{60, 60};
    float m_Zoom = 1;
    Mode m_Mode = Mode::Idle;
    ImVec2 m_DragStart, m_AddPosition;
    GeoNodes::Float2 m_BoxStart;
    std::map<int, GeoNodes::Float2> m_MoveStart;
    bool m_Moved = false, m_FocusRequested = false, m_FocusSelected = false;
    SocketRef m_LinkFrom, m_HoverSocket;
    int m_DetachedLink = 0; // 既存の線をつまんで外したとき
    std::vector<ImVec2> m_CutPath;
    std::set<int> m_BoxBase;
    bool m_OpenAdd = false, m_AddHasLink = false, m_CanvasHovered = false;
    SocketRef m_AddLink;
    char m_AddSearch[96]{}, m_SheetFilter[64]{};
    int m_AddIndex = 0, m_ContextNode = 0, m_ContextLink = 0, m_SidebarTab = 0;
    bool m_EditedDuringItem = false;
    GeoNodes::Graph m_Clipboard;
    ImVec2 m_ClipboardOrigin;

    GeoNodes::AsyncEvaluator m_Evaluator;
    std::shared_ptr<const GeoNodes::EvalResult> m_Result;
    bool m_NeedsEvaluation = true, m_TimeDependent = false;
    int m_SheetSource = 0, m_SheetTable = 0;

    std::string m_Notice;
    bool m_NoticeError = false;
    double m_NoticeUntil = 0;
};

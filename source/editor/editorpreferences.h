#pragma once
// ============================================================================
// エディター設定（テーマ / フォント / UI スケール / 表示オプション / スナップ）
//  ・Unreal Engine 5 / Blender / Unity 風のテーマプリセットとアクセントカラー
//  ・Save/editor_preferences.cfg（key=value のテキスト）に保存
//  ・スタイル変更は ApplyPending() で NewFrame の前にまとめて反映する
// ============================================================================
#include <imgui.h>
#include <string>
#include <vector>

namespace EditorPreferences
{
    enum class ThemePreset : int
    {
        Unreal = 0,
        Blender,
        Unity,
        Midnight,
        Light,    // #14 ライトテーマ
        Original, // このエディター独自：ニュートラルな暗いグレー + 琥珀色の単色アクセント（既定）
        Count
    };

    // #2 ビューポートの表示モード（Lit 以外は G-Buffer をそのまま表示する）
    enum class ViewMode : int
    {
        Lit = 0,
        Unlit,    // ベースカラー
        Normal,
        Depth,
        Material, // メタリック / ラフネス / フレネル
        Emission,
        AO,
        Velocity,
        Count
    };

    // #8 コンテンツブラウザの種類フィルター
    enum class AssetFilter : int
    {
        All = 0,
        Folder,
        Material,
        Texture,
        Mesh,
        Scene,
        Other,
        Count
    };

    enum class FontChoice : int
    {
        Auto = 0, // Yu Gothic → Meiryo → MS Gothic
        YuGothic,
        Meiryo,
        MsGothic,
        Count
    };

    // UNA Code Space（スクリプトエディター）のコード表示に使うフォント。
    // 日本語を含まない欧文フォントには日本語フォントを結合して読み込む。
    enum class CodeFontChoice : int
    {
        EditorFont = 0, // エディター UI と同じフォント
        Consolas,
        CascadiaMono,
        BizUdGothic,
        MsGothic,
        Count
    };

    // コードエディターの表示設定（文字色 / 背景色 / シンタックスハイライトの色 / フォント）
    struct CodeEditorSettings
    {
        CodeFontChoice Font = CodeFontChoice::EditorFont;
        float FontSize = 16.0f;
        bool SyntaxHighlight = true; // オフにすると全文を Text の色で表示する
        // .una をダブルクリックしたとき、UNA Code Space ではなく Visual Studio 2026 で開く
        // （Visual Studio が見つからなければ UNA Code Space で開く）
        bool OpenInVisualStudio = true;
        bool AutoPairs = true;    // 括弧の補完と、改行したときの字下げ
        bool IndentGuides = true; // 字下げの縦線

        ImVec4 Text{1.0f, 1.0f, 1.0f, 1.0f}; // 通常の文字（識別子・記号）
        ImVec4 Background{0.086f, 0.094f, 0.114f, 1.0f};
        ImVec4 LineNumber{0.431f, 0.463f, 0.525f, 1.0f};
        ImVec4 CurrentLineNumber{0.843f, 0.882f, 0.961f, 1.0f};

        ImVec4 Keyword{0.337f, 0.612f, 0.839f, 1.0f};     // class / void / float など
        ImVec4 ControlFlow{0.847f, 0.627f, 0.875f, 1.0f}; // if / for / return など
        ImVec4 Type{0.306f, 0.788f, 0.690f, 1.0f};        // float3 / Input などの型・名前空間
        ImVec4 Function{0.863f, 0.863f, 0.667f, 1.0f};    // 関数呼び出し
        ImVec4 Member{0.612f, 0.863f, 0.996f, 1.0f};      // .メンバー / self
        ImVec4 Number{0.710f, 0.808f, 0.659f, 1.0f};
        ImVec4 String{0.839f, 0.616f, 0.522f, 1.0f};
        ImVec4 Comment{0.416f, 0.600f, 0.333f, 1.0f};
        ImVec4 Attribute{0.863f, 0.745f, 0.431f, 1.0f};   // @editable など
    };

    // コライダーのギズモをどのオブジェクトに描くか
    enum class ColliderGizmoMode : int
    {
        Off = 0,      // 描かない
        Selected = 1, // 選択中のオブジェクトだけ（Unity の既定と同じ）
        All = 2,      // すべて（選択中は濃く描く）
        Count
    };

    // シーンビューのギズモ（Unity の Gizmos に当たる表示）
    struct GizmoSettings
    {
        bool Enabled = true; // ギズモ全体の表示（オフにするとコライダーも接触点も描かない）
        ColliderGizmoMode Colliders = ColliderGizmoMode::All;
        ImVec4 ColliderColor{0.569f, 0.957f, 0.545f, 1.0f}; // Unity のコライダーと同じ緑
        ImVec4 TriggerColor{0.420f, 0.800f, 1.000f, 1.0f};  // Is Trigger のコライダー
        ImVec4 ContactColor{1.000f, 0.420f, 0.250f, 1.0f};  // 再生中の接触点と法線
        float LineThickness = 1.5f;     // px（UI 倍率を掛ける）
        float UnselectedOpacity = 0.45f; // 「すべて」のとき、選択していないコライダーの不透明度
        bool ShowContacts = true;       // 再生中、接触している点と法線を描く
        bool ShowInPlayMode = true;     // 再生中も描く
        bool ShowInGameView = false;    // ゲームビュー（エディター表示を隠す）でも描く
    };

    // 表示する設定の細かさ。隠した項目の値は変わらず、検索（F3）からはいつでも開ける
    enum class DetailLevel : int
    {
        Basic = 0, // 普段の制作で使うものだけ
        Advanced,  // 品質・性能の調整も含める（既定）
        Debug,     // 計測・検証用もすべて
        Count
    };

    struct SnapSettings
    {
        bool Translate = false;
        bool Rotate = false;
        bool Scale = false;
        float TranslateStep = 0.5f; // m
        float RotateStep = 15.0f;   // 度
        float ScaleStep = 0.1f;
    };

    struct Settings
    {
        ThemePreset Theme = ThemePreset::Original;
        bool CustomAccent = false;
        ImVec4 Accent{0.000f, 0.439f, 0.878f, 1.0f};
        float UiScale = 1.0f;
        float Rounding = 3.0f;
        bool Compact = true; // UE 並みの情報密度（既定で余白を詰める）
        FontChoice Font = FontChoice::Auto;
        float FontSize = 16.0f;

        bool ShowToolbar = true;
        bool ShowStatusBar = true;
        bool ShowAreaHeaders = false; // #1 既定はオフ（タブの右クリックで切り替え / 最大化）
        bool ShowToasts = true;
        bool ToastOnSuccess = true;
        bool ShowNavigationGizmo = true;
        bool ShowViewportStats = false; // #4 既定はオフ（FPS / GPU / 品質 / 解像度はステータスバーに表示）
        bool ShowOutlinerTypeColumn = true;
        bool ShowViewportAxis = true;     // #3 左下の XYZ 軸
        bool ShowViewportSpeed = true;    // #3 カメラ速度ボタン
        ViewMode ViewportViewMode = ViewMode::Lit; // #2
        float EditorCameraSpeed = 1.0f;   // #3 フライ速度の倍率（右ドラッグ + ホイールでも変更）

        // ---- コンテンツブラウザ（#7〜#9）
        bool AssetFolderTree = true;
        float AssetTreeWidth = 200.0f;
        bool AssetListView = false;
        AssetFilter AssetTypeFilter = AssetFilter::All;
        bool AssetHideCompanions = true; // .graph.json などの付属ファイルを隠す
        std::string AssetFavorites;      // '|' 区切り（asset からの相対パス）
        std::string AssetRecent;         // '|' 区切り、新しい順

        int UndoLimit = 30;
        DetailLevel Detail = DetailLevel::Advanced;
        SnapSettings Snap;
        CodeEditorSettings CodeEditor;
        GizmoSettings Gizmos;
    };

    Settings& Get();
    const char* ThemeName(ThemePreset preset);
    const char* ViewModeName(ViewMode mode);
    const char* AssetFilterName(AssetFilter filter);
    // '|' 区切りリストの操作（お気に入り / 最近使ったもの）
    std::vector<std::string> SplitList(const std::string& list);
    std::string JoinList(const std::vector<std::string>& items);
    const char* FontName(FontChoice font);
    const char* CodeFontName(CodeFontChoice font);
    // コードエディター用のフォント。未読み込み（ファイルが無いなど）のときは nullptr（現在のフォントを使う）
    ImFont* CodeEditorFont();

    // Init（バックエンド初期化前）に一度だけ呼ぶ
    void Load();
    void LoadFonts();
    // 変更を予約し、次の ApplyPending（NewFrame 前）でスタイルを再構築する
    void MarkStyleDirty();
    void ApplyPending();
    void ApplyNow();
    // 2 秒ごと程度で呼ぶ。内容が変わったときだけ書き込む
    void SaveIfChanged();
    void Save();

    // セマンティックカラー
    ImVec4 Accent();
    ImU32 AccentU32(float alpha = 1.0f);
    ImVec4 AccentHovered();
    ImVec4 AccentActive();
    ImVec4 TextColor();
    ImVec4 TextDim();
    ImVec4 PanelDark();
    ImVec4 Success();
    ImVec4 Warning();
    ImVec4 Error();
    ImU32 AxisColor(int axis, float alpha = 1.0f); // 0:X(赤) 1:Y(緑) 2:Z(青)
    // #14 これまで各所に直書きしていた色をここに集約
    bool IsLightTheme();
    ImVec4 OverlayBg();      // ビューポート上に重ねる UI の背景（半透明）
    ImVec4 OverlayText();
    ImVec4 Selection();      // 選択中の強調色
    ImVec4 PrefabColor();
    ImVec4 Favorite();

    // ---- テーマを適用した共通部品（色・寸法をここに集約し、各パネルに直書きしない）
    // セクション見出し：選択色（アクセント）と区別するため、ニュートラルな帯で描く。
    // 引数と戻り値は ImGui::CollapsingHeader と同じ。
    bool SectionHeader(const char* label, ImGuiTreeNodeFlags flags = 0);
    bool SectionHeader(const char* label, bool* visible, ImGuiTreeNodeFlags flags = 0);
    // この細かさより詳しい設定なら、見出しごと出さない。隠した数は EndSettings が末尾に案内する
    bool SectionHeader(const char* label, DetailLevel level, ImGuiTreeNodeFlags flags = 0);
    const char* DetailLevelName(DetailLevel level);
    void DrawDetailLevelControl(); // 「基本 / 詳細 / デバッグ」の切り替え
    // 細かさで項目を隠すパネルの先頭と末尾で呼ぶ。隠した見出しがあれば、件数と表示するボタンを末尾に出す
    void BeginSettings();
    void EndSettings();
    // 「ラベル | 値」の行で、ラベル列に使う幅。行の残り幅から決める
    float PropertyLabelWidth(float availableWidth);

    // 設定ウィンドウの中身（BeginEditorWindow の内側から呼ぶ）
    void DrawPreferencesContent();
    // コードエディターの表示設定（設定ウィンドウと UNA Code Space のポップアップで共用）
    void DrawCodeEditorSettingsContent();
    // ギズモの表示設定（設定ウィンドウの「ギズモ」タブ）
    void DrawGizmoSettingsContent();
    const char* ColliderGizmoModeName(ColliderGizmoMode mode);
} // namespace EditorPreferences


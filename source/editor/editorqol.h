#pragma once
// ============================================================================
// EditorQol：このエディター独自の作業効率化（QOL）
//  ・選択履歴：戻る / 進む（マウスのサイドボタン / Alt+← →）
//  ・ブックマーク：Ctrl+0〜9 で視点と選択を記録、0〜9 で呼び出し（シーンごとに保存）
//  ・プロパティの共通層（EditorProps）：Details の数値 / チェック / 色の各項目に
//      - 既定値から変えた項目の印（左端の点。クリックで既定値に戻す）
//      - 右クリック：既定値に戻す / ピン留め
//      - 複数選択時：同じコンポーネントを持つ選択中のすべてへ同じ値を適用（UE の複数選択編集）
//  ・ピン留め：よく触る項目を Details の先頭とビューポート右下の小パネルに固定（Editor 設定と別ファイルに保存）
//  ・変更点：保存時点から変えたオブジェクト / コンポーネントの一覧と、保存時の状態へ戻す操作
//  ・PIE の変更保持（UE の Keep Simulation Changes）：K / 右クリックで指定したオブジェクトは停止後も残す
// ============================================================================
#include <imgui.h>
#include <cstdint>
#include <string>
#include <vector>
#include "ecs.h"

class EditorQol
{
  public:
    EditorQol() = delete;

    enum class PropertyKind : int
    {
        DragFloat = 0,
        SliderFloat,
        DragInt,
        SliderInt,
        Checkbox,
        Color3,
        Color4,
        SliderAngle,
    };

    static void Initialize();
    // 毎フレーム（ウィンドウ描画とピッキングの後）
    static void Update();
    static void HandleShortcuts();
    // シーンを開いた / 新規作成したとき（選択履歴を捨て、ブックマークを読み直す）
    static void OnSceneChanged();

    // ---- 選択履歴
    static bool CanGoBack();
    static bool CanGoForward();
    static void GoBack();
    static void GoForward();
    static void DrawSelectionHistoryButtons();

    // ---- ブックマーク（0〜9）
    static void SetBookmark(int slot);
    static void JumpToBookmark(int slot);
    static bool HasBookmark(int slot);
    static void DrawBookmarkMenuItems();

    // ---- PIE の変更保持
    static void ToggleKeepOnStop(EntityID entity);
    static void KeepSelectionOnStop();
    static bool IsKeptOnStop(EntityID entity);
    static size_t KeptOnStopCount();

    // ---- Details のプロパティ層
    static void BeginDetails(EntityID primary);
    static void EndDetails();
    static bool IsMultiEditing();
    // EditorProps の各関数がウィジェットの直後に呼ぶ。既定値に戻した / 値を変えたなら true
    static bool AfterProperty(PropertyKind kind, void* data, int components, const char* label, float speed,
                              float minValue, float maxValue, const char* format, int flags, bool changed);
    static void DrawPinnedSection(EntityID entity);
    // 戻り値：マウスがパネル上にある（シーンのピッキング / カメラ操作を止める）
    static bool DrawViewportPinnedPanel(ImVec2 imagePos, ImVec2 imageSize);
    static bool& ShowViewportPins();

    // ---- 変更点の可視化
    static void DrawDetailsChangeSummary(EntityID entity);
    static void DrawChangesWindow();
    inline static bool s_ShowChangesWindow = false;

  private:
    static int DrawPinnedWidgets(EntityID entity, const char* scope);
    static void ApplyHistorySelection(const std::vector<EntityID>& selection);
    static std::string SceneKey();
    static void SaveBookmarks();
    static void LoadBookmarks();
    static bool CanUseViewportKeys();
    static void PlayRestoreHook(bool after);
};

// Details で使う ImGui ウィジェットの置き換え（引数と既定値は ImGui と同じ）
//  行頭に置いたものは「ラベル | 値」の 2 列で描く（ラベル列の幅は全行でそろう）。
//  SameLine の後ろや表のセルの中では、従来どおり値の右にラベルを描く。
namespace EditorProps
{
    // 任意の ImGui ウィジェットを Details と同じ「ラベル | 値」の行に置く。
    // 戻り値をそのままウィジェットのラベル引数に渡す（例: ImGui::Combo(EditorProps::RowLabel("種類").c_str(), ...)）
    std::string RowLabel(const char* label);
    bool DragFloat(const char* label, float* v, float speed = 1.0f, float minValue = 0.0f, float maxValue = 0.0f,
                   const char* format = "%.3f", ImGuiSliderFlags flags = 0);
    bool DragFloat2(const char* label, float v[2], float speed = 1.0f, float minValue = 0.0f, float maxValue = 0.0f,
                    const char* format = "%.3f", ImGuiSliderFlags flags = 0);
    bool DragFloat3(const char* label, float v[3], float speed = 1.0f, float minValue = 0.0f, float maxValue = 0.0f,
                    const char* format = "%.3f", ImGuiSliderFlags flags = 0);
    bool DragFloat4(const char* label, float v[4], float speed = 1.0f, float minValue = 0.0f, float maxValue = 0.0f,
                    const char* format = "%.3f", ImGuiSliderFlags flags = 0);
    bool SliderFloat(const char* label, float* v, float minValue, float maxValue, const char* format = "%.3f",
                     ImGuiSliderFlags flags = 0);
    bool SliderFloat2(const char* label, float v[2], float minValue, float maxValue, const char* format = "%.3f",
                      ImGuiSliderFlags flags = 0);
    bool SliderFloat3(const char* label, float v[3], float minValue, float maxValue, const char* format = "%.3f",
                      ImGuiSliderFlags flags = 0);
    bool DragInt(const char* label, int* v, float speed = 1.0f, int minValue = 0, int maxValue = 0,
                 const char* format = "%d", ImGuiSliderFlags flags = 0);
    bool SliderInt(const char* label, int* v, int minValue, int maxValue, const char* format = "%d",
                   ImGuiSliderFlags flags = 0);
    bool Checkbox(const char* label, bool* v);
    bool ColorEdit3(const char* label, float color[3], ImGuiColorEditFlags flags = 0);
    bool ColorEdit4(const char* label, float color[4], ImGuiColorEditFlags flags = 0);
    bool SliderAngle(const char* label, float* radians, float minDegrees = -360.0f, float maxDegrees = +360.0f,
                     const char* format = "%.0f deg", ImGuiSliderFlags flags = 0);
} // namespace EditorProps

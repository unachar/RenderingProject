#include "pch.h"
#include "editorshell.h"
#include "editorpreferences.h"
#include "editormenus.h"
#include "imguimanager.h"
#include "editorworkspace.h"
#include "editorscenenavigation.h"
#include "projectmanager.h"
#include "materialmanager.h"
#include "world.h"
#include "camera.h"
#include "sun.h"
#include "light.h"
#include "graphicsdevice.h"
#include "gpumemorybudget.h"
#include "performancegovernor.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "editoricons.h"
#include "editorvisibility.h"
#include "editorqol.h"
#include "backgroundtasks.h"
#include "assetthumbnailmanager.h"
#include "editorsearch.h"
#include <unordered_map>
#include <fstream>
#include <filesystem>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <vector>

namespace
{
    using Prefs = EditorPreferences::Settings;

    // ------------------------------------------------------------------ 通知トースト
    struct Toast
    {
        std::string Text;
        EditorShell::LogLevel Level = EditorShell::LogLevel::Info;
        double Start = -1.0; // 描画スレッドで初めて表示したときに設定する
    };

    std::mutex g_ToastMutex;
    std::deque<Toast> g_PendingToasts;
    std::deque<Toast> g_ActiveToasts;

    // ------------------------------------------------------------------ コマンド検索
    struct PaletteCommand
    {
        std::string Category;
        std::string Label;
        std::string Shortcut;
        std::string DefaultShortcut; // #16 既定のショートカット（ユーザー割り当て前）
        std::string SearchKey; // 小文字化した検索対象
        std::function<void()> Run;
        bool Enabled = true;
        std::string LabelKey; // 小文字化した Label
        bool Content = false; // オブジェクト・アセット。検索語を入れたときだけ候補に出す
    };

    struct PaletteState
    {
        bool Open = false;
        bool JustOpened = false;
        bool ScrollToSelected = false;
        char Query[128]{};
        std::string LastQuery = "\x01";
        int Selected = 0;
        std::vector<PaletteCommand> Commands;
        std::vector<int> Filtered;
        std::vector<std::string> Recent;
    };

    // アセットの一覧。フォルダーの走査は別スレッドで行い、終わったものから候補に加える
    struct AssetIndex
    {
        std::future<std::vector<std::filesystem::path>> Worker;
        std::vector<std::filesystem::path> Paths;
        double ScannedAt = -1.0;

        void Request()
        {
            if (Worker.valid() || (ScannedAt >= 0.0 && ImGui::GetTime() - ScannedAt < 30.0))
            {
                return;
            }
            Worker = std::async(std::launch::async, [] {
                std::vector<std::filesystem::path> found;
                std::error_code error;
                std::filesystem::recursive_directory_iterator it("asset", std::filesystem::directory_options::skip_permission_denied, error);
                for (const std::filesystem::recursive_directory_iterator end; !error && it != end; it.increment(error))
                {
                    std::error_code status;
                    if (it->is_regular_file(status) && found.size() < 50000)
                    {
                        found.push_back(it->path());
                    }
                }
                return found;
            });
        }
        bool Poll()
        {
            if (!Worker.valid() || Worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return false;
            }
            Paths = Worker.get();
            ScannedAt = ImGui::GetTime();
            return true;
        }
    };

    constexpr const char* kObjectCategory = "オブジェクト";
    constexpr const char* kAssetCategory = "アセット";
    PaletteState g_Palette;
    AssetIndex g_AssetIndex;
    std::function<void()> g_DeferredCommand;

    // ------------------------------------------------------------------ その他の状態
    bool g_ShowShortcuts = false;

    // ------------------------------------------------------------------ #16 キー割り当て
    //  キー：「カテゴリ/コマンド名」、値：「Ctrl+Shift+K」の形の文字列。Save/editor_keymap.cfg に保存
    //  既定のショートカット（コードに書かれたもの）はそのまま有効。ユーザー割り当ては追加で効く
    std::unordered_map<std::string, std::string> g_UserKeys;
    bool g_KeymapLoaded = false;
    std::string g_CapturingCommand; // 割り当て待ちのコマンド（空 = 待っていない）
    constexpr const char* kKeymapPath = "Save/editor_keymap.cfg";

    void LoadKeymapOnce()
    {
        if (g_KeymapLoaded)
        {
            return;
        }
        g_KeymapLoaded = true;
        std::ifstream input(kKeymapPath);
        std::string line;
        while (std::getline(input, line))
        {
            const auto separator = line.rfind('=');
            if (separator == std::string::npos || separator == 0 || separator + 1 >= line.size())
            {
                continue;
            }
            g_UserKeys[line.substr(0, separator)] = line.substr(separator + 1);
        }
    }

    void SaveKeymap()
    {
        std::error_code error;
        std::filesystem::create_directories("Save", error);
        std::ofstream output(kKeymapPath, std::ios::trunc);
        for (const auto& [command, chord] : g_UserKeys)
        {
            output << command << "=" << chord << "\n";
        }
    }

    bool IsModifierKey(ImGuiKey key)
    {
        return key == ImGuiKey_LeftCtrl || key == ImGuiKey_RightCtrl || key == ImGuiKey_LeftShift ||
               key == ImGuiKey_RightShift || key == ImGuiKey_LeftAlt || key == ImGuiKey_RightAlt ||
               key == ImGuiKey_LeftSuper || key == ImGuiKey_RightSuper || key == ImGuiKey_ReservedForModCtrl ||
               key == ImGuiKey_ReservedForModShift || key == ImGuiKey_ReservedForModAlt ||
               key == ImGuiKey_ReservedForModSuper;
    }

    // このフレームに押されたキーの組み合わせ（修飾キーだけ / マウスは除く）。無ければ空
    std::string PressedChord()
    {
        const ImGuiIO& io = ImGui::GetIO();
        for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_NamedKey_END; ++key)
        {
            const auto named = static_cast<ImGuiKey>(key);
            if (IsModifierKey(named) || (named >= ImGuiKey_MouseLeft && named <= ImGuiKey_MouseWheelY) ||
                !ImGui::IsKeyPressed(named, false))
            {
                continue;
            }
            std::string chord;
            if (io.KeyCtrl)
                chord += "Ctrl+";
            if (io.KeyShift)
                chord += "Shift+";
            if (io.KeyAlt)
                chord += "Alt+";
            return chord + ImGui::GetKeyName(named);
        }
        return {};
    }
    bool g_OpenViewportAddMenu = false;

    struct PieState
    {
        bool Open = false;
        bool Sticky = false;
        ImVec2 Center{};
        double OpenTime = 0.0;
        int Hovered = -1;
    };

    PieState g_Pie;

    struct ViewAnimation
    {
        bool Active = false;
        float Time = 0.0f;
        float FromPitch = 0.0f;
        float FromYaw = 0.0f;
        float ToPitch = 0.0f;
        float ToYaw = 0.0f;
        XMFLOAT3 Pivot{};
        float Distance = 10.0f;
    };

    ViewAnimation g_ViewAnimation;
    int g_NavPressedAxis = -1;
    float g_SnapValues[3]{};

    struct PrimitiveDescriptor
    {
        const char* Label;
        const char* Name;
        ObjectType Type;
        bool Is3D;
    };

    const PrimitiveDescriptor kPrimitives[] = {
        {"球", "Sphere", ObjectType::SPHERE, true},
        {"キューブ", "Cube", ObjectType::CUBE, true},
        {"カプセル", "Capsule", ObjectType::CAPSULE, true},
        {"円柱", "Cylinder", ObjectType::CYLINDER, true},
        {"円錐", "Cone", ObjectType::CONE, true},
        {"三角錐", "Tetrahedron", ObjectType::TETRAHEDRON, true},
        {"三角柱", "Triangular Prism", ObjectType::TRIANGULAR_PRISM, true},
        {"平面", "Plane", ObjectType::PLANE, true},
        {"円", "Circle", ObjectType::CIRCLE, false},
        {"四角", "Square", ObjectType::QUAD, false},
        {"三角", "Triangle", ObjectType::TRIANGLE, false},
    };

    struct LightDescriptor
    {
        const char* Label;
        LightType Type;
    };

    const LightDescriptor kLights[] = {
        {"Directional", LightType::Directional}, {"Point", LightType::Point},
        {"Spot", LightType::Spot},               {"Rect Area", LightType::Rect},
        {"Capsule", LightType::Capsule},         {"Volume", LightType::Volume},
    };

    float Scale()
    {
        return EditorPreferences::Get().UiScale;
    }

    ImVec4 WithAlpha(ImVec4 color, float alpha)
    {
        color.w = alpha;
        return color;
    }

    std::string ToLowerAscii(const char* text)
    {
        std::string result = text ? text : "";
        for (char& c : result)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return result;
    }

    bool ContainsAnyCaseInsensitive(const std::string& lowered, std::initializer_list<const char*> needles)
    {
        for (const char* needle : needles)
        {
            if (lowered.find(needle) != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }

    // アクセント色で強調するトグルボタン
    bool ToggleButton(const char* label, bool active, const char* tooltip = nullptr, ImVec2 size = ImVec2(0, 0))
    {
        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorPreferences::Accent());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorPreferences::AccentHovered());
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorPreferences::AccentActive());
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        }
        const bool pressed = ImGui::Button(label, size);
        if (active)
        {
            ImGui::PopStyleColor(4);
        }
        if (tooltip && tooltip[0] != '\0')
        {
            ImGui::SetItemTooltip("%s", tooltip);
        }
        return pressed;
    }

    void VerticalSeparator()
    {
        ImGui::SameLine();
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetFrameHeight();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(position.x + 2.0f, position.y + 3.0f),
                                            ImVec2(position.x + 2.0f, position.y + height - 3.0f),
                                            ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
        ImGui::Dummy(ImVec2(5.0f, height));
        ImGui::SameLine();
    }

    // 同じ行に置けなければ改行する（狭いパネルでも崩れないヘッダー用）
    void SameLineIfFits(float width)
    {
        ImGui::SameLine();
        if (ImGui::GetContentRegionAvail().x < width)
        {
            ImGui::NewLine();
        }
    }

    bool SnapControl(const char* id, const char* icon, bool& enabled, float& value, const float* steps, int count,
                     const char* format, const char* tooltip)
    {
        ImGui::PushID(id);
        bool changed = false;
        if (ToggleButton(icon, enabled, tooltip))
        {
            enabled = !enabled;
            changed = true;
        }
        ImGui::SameLine(0.0f, 1.0f);
        char preview[32];
        snprintf(preview, sizeof(preview), format, value);
        ImGui::SetNextItemWidth(ImGui::CalcTextSize(preview).x + ImGui::GetFrameHeight() + 10.0f * Scale());
        // スナップがオフのときは刻み幅を薄く出す（値が効いていないことを見た目で分かるように）
        if (!enabled)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextDim());
        }
        const bool comboOpen = ImGui::BeginCombo("##Step", preview, ImGuiComboFlags_HeightLarge);
        if (!enabled)
        {
            ImGui::PopStyleColor();
        }
        if (!comboOpen)
        {
            // 開いている間は直前のアイテムがポップアップ側になるので、閉じているときだけ出す
            ImGui::SetItemTooltip(enabled ? "刻み幅" : "刻み幅（スナップはオフ。選ぶとオンになります）");
        }
        else
        {
            for (int i = 0; i < count; ++i)
            {
                char item[32];
                snprintf(item, sizeof(item), format, steps[i]);
                if (ImGui::Selectable(item, fabsf(steps[i] - value) < 1e-5f))
                {
                    value = steps[i];
                    enabled = true;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
        return changed;
    }

    const float kTranslateSteps[] = {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f};
    const float kRotateSteps[] = {1.0f, 5.0f, 10.0f, 15.0f, 22.5f, 30.0f, 45.0f, 90.0f};
    const float kScaleSteps[] = {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};

    // ------------------------------------------------------------------ カメラ視点
    bool EditorCamera(EntityID& entity)
    {
        return EditorSceneNavigation::GetEditorCamera(entity);
    }

    void OrbitEditorCamera(float deltaYaw, float deltaPitch)
    {
        EntityID cameraEntity;
        if (!EditorCamera(cameraEntity))
        {
            return;
        }
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        const float distance = (std::max)(EditorSceneNavigation::PivotDistance(), 0.5f);
        const XMVECTOR eye = XMLoadFloat3(&transform.Position);
        const XMVECTOR pivot = XMVectorAdd(eye, XMVectorScale(EditorSceneNavigation::ForwardOf(transform), distance));
        transform.Rotation.y += deltaYaw;
        transform.Rotation.x =
            (std::clamp)(transform.Rotation.x + deltaPitch, -XM_PIDIV2 + 0.01f, XM_PIDIV2 - 0.01f);
        const XMVECTOR forward = EditorSceneNavigation::ForwardOf(transform);
        EditorSceneNavigation::Focus().Active = false;
        g_ViewAnimation.Active = false;
        EditorSceneNavigation::Store(transform, camera, XMVectorSubtract(pivot, XMVectorScale(forward, distance)),
                                     forward);
    }

    void UpdateViewAnimation()
    {
        auto& animation = g_ViewAnimation;
        if (!animation.Active)
        {
            return;
        }
        EntityID cameraEntity;
        if (!EditorCamera(cameraEntity))
        {
            animation.Active = false;
            return;
        }
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(cameraEntity);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
        animation.Time += ImGui::GetIO().DeltaTime;
        const float t = (std::min)(animation.Time / 0.22f, 1.0f);
        const float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
        transform.Rotation.x = animation.FromPitch + (animation.ToPitch - animation.FromPitch) * eased;
        transform.Rotation.y = animation.FromYaw + (animation.ToYaw - animation.FromYaw) * eased;
        const XMVECTOR forward = EditorSceneNavigation::ForwardOf(transform);
        const XMVECTOR eye =
            XMVectorSubtract(XMLoadFloat3(&animation.Pivot), XMVectorScale(forward, animation.Distance));
        EditorSceneNavigation::Store(transform, camera, eye, forward);
        if (t >= 1.0f)
        {
            animation.Active = false;
        }
    }
} // namespace

// ============================================================================ ログ / 通知
EditorShell::LogLevel EditorShell::ClassifyLog(const char* text)
{
    const std::string lowered = ToLowerAscii(text);
    if (ContainsAnyCaseInsensitive(lowered, {"error", "failed", "failure", "exception", "invalid", "crash"}) ||
        strstr(text, "失敗") || strstr(text, "エラー") || strstr(text, "できません") || strstr(text, "不正"))
    {
        return LogLevel::Error;
    }
    if (ContainsAnyCaseInsensitive(lowered, {"warn", "not found", "missing", "skipped", "fallback"}) ||
        strstr(text, "警告") || strstr(text, "見つかりません") || strstr(text, "スキップ") ||
        strstr(text, "未対応"))
    {
        return LogLevel::Warning;
    }
    if (ContainsAnyCaseInsensitive(lowered, {"saved", "success", "completed"}) || strstr(text, "保存しました") ||
        strstr(text, "完了") || strstr(text, "成功"))
    {
        return LogLevel::Success;
    }
    return LogLevel::Info;
}

void EditorShell::PushToast(LogLevel level, const char* text)
{
    const auto& prefs = EditorPreferences::Get();
    if (!prefs.ShowToasts || !text || text[0] == '\0' || level == LogLevel::Info ||
        (level == LogLevel::Success && !prefs.ToastOnSuccess))
    {
        return;
    }
    std::lock_guard<std::mutex> lock(g_ToastMutex);
    // 同じ内容が連続した場合は 1 件にまとめる（毎フレーム出るエラーで画面が埋まらないように）
    for (auto& pending : g_PendingToasts)
    {
        if (pending.Text == text)
        {
            return;
        }
    }
    for (auto& active : g_ActiveToasts)
    {
        if (active.Text == text)
        {
            active.Start = -1.0; // 表示時間をリセット
            return;
        }
    }
    g_PendingToasts.push_back({text, level, -1.0});
    while (g_PendingToasts.size() > 8)
    {
        g_PendingToasts.pop_front();
    }
}

ImVec4 EditorShell::LogLevelColor(LogLevel level)
{
    switch (level)
    {
        case LogLevel::Success:
            return EditorPreferences::Success();
        case LogLevel::Warning:
            return EditorPreferences::Warning();
        case LogLevel::Error:
            return EditorPreferences::Error();
        default:
            return EditorPreferences::TextColor();
    }
}

const char* EditorShell::LogLevelIcon(LogLevel level)
{
    switch (level)
    {
        case LogLevel::Success:
            return "✓";
        case LogLevel::Warning:
            return "⚠";
        case LogLevel::Error:
            return "✕";
        default:
            return "•";
    }
}

// ============================================================================ 共通メニュー
void EditorShell::DrawAddMenuItems()
{
    using VectorIcons::Icon;
    if (EditorMenus::Item(Icon::Add, "空のオブジェクト"))
    {
        ImGuiManager::SelectEntity(ImGuiManager::CreateEmptyEntity());
    }
    if (EditorMenus::Menu(Icon::Mesh, "3D シェイプ"))
    {
        for (const auto& primitive : kPrimitives)
        {
            if (primitive.Is3D && EditorMenus::Item(Icon::Mesh, primitive.Label))
            {
                ImGuiManager::CreatePrimitiveEntity(primitive.Name, primitive.Type);
            }
        }
        ImGui::EndMenu();
    }
    if (EditorMenus::Menu(Icon::Shape2D, "2D シェイプ"))
    {
        for (const auto& primitive : kPrimitives)
        {
            if (!primitive.Is3D && EditorMenus::Item(Icon::Shape2D, primitive.Label))
            {
                ImGuiManager::CreatePrimitiveEntity(primitive.Name, primitive.Type);
            }
        }
        ImGui::EndMenu();
    }
    if (EditorMenus::Menu(Icon::Light, "ライト", true, IM_COL32(250, 210, 90, 255)))
    {
        for (const auto& light : kLights)
        {
            if (EditorMenus::Item(Icon::Light, light.Label, nullptr, true, IM_COL32(250, 210, 90, 255)))
            {
                ImGuiManager::SelectEntity(ImGuiManager::CreateLightEntity(light.Type));
            }
        }
        ImGui::Separator();
        if (EditorMenus::Item(Icon::Light, "Sun", nullptr, true, IM_COL32(255, 170, 60, 255)))
        {
            ImGuiManager::SelectEntity(Sun::CreateDefault());
        }
        ImGui::EndMenu();
    }
    if (EditorMenus::Item(Icon::Camera, "ゲームカメラ"))
    {
        ImGuiManager::SelectEntity(ImGuiManager::CreateGameCameraEntity());
    }
}

static void DrawViewDirectionItems()
{
    if (ImGui::MenuItem("正面", "Num 1"))
        EditorShell::SetViewDirection(0.0f, 0.0f, 1.0f);
    if (ImGui::MenuItem("背面", "Ctrl+Num 1"))
        EditorShell::SetViewDirection(0.0f, 0.0f, -1.0f);
    if (ImGui::MenuItem("右", "Num 3"))
        EditorShell::SetViewDirection(-1.0f, 0.0f, 0.0f);
    if (ImGui::MenuItem("左", "Ctrl+Num 3"))
        EditorShell::SetViewDirection(1.0f, 0.0f, 0.0f);
    if (ImGui::MenuItem("上", "Num 7"))
        EditorShell::SetViewDirection(0.0f, -1.0f, 0.0f);
    if (ImGui::MenuItem("下", "Ctrl+Num 7"))
        EditorShell::SetViewDirection(0.0f, 1.0f, 0.0f);
}

void EditorShell::DrawViewMenuItems()
{
    auto& prefs = EditorPreferences::Get();
    ImGui::MenuItem("ライト可視化", nullptr, &ImGuiManager::m_ShowLightDebug);
    ImGui::MenuItem("ギズモ", nullptr, &prefs.Gizmos.Enabled);
    ImGui::SetItemTooltip("コライダー（当たり判定）や再生中の接触点の表示。詳しい設定は エディター設定 →「ギズモ」");
    if (ImGui::BeginMenu("コライダーの表示", prefs.Gizmos.Enabled))
    {
        for (int i = 0; i < static_cast<int>(EditorPreferences::ColliderGizmoMode::Count); ++i)
        {
            const auto mode = static_cast<EditorPreferences::ColliderGizmoMode>(i);
            if (ImGui::MenuItem(EditorPreferences::ColliderGizmoModeName(mode), nullptr, prefs.Gizmos.Colliders == mode))
            {
                prefs.Gizmos.Colliders = mode;
            }
        }
        ImGui::EndMenu();
    }
    ImGui::MenuItem("ナビゲーションギズモ", nullptr, &prefs.ShowNavigationGizmo);
    ImGui::MenuItem("XYZ 軸（左下）", nullptr, &prefs.ShowViewportAxis);
    ImGui::MenuItem("カメラ速度ボタン", nullptr, &prefs.ShowViewportSpeed);
    ImGui::MenuItem("統計オーバーレイ", nullptr, &prefs.ShowViewportStats);
    ImGui::SetItemTooltip("FPS / GPU 時間 / 品質 / 解像度はステータスバーにも表示しています");
    ImGui::MenuItem("ゲームビュー（エディター表示を隠す）", "G", &EditorSceneNavigation::GameView());
    if (ImGui::MenuItem("ピン留めパネル（右下）", nullptr, EditorQol::ShowViewportPins()))
    {
        EditorQol::ShowViewportPins() = !EditorQol::ShowViewportPins();
    }
    ImGui::SetItemTooltip("Details の項目を右クリック →「ピン留め」で追加した項目をビューポートに表示します");
    if (ImGui::BeginMenu("ブックマーク"))
    {
        EditorQol::DrawBookmarkMenuItems();
        ImGui::EndMenu();
    }
    ImGui::Separator();
    DrawViewDirectionItems();
    ImGui::Separator();
    if (ImGui::MenuItem("選択にフォーカス", "F / Num ."))
    {
        EditorSceneNavigation::FocusOn(ImGuiManager::m_SelectedEntity);
    }
    if (ImGui::MenuItem("選択を接地", "End"))
    {
        ImGuiManager::DropSelectionToFloor();
    }
}

// ============================================================================ ショートカット / コマンド検索
void EditorShell::HandleGlobalShortcuts()
{
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput)
    {
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false))
    {
        ToggleShortcutHelp();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F3, false))
    {
        OpenCommandPalette();
    }
    if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Comma, false))
    {
        EditorWorkspaceManager::Get().Registry().ShowEditorType("preferences");
    }
    RunUserShortcuts();
}

const char* EditorShell::Shortcut(const char* category, const char* label, const char* fallback)
{
    LoadKeymapOnce();
    if (!g_UserKeys.empty())
    {
        static std::string lookupKey;
        lookupKey.clear();
        if (category != nullptr)
        {
            lookupKey.append(category);
        }
        lookupKey.push_back('/');
        if (label != nullptr)
        {
            lookupKey.append(label);
        }
        const auto found = g_UserKeys.find(lookupKey);
        if (found != g_UserKeys.end())
        {
            return found->second.c_str();
        }
    }
    if (fallback != nullptr)
    {
        return fallback;
    }
    return "";
}

void EditorShell::LoadKeymap()
{
    g_KeymapLoaded = false;
    g_UserKeys.clear();
    LoadKeymapOnce();
}

void EditorShell::RunUserShortcuts()
{
    LoadKeymapOnce();
    if (g_UserKeys.empty() || !g_CapturingCommand.empty() || g_Palette.Open)
    {
        return;
    }
    const std::string chord = PressedChord();
    if (chord.empty())
    {
        return;
    }
    std::string target;
    for (const auto& [command, keys] : g_UserKeys)
    {
        if (keys == chord)
        {
            target = command;
            break;
        }
    }
    if (target.empty())
    {
        return;
    }
    std::vector<PaletteCommand> commands;
    BuildCommandList(&commands);
    for (const auto& command : commands)
    {
        if (command.Enabled && command.Category + "/" + command.Label == target && command.Run)
        {
            command.Run();
            break;
        }
    }
}

// #16 F1 の一覧の「割り当て」タブ：コマンドごとにショートカットを設定する
void EditorShell::DrawKeymapEditor()
{
    LoadKeymapOnce();
    static std::vector<PaletteCommand> commands;
    static double nextRefresh = 0.0;
    if (ImGui::GetTime() >= nextRefresh)
    {
        commands.clear();
        BuildCommandList(&commands);
        nextRefresh = ImGui::GetTime() + 1.0;
    }
    static ImGuiTextFilter filter;
    filter.Draw("検索##KeymapFilter", 260.0f * Scale());
    ImGui::SameLine();
    ImGui::TextDisabled("「設定」を押してからキーを押す（Esc でキャンセル / Backspace で解除）");

    // 割り当て待ち：次に押されたキーを記録する
    if (!g_CapturingCommand.empty())
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            g_CapturingCommand.clear();
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false))
        {
            g_UserKeys.erase(g_CapturingCommand);
            g_CapturingCommand.clear();
            SaveKeymap();
        }
        else
        {
            const std::string chord = PressedChord();
            if (!chord.empty())
            {
                // 同じキーの割り当ては 1 つだけ（後から設定した方を残す）
                for (auto it = g_UserKeys.begin(); it != g_UserKeys.end();)
                {
                    it = it->second == chord ? g_UserKeys.erase(it) : std::next(it);
                }
                g_UserKeys[g_CapturingCommand] = chord;
                g_CapturingCommand.clear();
                SaveKeymap();
            }
        }
    }

    // 既定のショートカットとの重複を調べる
    std::unordered_map<std::string, int> chordUse;
    for (const auto& command : commands)
    {
        if (!command.DefaultShortcut.empty())
        {
            ++chordUse[command.DefaultShortcut];
        }
    }
    for (const auto& [command, chord] : g_UserKeys)
    {
        ++chordUse[chord];
    }

    const float height = 360.0f * Scale();
    if (ImGui::BeginTable("##Keymap", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_SizingStretchProp,
                          ImVec2(0.0f, height)))
    {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("コマンド", ImGuiTableColumnFlags_WidthStretch, 3.0f);
        ImGui::TableSetupColumn("既定", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("割り当て", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110.0f * Scale());
        ImGui::TableHeadersRow();
        for (const auto& command : commands)
        {
            const std::string key = command.Category + "/" + command.Label;
            if (filter.IsActive() && !filter.PassFilter(key.c_str()))
            {
                continue;
            }
            ImGui::PushID(key.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", command.Category.c_str());
            ImGui::SameLine();
            ImGui::TextUnformatted(command.Label.c_str());
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", command.DefaultShortcut.empty() ? "-" : command.DefaultShortcut.c_str());
            ImGui::TableNextColumn();
            const auto user = g_UserKeys.find(key);
            if (g_CapturingCommand == key)
            {
                ImGui::TextColored(EditorPreferences::Accent(), "キーを押してください...");
            }
            else if (user != g_UserKeys.end())
            {
                const bool conflict = chordUse[user->second] > 1;
                ImGui::TextColored(conflict ? EditorPreferences::Warning() : EditorPreferences::Accent(), "%s",
                                   user->second.c_str());
                if (conflict)
                {
                    ImGui::SetItemTooltip("既定のショートカットと重なっています（両方が実行されます）");
                }
            }
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("設定"))
            {
                g_CapturingCommand = key;
            }
            if (user != g_UserKeys.end())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("解除"))
                {
                    g_UserKeys.erase(key);
                    SaveKeymap();
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

void EditorShell::ToggleShortcutHelp()
{
    g_ShowShortcuts = !g_ShowShortcuts;
}

namespace
{
    void AddContentCommands(std::vector<PaletteCommand>& out)
    {
        const auto add = [&](const char* category, std::string label, std::string hint, std::function<void()> run) {
            PaletteCommand command;
            command.Category = category;
            command.LabelKey = ToLowerAscii(label.c_str());
            command.SearchKey = ToLowerAscii((command.Category + " " + label + " " + hint).c_str());
            command.Label = std::move(label);
            command.Shortcut = std::move(hint);
            command.Run = std::move(run);
            command.Content = true;
            out.push_back(std::move(command));
        };
        for (const EntityID entity : ComponentManager::GetDenseEntities<NameComponent>())
        {
            const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
            const auto reference = Registry::GetEntityRef(entity);
            add(kObjectCategory, name.Name, name.EditorFolder, [reference] {
                if (Registry::IsCurrent(reference))
                {
                    EditorShell::SelectAndFocus(reference.Id);
                }
            });
        }
        for (const auto& path : g_AssetIndex.Paths)
        {
            const auto file = path.filename().u8string();
            const auto folder = path.parent_path().generic_u8string();
            add(kAssetCategory, std::string(file.begin(), file.end()), std::string(folder.begin(), folder.end()),
                [path] { EditorShell::OpenAsset(path); });
        }
    }
}

void EditorShell::OpenCommandPalette()
{
    auto& palette = g_Palette;
    palette.Open = true;
    palette.JustOpened = true;
    palette.Query[0] = '\0';
    palette.LastQuery = "\x01";
    palette.Selected = 0;
    palette.Commands.clear();

    BuildCommandList(&palette.Commands);
    g_AssetIndex.Request();
    AddContentCommands(palette.Commands);
}

void EditorShell::SelectAndFocus(uint32_t entity)
{
    ImGuiManager::SelectEntity(entity);
    EditorSceneNavigation::FocusOn(entity);
}

void EditorShell::OpenAsset(const std::filesystem::path& path)
{
    ImGuiManager::OpenAssetItem(path);
}

// 型（PaletteCommand）は無名名前空間にあるので、ヘッダーには void* で宣言している
void EditorShell::BuildCommandList(void* output)
{
    auto& out = *static_cast<std::vector<PaletteCommand>*>(output);
    LoadKeymapOnce();
    auto add = [&](const char* category, std::string label, const char* shortcut, std::function<void()> run,
                   bool enabled = true) {
        PaletteCommand command;
        command.Category = category;
        command.Label = std::move(label);
        command.Shortcut = shortcut ? shortcut : "";
        command.DefaultShortcut = command.Shortcut;
        // #16 ユーザー割り当てがあればそれを表示する
        if (const auto user = g_UserKeys.find(command.Category + "/" + command.Label); user != g_UserKeys.end())
        {
            command.Shortcut = user->second;
        }
        command.SearchKey = ToLowerAscii((command.Category + " " + command.Label + " " + command.Shortcut).c_str());
        command.LabelKey = ToLowerAscii(command.Label.c_str());
        command.Run = std::move(run);
        command.Enabled = enabled;
        out.push_back(std::move(command));
    };

    const bool hasSelection =
        ImGuiManager::m_SelectedEntity != g_kINVALID_ENTITY && Registry::IsAlive(ImGuiManager::m_SelectedEntity);

    add("ファイル", "新規シーン", "Ctrl+N", [] { ImGuiManager::RequestNewScene(); });
    add("ファイル", "シーンを保存", "Ctrl+S", [] { SaveSceneAndReferences(false); });
    add("ファイル", "名前を付けてシーンを保存", "Ctrl+Shift+S", [] { SaveSceneAndReferences(true); });
    add("ファイル", "終了", "Alt+F4", [] { ImGuiManager::RequestQuit(); });

    add("編集", "元に戻す", "Ctrl+Z", [] { ImGuiManager::Undo(); }, !ImGuiManager::m_UndoStack.empty());
    add("編集", "やり直し", "Ctrl+Y", [] { ImGuiManager::Redo(); }, !ImGuiManager::m_RedoStack.empty());
    add("編集", "複製", "Ctrl+D", [] { ImGuiManager::DuplicateSelectedEntity(); }, hasSelection);
    add("編集", "削除", "Delete", [] { ImGuiManager::DeleteSelectedEntity(); }, hasSelection);
    add("編集", "選択解除", "", [] { ImGuiManager::SelectEntity(g_kINVALID_ENTITY); }, hasSelection);
    add("編集", "選択にフォーカス", "F", [] { EditorSceneNavigation::FocusOn(ImGuiManager::m_SelectedEntity); },
        hasSelection);
    add("編集", "選択を接地", "End", [] { ImGuiManager::DropSelectionToFloor(); }, hasSelection);
    add("編集", "前の選択へ戻る", "Alt+←", [] { EditorQol::GoBack(); }, EditorQol::CanGoBack());
    add("編集", "次の選択へ進む", "Alt+→", [] { EditorQol::GoForward(); }, EditorQol::CanGoForward());
    add("編集", "変更一覧を開く", "", [] { EditorWorkspaceManager::Get().Registry().ShowEditorType("changes"); });
    for (int slot = 0; slot < 10; ++slot)
    {
        add("ブックマーク", "記録 " + std::to_string(slot), "", [slot] { EditorQol::SetBookmark(slot); });
        add("ブックマーク", "移動 " + std::to_string(slot), "", [slot] { EditorQol::JumpToBookmark(slot); },
            EditorQol::HasBookmark(slot));
    }
    add("編集", "操作履歴を開く", "", [] { EditorWorkspaceManager::Get().Registry().ShowEditorType("history"); });
    add("編集", "エディター設定", "Ctrl+,",
        [] { EditorWorkspaceManager::Get().Registry().ShowEditorType("preferences"); });

    add("ツール", "ハンド", "Q", [] { ImGuiManager::m_GizmoOperation = 3; });
    add("ツール", "移動", "W", [] { ImGuiManager::m_GizmoOperation = 0; });
    add("ツール", "回転", "E", [] { ImGuiManager::m_GizmoOperation = 1; });
    add("ツール", "スケール", "R", [] { ImGuiManager::m_GizmoOperation = 2; });
    add("ツール", "ワールド / ローカル切り替え", "X",
        [] { ImGuiManager::m_GizmoLocalSpace = !ImGuiManager::m_GizmoLocalSpace; });
    add("ツール", "移動スナップ 切り替え", "",
        [] { EditorPreferences::Get().Snap.Translate = !EditorPreferences::Get().Snap.Translate; });
    add("ツール", "回転スナップ 切り替え", "",
        [] { EditorPreferences::Get().Snap.Rotate = !EditorPreferences::Get().Snap.Rotate; });
    add("ツール", "スケールスナップ 切り替え", "",
        [] { EditorPreferences::Get().Snap.Scale = !EditorPreferences::Get().Snap.Scale; });

    add("再生", ProjectManager::IsPlaying() ? "停止" : "再生", "Ctrl+P", [] { ProjectManager::TogglePlay(); });
    add("再生", ProjectManager::IsPaused() ? "再開" : "一時停止", "Ctrl+Shift+P", [] { ProjectManager::TogglePause(); },
        ProjectManager::IsPlaying());
    add("再生", "ここから再生", "", [] { ProjectManager::PlayFromEditorView(); }, !ProjectManager::IsPlaying());
    add("再生", "シミュレート", "Alt+S", [] { ProjectManager::Simulate(); }, !ProjectManager::IsPlaying());
    add("再生", ProjectManager::IsEjected() ? "Possess（プレイヤーへ戻る）" : "Eject（エディターカメラ）", "F8",
        [] { ProjectManager::ToggleEject(); }, ProjectManager::IsPlaying() && !ProjectManager::IsSimulating());
    add("再生", "選択の変更を停止後も保持", "K", [] { EditorQol::KeepSelectionOnStop(); },
        ProjectManager::IsPlaying() && hasSelection);
    add("再生", "選択中のカメラで再生", "", [] { ProjectManager::PlayWithCamera(ImGuiManager::m_SelectedEntity); },
        !ProjectManager::IsPlaying() && hasSelection &&
            ComponentManager::HasComponent<CameraComponent>(ImGuiManager::m_SelectedEntity));
    add("表示", "表示モード: ライティングあり", "", [] {
        EditorPreferences::Get().ViewportViewMode = EditorPreferences::ViewMode::Lit;
    });
    add("表示", "表示モード: ライティングなし", "", [] {
        EditorPreferences::Get().ViewportViewMode = EditorPreferences::ViewMode::Unlit;
    });

    add("作成", "空のオブジェクト", "", [] { ImGuiManager::SelectEntity(ImGuiManager::CreateEmptyEntity()); });
    for (const auto& primitive : kPrimitives)
    {
        const PrimitiveDescriptor descriptor = primitive;
        add("作成", std::string(primitive.Is3D ? "3D シェイプ: " : "2D シェイプ: ") + primitive.Label + " (" +
                        primitive.Name + ")",
            "", [descriptor] { ImGuiManager::CreatePrimitiveEntity(descriptor.Name, descriptor.Type); });
    }
    for (const auto& light : kLights)
    {
        const LightType type = light.Type;
        add("作成", std::string("ライト: ") + light.Label, "",
            [type] { ImGuiManager::SelectEntity(ImGuiManager::CreateLightEntity(type)); });
    }
    add("作成", "ライト: Sun", "", [] { ImGuiManager::SelectEntity(Sun::CreateDefault()); });
    add("作成", "ゲームカメラ", "", [] { ImGuiManager::SelectEntity(ImGuiManager::CreateGameCameraEntity()); });

    add("視点", "正面", "Num 1", [] { SetViewDirection(0.0f, 0.0f, 1.0f); });
    add("視点", "背面", "Ctrl+Num 1", [] { SetViewDirection(0.0f, 0.0f, -1.0f); });
    add("視点", "右", "Num 3", [] { SetViewDirection(-1.0f, 0.0f, 0.0f); });
    add("視点", "左", "Ctrl+Num 3", [] { SetViewDirection(1.0f, 0.0f, 0.0f); });
    add("視点", "上", "Num 7", [] { SetViewDirection(0.0f, -1.0f, 0.0f); });
    add("視点", "下", "Ctrl+Num 7", [] { SetViewDirection(0.0f, 1.0f, 0.0f); });
    add("表示", "ライト可視化 切り替え", "",
        [] { ImGuiManager::m_ShowLightDebug = !ImGuiManager::m_ShowLightDebug; });
    for (int i = 0; i < static_cast<int>(EditorPreferences::DetailLevel::Count); ++i)
    {
        const auto level = static_cast<EditorPreferences::DetailLevel>(i);
        add("表示", std::string("設定の細かさ: ") + EditorPreferences::DetailLevelName(level), "",
            [level] { EditorPreferences::Get().Detail = level; }, level != EditorPreferences::Get().Detail);
    }
    add("表示", "ツールバー 切り替え", "",
        [] { EditorPreferences::Get().ShowToolbar = !EditorPreferences::Get().ShowToolbar; });
    add("表示", "ステータスバー 切り替え", "",
        [] { EditorPreferences::Get().ShowStatusBar = !EditorPreferences::Get().ShowStatusBar; });
    add("表示", "ショートカット一覧", "F1", [] { g_ShowShortcuts = true; });
    add("表示", "コンテンツドロワー", "Ctrl+Space", [] { EditorWorkspaceManager::Get().Registry().ToggleDrawer("assets"); });
    add("表示", "出力ログ（ドロワー）", "", [] { EditorWorkspaceManager::Get().Registry().ToggleDrawer("console"); });
    add("表示", "ゲームビュー 切り替え", "G", [] { EditorSceneNavigation::GameView() = !EditorSceneNavigation::GameView(); });
    add("表示", "このワークスペースのレイアウトを初期状態に戻す", "",
        [] { EditorWorkspaceManager::Get().RequestReset(); });
    for (const auto& layout : EditorWorkspaceManager::Get().LayoutEntries())
    {
        const std::string key = layout.Key;
        add("レイアウト", (layout.BuiltIn ? "反映: " : "反映（保存済み）: ") + layout.Name, "",
            [key] { EditorWorkspaceManager::Get().RequestApplyLayout(key); });
        out.back().SearchKey += " layout";
    }

    for (int i = 0; i < static_cast<int>(EditorPreferences::ThemePreset::Count); ++i)
    {
        const auto preset = static_cast<EditorPreferences::ThemePreset>(i);
        add("テーマ", EditorPreferences::ThemeName(preset), "", [preset] {
            EditorPreferences::Get().Theme = preset;
            EditorPreferences::MarkStyleDirty();
        });
    }

    auto& workspaces = EditorWorkspaceManager::Get();
    for (size_t i = 0; i < workspaces.WorkspaceCount(); ++i)
    {
        add("ワークスペース", "切り替え: " + workspaces.WorkspaceName(i), "",
            [i] { EditorWorkspaceManager::Get().RequestSwitch(i); }, i != workspaces.ActiveWorkspace());
    }
    for (const auto& window : workspaces.Registry().Windows())
    {
        const std::string id = window.Id;
        const bool visible = window.Visible && *window.Visible;
        add("ウィンドウ", (visible ? "閉じる: " : "開く: ") + window.Label, "", [id, visible] {
            auto& registry = EditorWorkspaceManager::Get().Registry();
            if (visible)
            {
                registry.HideWindow(id);
            }
            else
            {
                registry.ShowEditorType(id);
            }
        });
        // 表示名は日本語なので、英語名（"3D Viewport" など）でも引けるよう検索対象に足す
        if (!window.SearchAlias.empty())
        {
            out.back().SearchKey += " " + ToLowerAscii(window.SearchAlias.c_str());
        }
    }
}

namespace
{
    int PaletteInputCallback(ImGuiInputTextCallbackData* data)
    {
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
        {
            if (data->EventKey == ImGuiKey_UpArrow)
            {
                --g_Palette.Selected;
            }
            else if (data->EventKey == ImGuiKey_DownArrow)
            {
                ++g_Palette.Selected;
            }
            g_Palette.ScrollToSelected = true;
        }
        return 0;
    }

    void RefilterPalette()
    {
        auto& palette = g_Palette;
        palette.Filtered.clear();
        // 先頭の記号で範囲を絞れる：> コマンド、@ オブジェクト、# アセット
        std::string query = ToLowerAscii(palette.Query);
        const char scope = query.empty() ? '\0' : query.front();
        const bool scoped = scope == '>' || scope == '@' || scope == '#';
        if (scoped)
        {
            query.erase(0, 1);
        }
        const bool blank = query.find_first_not_of(' ') == std::string::npos;

        std::vector<std::pair<int, int>> scored; // (score, index)。小さいほど上
        for (int i = 0; i < static_cast<int>(palette.Commands.size()); ++i)
        {
            const auto& command = palette.Commands[i];
            if (command.Content ? (scope == '>' || (blank && !scoped)) : (scope == '@' || scope == '#'))
            {
                continue;
            }
            if (command.Content && scoped && (scope == '@') != (command.Category == kObjectCategory))
            {
                continue;
            }
            const int match = EditorSearch::Match(query, command.LabelKey, command.SearchKey);
            if (match < 0)
            {
                continue;
            }
            int score = -match;
            const auto recent = std::find(palette.Recent.begin(), palette.Recent.end(), command.Label);
            if (recent != palette.Recent.end())
            {
                score -= 300 - static_cast<int>(recent - palette.Recent.begin());
            }
            if (!command.Enabled)
            {
                score += 2000;
            }
            if (command.Content && !scoped)
            {
                score += 100; // 同じくらい一致するなら、操作を先に出す
            }
            scored.emplace_back(score, i);
        }
        std::stable_sort(scored.begin(), scored.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [score, index] : scored)
        {
            palette.Filtered.push_back(index);
        }
        palette.Selected = 0;
        palette.LastQuery = palette.Query;
    }

    void RunPaletteCommand(int filteredIndex)
    {
        auto& palette = g_Palette;
        if (filteredIndex < 0 || filteredIndex >= static_cast<int>(palette.Filtered.size()))
        {
            return;
        }
        const auto& command = palette.Commands[palette.Filtered[filteredIndex]];
        if (!command.Enabled)
        {
            return;
        }
        auto recent = std::find(palette.Recent.begin(), palette.Recent.end(), command.Label);
        if (recent != palette.Recent.end())
        {
            palette.Recent.erase(recent);
        }
        palette.Recent.insert(palette.Recent.begin(), command.Label);
        if (palette.Recent.size() > 8)
        {
            palette.Recent.resize(8);
        }
        g_DeferredCommand = command.Run; // ウィンドウ外（フレームの最後）で実行する
        palette.Open = false;
    }

    void DrawCommandPalette()
    {
        auto& palette = g_Palette;
        if (!palette.Open)
        {
            return;
        }
        if (g_AssetIndex.Poll())
        {
            std::erase_if(palette.Commands, [](const PaletteCommand& command) { return command.Content; });
            AddContentCommands(palette.Commands);
            palette.LastQuery = "\x01"; // 走査が終わったので、同じ検索語で絞り込み直す
        }
        if (palette.LastQuery != palette.Query)
        {
            RefilterPalette();
        }
        const float scale = Scale();
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const float width = (std::min)(620.0f * scale, viewport->WorkSize.x - 40.0f);
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 40.0f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, viewport->WorkSize.y * 0.75f));
        if (palette.JustOpened)
        {
            ImGui::SetNextWindowFocus();
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * scale, 10.0f * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f * scale);
        ImGui::PushStyleColor(ImGuiCol_Border, WithAlpha(EditorPreferences::Accent(), 0.8f));
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize |
                                       ImGuiWindowFlags_NoCollapse;
        if (ImGui::Begin("##CommandPalette", nullptr, flags))
        {
            ImGui::TextColored(EditorPreferences::Accent(), "⌕");
            ImGui::SameLine();
            if (palette.JustOpened)
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-1.0f);
            const bool enter = ImGui::InputTextWithHint(
                "##Query", "操作・オブジェクト・アセットを検索（例: 保存、ライト、岩.geograph）", palette.Query, sizeof(palette.Query),
                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, PaletteInputCallback);
            if (palette.LastQuery != palette.Query)
            {
                RefilterPalette();
            }
            const int count = static_cast<int>(palette.Filtered.size());
            if (count > 0)
            {
                palette.Selected = (palette.Selected % count + count) % count;
            }
            ImGui::Separator();

            const float rowHeight = ImGui::GetTextLineHeightWithSpacing() + 4.0f * scale;
            const int visibleRows = (std::min)((std::max)(count, 1), 14);
            ImGui::BeginChild("##PaletteResults", ImVec2(0.0f, visibleRows * rowHeight), ImGuiChildFlags_None);
            if (count == 0)
            {
                ImGui::TextDisabled("見つかりません。別の言葉か、短い言葉で試してください");
            }
            ImGuiListClipper clipper;
            clipper.Begin(count, rowHeight);
            if (palette.ScrollToSelected && count > 0)
            {
                clipper.IncludeItemByIndex(palette.Selected);
            }
            while (clipper.Step())
            {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const auto& command = palette.Commands[palette.Filtered[i]];
                    ImGui::PushID(i);
                    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
                    ImGuiSelectableFlags selectableFlags = command.Enabled ? 0 : ImGuiSelectableFlags_Disabled;
                    if (ImGui::Selectable("##Command", i == palette.Selected, selectableFlags,
                                          ImVec2(0.0f, rowHeight - ImGui::GetStyle().ItemSpacing.y)))
                    {
                        RunPaletteCommand(i);
                    }
                    if (ImGui::IsItemHovered() && ImGui::GetIO().MouseDelta.x * ImGui::GetIO().MouseDelta.x +
                                                          ImGui::GetIO().MouseDelta.y * ImGui::GetIO().MouseDelta.y >
                                                      0.0f)
                    {
                        palette.Selected = i;
                    }
                    if (i == palette.Selected && palette.ScrollToSelected)
                    {
                        ImGui::SetScrollHereY(0.5f);
                    }
                    ImDrawList* draw = ImGui::GetWindowDrawList();
                    const float textY = rowStart.y + (rowHeight - ImGui::GetStyle().ItemSpacing.y -
                                                      ImGui::GetTextLineHeight()) * 0.5f;
                    const ImU32 dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
                    const ImU32 text = command.Enabled ? ImGui::GetColorU32(ImGuiCol_Text) : dim;
                    const float categoryWidth = 92.0f * scale;
                    draw->AddText(ImVec2(rowStart.x + 6.0f * scale, textY), EditorPreferences::AccentU32(0.9f),
                                  command.Category.c_str());
                    draw->AddText(ImVec2(rowStart.x + categoryWidth, textY), text, command.Label.c_str());
                    if (!command.Shortcut.empty())
                    {
                        const float shortcutWidth = ImGui::CalcTextSize(command.Shortcut.c_str()).x;
                        draw->AddText(ImVec2(rowStart.x + ImGui::GetContentRegionAvail().x - shortcutWidth - 6.0f * scale,
                                             textY),
                                      dim, command.Shortcut.c_str());
                    }
                    ImGui::PopID();
                }
            }
            palette.ScrollToSelected = false;
            ImGui::EndChild();
            ImGui::TextDisabled("↑↓ 選択   Enter 実行   Esc 閉じる   |   > 操作だけ   @ オブジェクト   # アセット   |   %d 件", count);

            if (enter && count > 0)
            {
                RunPaletteCommand(palette.Selected);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            {
                palette.Open = false;
            }
            if (!palette.JustOpened && !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
            {
                palette.Open = false;
            }
        }
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        palette.JustOpened = false;
    }

    void DrawShortcutHelp()
    {
        if (!g_ShowShortcuts)
        {
            return;
        }
        const float scale = Scale();
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                       viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
                                ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(760.0f * scale, 0.0f), ImGuiCond_Appearing);
        if (ImGui::Begin("ショートカット一覧##EditorShortcuts", &g_ShowShortcuts,
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize))
        {
            struct Entry
            {
                const char* Keys;
                const char* Action;
            };
            const Entry general[] = {
                {"F3", "コマンド検索"},          {"F1", "このショートカット一覧"},
                {"Ctrl+,", "エディター設定"},    {"Ctrl+S / Ctrl+Shift+S", "保存 / 名前を付けて保存"},
                {"Ctrl+N", "新規シーン"},        {"Ctrl+Z / Ctrl+Y", "元に戻す / やり直し"},
                {"Ctrl+D", "複製"},              {"Delete", "削除"},
                {"F2", "名前の変更"},            {"Alt+P / Alt+S", "再生 / シミュレート"},
                {"Esc / Pause", "停止 / 一時停止（再生中）"},
                {"F8", "Eject / Possess（再生中）"},
                {"K", "選択の変更を停止後も保持（再生中）"},
                {"Ctrl+P / Ctrl+Shift+P", "再生・停止 / 一時停止"},
                {"Ctrl+Space", "コンテンツドロワー"},
                {"Shift+Space", "パネルを最大化 / 戻す"},
                {"Alt+← / Alt+→", "選択履歴（マウスの戻る / 進むでも可）"},
            };
            const Entry viewport3d[] = {
                {"Q / W / E / R", "ハンド / 移動 / 回転 / スケール"},
                {"X", "ワールド / ローカル"},
                {"Ctrl（ドラッグ中）", "スナップを一時的に反転"},
                {"Z（長押し / タップ）", "パイメニュー"},
                {"Shift+A", "追加メニュー"},
                {"F / Num .", "選択にフォーカス"},
                {"Num 1 / 3 / 7", "正面 / 右 / 上（Ctrl で反対側）"},
                {"クリック", "選択（Ctrl: 切り替え / Shift: 追加）"},
                {"左ドラッグ", "前後移動 + 旋回"},
                {"右ドラッグ + WASD/QE", "フライ移動（ホイールで速度）"},
                {"左右同時 / 中ドラッグ", "パン"},
                {"Alt + 左ドラッグ", "オービット"},
                {"Alt + 右ドラッグ", "ドリー"},
                {"Ctrl+Alt + 左ドラッグ", "矩形選択（Shift で追加）"},
                {"Alt + ギズモをドラッグ", "複製して移動"},
                {"End", "選択を接地"},
                {"G", "ゲームビュー"},
                {"Ctrl+0〜9 / 0〜9", "ブックマークの記録 / 移動"},
                {"ナビギズモ", "軸クリックで視点切替 / ドラッグで回転"},
            };
            auto table = [](const char* id, const Entry* entries, int count) {
                if (ImGui::BeginTable(id, 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
                {
                    for (int i = 0; i < count; ++i)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextColored(EditorPreferences::Accent(), "%s", entries[i].Keys);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(entries[i].Action);
                    }
                    ImGui::EndTable();
                }
            };
            if (ImGui::BeginTabBar("##ShortcutTabs"))
            {
                if (ImGui::BeginTabItem("一覧"))
                {
                    if (ImGui::BeginTable("##ShortcutColumns", 2, ImGuiTableFlags_SizingStretchSame))
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::SeparatorText("全般");
                        table("##General", general, IM_ARRAYSIZE(general));
                        ImGui::TableNextColumn();
                        ImGui::SeparatorText("3D ビューポート");
                        table("##Viewport", viewport3d, IM_ARRAYSIZE(viewport3d));
                        ImGui::EndTable();
                    }
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("割り当て"))
                {
                    EditorShell::DrawKeymapEditor();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            if (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && g_CapturingCommand.empty())
            {
                g_ShowShortcuts = false;
            }
        }
        ImGui::End();
    }

    void DrawToasts()
    {
        {
            std::lock_guard<std::mutex> lock(g_ToastMutex);
            while (!g_PendingToasts.empty())
            {
                g_ActiveToasts.push_back(std::move(g_PendingToasts.front()));
                g_PendingToasts.pop_front();
            }
            while (g_ActiveToasts.size() > 5)
            {
                g_ActiveToasts.pop_front();
            }
        }
        if (g_ActiveToasts.empty())
        {
            return;
        }
        const double now = ImGui::GetTime();
        const float scale = Scale();
        ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImDrawList* draw = ImGui::GetForegroundDrawList(viewport);
        const float margin = 14.0f * scale;
        const float maxWidth = (std::min)(440.0f * scale, viewport->WorkSize.x * 0.5f);
        float y = viewport->WorkPos.y + viewport->WorkSize.y - margin;
        const ImVec2 mouse = ImGui::GetIO().MousePos;

        std::lock_guard<std::mutex> lock(g_ToastMutex);
        for (auto it = g_ActiveToasts.rbegin(); it != g_ActiveToasts.rend(); ++it)
        {
            Toast& toast = *it;
            if (toast.Start < 0.0)
            {
                toast.Start = now;
            }
            const double duration = toast.Level == EditorShell::LogLevel::Error     ? 7.0
                                    : toast.Level == EditorShell::LogLevel::Warning ? 5.0
                                                                                    : 3.0;
            const double age = now - toast.Start;
            const float fadeIn = static_cast<float>((std::min)(age / 0.15, 1.0));
            const float fadeOut = static_cast<float>((std::clamp)((duration - age) / 0.4, 0.0, 1.0));
            const float alpha = fadeIn * fadeOut;
            const float wrap = maxWidth - 46.0f * scale;
            const ImVec2 textSize = ImGui::CalcTextSize(toast.Text.c_str(), nullptr, false, wrap);
            const float width = (std::min)(textSize.x + 46.0f * scale, maxWidth);
            const float height = textSize.y + 16.0f * scale;
            const float slide = (1.0f - fadeIn) * 24.0f * scale;
            const ImVec2 max(viewport->WorkPos.x + viewport->WorkSize.x - margin + slide, y);
            const ImVec2 min(max.x - width, y - height);
            if (mouse.x >= min.x && mouse.x <= max.x && mouse.y >= min.y && mouse.y <= max.y && age > 0.5)
            {
                toast.Start = now - 0.5; // ホバー中は消さない
            }
            const ImVec4 levelColor = EditorShell::LogLevelColor(toast.Level);
            ImVec4 background = EditorPreferences::PanelDark();
            background.w = 0.96f * alpha;
            draw->AddRectFilled(ImVec2(min.x + 2.0f, min.y + 3.0f), ImVec2(max.x + 2.0f, max.y + 3.0f),
                                IM_COL32(0, 0, 0, static_cast<int>(90 * alpha)), 6.0f * scale);
            draw->AddRectFilled(min, max, ImGui::GetColorU32(background), 6.0f * scale);
            draw->AddRect(min, max, ImGui::GetColorU32(WithAlpha(levelColor, 0.55f * alpha)), 6.0f * scale);
            draw->AddRectFilled(min, ImVec2(min.x + 4.0f * scale, max.y), ImGui::GetColorU32(WithAlpha(levelColor, alpha)),
                                6.0f * scale, ImDrawFlags_RoundCornersLeft);
            draw->AddText(ImVec2(min.x + 12.0f * scale, min.y + 8.0f * scale),
                          ImGui::GetColorU32(WithAlpha(levelColor, alpha)), EditorShell::LogLevelIcon(toast.Level));
            draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + 32.0f * scale, min.y + 8.0f * scale),
                          ImGui::GetColorU32(WithAlpha(EditorPreferences::TextColor(), alpha)), toast.Text.c_str(),
                          nullptr, wrap);
            y = min.y - 8.0f * scale;
        }
        while (!g_ActiveToasts.empty())
        {
            const Toast& front = g_ActiveToasts.front();
            const double duration = front.Level == EditorShell::LogLevel::Error     ? 7.0
                                    : front.Level == EditorShell::LogLevel::Warning ? 5.0
                                                                                    : 3.0;
            if (front.Start >= 0.0 && now - front.Start > duration)
            {
                g_ActiveToasts.pop_front();
                continue;
            }
            break;
        }
    }

} // namespace

void EditorShell::SaveSceneAndReferences(bool saveAs)
{
    // Ctrl+S と同じ処理（シーン + マテリアル参照）
    ImGuiManager::SaveCurrentScene(saveAs);
    std::string error;
    std::error_code directoryError;
    std::filesystem::create_directories("Save", directoryError);
    if (!MaterialManager::SaveSceneReferences("Save/scene_materials.json", error))
    {
        ImGuiManager::AddLog("Scene save failed: %s", error.c_str());
    }
}

// ============================================================================ メニューバー右側 / ツールバー / ステータスバー
void EditorShell::DrawMainMenuRightSide()
{
    const float scale = Scale();
    const std::string scene = ImGuiManager::GetSceneDisplayName();
    const bool dirty = ImGuiManager::IsSceneDirty();
    const char* searchLabel = "⌕ 検索  F3";
    const float searchWidth = ImGui::CalcTextSize(searchLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float sceneWidth = ImGui::CalcTextSize(scene.c_str()).x + (dirty ? ImGui::CalcTextSize(" ●").x : 0.0f);
    auto& workspaces = EditorWorkspaceManager::Get();
    const float layoutWidth = workspaces.LayoutButtonWidth();
    const float gap = 10.0f * scale;
    // 右端から「レイアウト」「検索」「シーン名」の順に置く。幅が足りなければシーン名、検索の順に省き、レイアウトは残す
    const float available = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - ImGui::GetCursorPosX() - 8.0f;
    bool showScene = true;
    bool showSearch = true;
    float total = sceneWidth + 14.0f * scale + searchWidth + gap + layoutWidth;
    if (total > available)
    {
        showScene = false;
        total = searchWidth + gap + layoutWidth;
    }
    if (total > available)
    {
        showSearch = false;
        total = layoutWidth;
    }
    if (total > available)
    {
        return;
    }
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - total - ImGui::GetStyle().WindowPadding.x);
    if (showScene)
    {
        ImGui::TextDisabled("%s", scene.c_str());
        if (ImGui::IsItemHovered())
        {
            const auto& path = ImGuiManager::GetScenePath();
            ImGui::SetTooltip("%s", path.empty() ? "未保存のシーン（Ctrl+S で保存）" : path.generic_string().c_str());
        }
        if (dirty)
        {
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextColored(EditorPreferences::Warning(), " ●");
            ImGui::SetItemTooltip("未保存の変更があります");
        }
        ImGui::SameLine(0.0f, 14.0f * scale);
    }
    if (showSearch)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f * scale);
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        if (ImGui::Button(searchLabel))
        {
            OpenCommandPalette();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::SameLine(0.0f, gap);
    }
    // 右上：レイアウトの切り替え・保存
    workspaces.DrawLayoutButton();
}

void EditorShell::DrawToolbar()
{
    auto& prefs = EditorPreferences::Get();
    if (!prefs.ShowToolbar)
    {
        return;
    }
    const float scale = Scale();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float padding = 5.0f * scale;
    const float height = ImGui::GetFrameHeight() + padding * 2.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * scale, 4.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorPreferences::PanelDark());
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavFocus;
    const bool open = ImGui::BeginViewportSideBar("##EditorMainToolbar", viewport, ImGuiDir_Up, height, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (open)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * scale, 4.0f * scale));
        // ---- 左：保存 / 履歴 / 追加（毎フレームの std::string 確保を避けるためスタックバッファを使う）
        char labelBuffer[96];
        snprintf(labelBuffer, sizeof(labelBuffer), "%s  %s", EditorIcons::Save(), "保存");
        if (ImGui::Button(labelBuffer))
        {
            SaveSceneAndReferences(false);
        }
        ImGui::SetItemTooltip("シーンを保存 (%s)", Shortcut("ファイル", "シーンを保存", "Ctrl+S"));
        ImGui::SameLine();
        ImGui::BeginDisabled(ImGuiManager::m_UndoStack.empty() && !ImGuiManager::m_HasPendingUndo);
        snprintf(labelBuffer, sizeof(labelBuffer), "%s##ToolbarUndo", EditorIcons::Undo());
        if (ImGui::Button(labelBuffer))
        {
            ImGuiManager::Undo();
        }
        ImGui::SetItemTooltip("元に戻す (%s)", Shortcut("編集", "元に戻す", "Ctrl+Z"));
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(ImGuiManager::m_RedoStack.empty());
        snprintf(labelBuffer, sizeof(labelBuffer), "%s##ToolbarRedo", EditorIcons::Redo());
        if (ImGui::Button(labelBuffer))
        {
            ImGuiManager::Redo();
        }
        ImGui::SetItemTooltip("やり直し (%s)", Shortcut("編集", "やり直し", "Ctrl+Y"));
        ImGui::EndDisabled();
        ImGui::SameLine();
        // 独自 QOL：選択履歴（戻る / 進む）
        EditorQol::DrawSelectionHistoryButtons();
        VerticalSeparator();
        snprintf(labelBuffer, sizeof(labelBuffer), "%s  %s ▾##ToolbarAdd", EditorIcons::Add(), "追加");
        if (ImGui::Button(labelBuffer))
        {
            ImGui::OpenPopup("##ToolbarAddMenu");
        }
        ImGui::SetItemTooltip("オブジェクトを追加（ビューポート上では Shift+A）");
        if (ImGui::BeginPopup("##ToolbarAddMenu"))
        {
            DrawAddMenuItems();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        snprintf(labelBuffer, sizeof(labelBuffer), "%s  %s", EditorIcons::Search(), "コマンド");
        if (ImGui::Button(labelBuffer))
        {
            OpenCommandPalette();
        }
        ImGui::SetItemTooltip("コマンド検索 (F3)");

        // ---- 中央：再生コントロール
        const bool playing = ProjectManager::IsPlaying();
        const bool paused = ProjectManager::IsPaused();
        const float buttonWidth = ImGui::GetFrameHeight() * 1.6f;
        // ▾ ボタンはアイコン幅＋左右パディングを確保して、グリフが見切れないようにする
        char optionsLabel[64];
        snprintf(optionsLabel, sizeof(optionsLabel), "%s##PlayOptions", EditorIcons::ChevronDown());
        const float optionsWidth = (std::max)(ImGui::GetFrameHeight() * 1.1f,
                                              ImGui::CalcTextSize(optionsLabel, nullptr, true).x +
                                                  ImGui::GetStyle().FramePadding.x * 2.0f + 4.0f * scale);
        // 再生ボタン周りの余白（再生と▾は UE と同様に隣接、その後ろは広めに空ける）
        const float playGap = 10.0f * scale;    // ▾ と一時停止の間
        const float buttonGap = 8.0f * scale;   // 一時停止と停止の間
        const float optionsGap = 2.0f * scale;  // 再生と▾の間
        const float playGroupWidth = buttonWidth * 3.0f + optionsWidth + optionsGap + playGap + buttonGap;
        const float centerX = (ImGui::GetWindowWidth() - playGroupWidth) * 0.5f;
        ImGui::SameLine();
        if (ImGui::GetCursorPosX() < centerX)
        {
            ImGui::SetCursorPosX(centerX);
        }
        {
            const ImVec4 green(0.20f, 0.62f, 0.32f, 1.0f);
            ImVec4 playTextColor = green;
            if (playing && !paused)
            {
                playTextColor = ImVec4(1, 1, 1, 1);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, playTextColor);
            snprintf(labelBuffer, sizeof(labelBuffer), "%s##ToolbarPlay", EditorIcons::Play());
            const char* playTooltip = "再生 (Ctrl+P)";
            if (playing)
            {
                playTooltip = "再開";
            }
            if (ToggleButton(labelBuffer, playing && !paused, playTooltip, ImVec2(buttonWidth, 0.0f)))
            {
                if (!playing)
                {
                    ProjectManager::Play();
                }
                else if (paused)
                {
                    ProjectManager::TogglePause();
                }
            }
            ImGui::PopStyleColor();
            // #12 再生オプション（UE の「︙」と同じ）
            ImGui::SameLine(0.0f, optionsGap);
            ImGui::BeginDisabled(playing);
            if (ImGui::Button(optionsLabel, ImVec2(optionsWidth, 0.0f)))
            {
                ImGui::OpenPopup("##PlayOptionsPopup");
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("再生オプション");
            if (ImGui::BeginPopup("##PlayOptionsPopup"))
            {
                if (ImGui::MenuItem("再生（ゲームカメラ）", Shortcut("再生", "再生", "Alt+P / Ctrl+P")))
                {
                    ProjectManager::Play();
                }
                if (ImGui::MenuItem("シミュレート", Shortcut("再生", "シミュレート", "Alt+S")))
                {
                    ProjectManager::Simulate();
                }
                ImGui::SetItemTooltip("ゲームカメラに切り替えず、エディターカメラのまま実行します（UE の Simulate）");
                if (ImGui::MenuItem("ここから再生", Shortcut("再生", "ここから再生", "")))
                {
                    ProjectManager::PlayFromEditorView();
                }
                ImGui::SetItemTooltip("今のビューポートの視点にゲームカメラを置いて再生します（停止で元に戻ります）");
                const EntityID selected = ImGuiManager::m_SelectedEntity;
                const bool selectedCamera = selected != g_kINVALID_ENTITY && Registry::IsAlive(selected) &&
                                            ComponentManager::HasComponent<CameraComponent>(selected) &&
                                            selected != Camera::GetEditorCameraEntity();
                if (ImGui::MenuItem("選択中のカメラで再生", Shortcut("再生", "選択中のカメラで再生", ""), false,
                                    selectedCamera))
                {
                    ProjectManager::PlayWithCamera(selected);
                }
                if (!selectedCamera)
                {
                    ImGui::SetItemTooltip("アウトライナーでカメラを選ぶと使えます");
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine(0.0f, playGap);
            ImGui::BeginDisabled(!playing);
            snprintf(labelBuffer, sizeof(labelBuffer), "%s##ToolbarPause", EditorIcons::Pause());
            if (ToggleButton(labelBuffer, paused, "一時停止 (Ctrl+Shift+P)", ImVec2(buttonWidth, 0.0f)))
            {
                ProjectManager::TogglePause();
            }
            ImGui::SameLine(0.0f, buttonGap);
            ImVec4 stopTextColor = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            if (playing)
            {
                stopTextColor = EditorPreferences::Error();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, stopTextColor);
            snprintf(labelBuffer, sizeof(labelBuffer), "%s##ToolbarStop", EditorIcons::Stop());
            if (ImGui::Button(labelBuffer, ImVec2(buttonWidth, 0.0f)))
            {
                ProjectManager::Stop();
            }
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("停止 (Esc / Ctrl+P)");
            ImGui::EndDisabled();
            // UE の Eject / Possess（F8）
            if (playing && !ProjectManager::IsSimulating())
            {
                ImGui::SameLine(0.0f, buttonGap);
                const bool ejected = ProjectManager::IsEjected();
                const char* ejectLabel = "Eject##ToolbarEject";
                const char* ejectTooltip = "エディターカメラで自由に見回す (F8)";
                if (ejected)
                {
                    ejectLabel = "Possess##ToolbarEject";
                    ejectTooltip = "プレイヤーのカメラに戻る (F8)";
                }
                if (ToggleButton(ejectLabel, ejected, ejectTooltip))
                {
                    ProjectManager::ToggleEject();
                }
            }
            else if (ProjectManager::IsSimulating())
            {
                ImGui::SameLine(0.0f, buttonGap);
                ImGui::AlignTextToFramePadding();
                ImGui::TextColored(EditorPreferences::Success(), "シミュレート中");
            }
        }

        // ---- 右：表示切替 / 設定
        char lightLabel[64];
        char prefsLabel[64];
        snprintf(lightLabel, sizeof(lightLabel), "%s  %s", EditorIcons::Sun(), "ライト");
        snprintf(prefsLabel, sizeof(prefsLabel), "%s##ToolbarPrefs", EditorIcons::Settings());
        const float rightWidth = ImGui::CalcTextSize(lightLabel).x + ImGui::CalcTextSize(prefsLabel, nullptr, true).x +
                                 ImGui::GetStyle().FramePadding.x * 4.0f + ImGui::GetStyle().ItemSpacing.x;
        const float rightX = ImGui::GetWindowWidth() - rightWidth - 8.0f * scale;
        ImGui::SameLine();
        if (ImGui::GetCursorPosX() < rightX)
        {
            ImGui::SetCursorPosX(rightX);
        }
        if (ToggleButton(lightLabel, ImGuiManager::m_ShowLightDebug, "ライトの可視化"))
        {
            ImGuiManager::m_ShowLightDebug = !ImGuiManager::m_ShowLightDebug;
        }
        ImGui::SameLine();
        if (ImGui::Button(prefsLabel))
        {
            EditorWorkspaceManager::Get().Registry().ShowEditorType("preferences");
        }
        ImGui::SetItemTooltip("エディター設定 (Ctrl+,)");
        ImGui::PopStyleVar();

        // 再生中は UE と同じくツールバーの下端をアクセント色で示す
        if (playing)
        {
            const ImVec2 min = ImGui::GetWindowPos();
            const ImVec2 size = ImGui::GetWindowSize();
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(min.x, min.y + size.y - 2.0f * scale), ImVec2(min.x + size.x, min.y + size.y),
                ImGui::GetColorU32(paused ? EditorPreferences::Warning() : EditorPreferences::Success()));
        }
    }
    ImGui::End();
}

void EditorShell::DrawStatusBar()
{
    auto& prefs = EditorPreferences::Get();
    if (!prefs.ShowStatusBar)
    {
        return;
    }
    const float scale = Scale();
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float height = ImGui::GetTextLineHeight() + 8.0f * scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 4.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * scale, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorPreferences::PanelDark());
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavFocus;
    const bool open = ImGui::BeginViewportSideBar("##EditorStatusBar", viewport, ImGuiDir_Down, height, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (open)
    {
        const ImVec4 dim = EditorPreferences::TextDim();
        // ---- 左：操作ヒント（Blender のステータスバーと同じく状況に応じて変わる）
        const char* hint;
        if (g_Pie.Open)
        {
            hint = "クリック / Z を離す: 決定    右クリック / Esc: キャンセル";
        }
        else if (ImGuizmo::IsUsingAny())
        {
            hint = "Ctrl: スナップを反転    Esc: キャンセル（Ctrl+Z）";
        }
        else if (ProjectManager::IsPlaying())
        {
            hint = ProjectManager::UsesEditorCamera() ? "Esc: 停止   F8: プレイヤーへ戻る   K: 選択の変更を保持   Pause: 一時停止"
                                                      : "Esc: 停止   F8: Eject（エディターカメラ）   Pause: 一時停止";
        }
        else if (ImGuiManager::m_IsSceneViewHovered)
        {
            hint = "クリック: 選択   左ドラッグ: 前後・旋回   右+WASD: 飛行   左右/中: パン   Alt+左: 回転   "
                   "Ctrl+Alt+左: 矩形選択   End: 接地   Ctrl+数字: ブックマーク";
        }
        else
        {
            hint = "F3: コマンド検索   F1: ショートカット   Ctrl+Space: コンテンツドロワー   Shift+Space: パネル最大化";
        }
        // ---- 左端：UE と同じドロワーボタン（Content Drawer / Output Log）と、独自 QOL の変更一覧
        {
            auto& registry = EditorWorkspaceManager::Get().Registry();
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * scale, 0.0f));
            const auto drawerButton = [&](const char* label, const char* id, const char* tooltip) {
                const bool open = registry.IsDrawerOpen(id);
                if (open)
                {
                    ImGui::PushStyleColor(ImGuiCol_Button, EditorPreferences::AccentActive());
                }
                if (ImGui::SmallButton(label))
                {
                    registry.ToggleDrawer(id);
                    EditorWindowRegistry::s_DrawerToggleClicked = true;
                }
                if (open)
                {
                    ImGui::PopStyleColor();
                }
                ImGui::SetItemTooltip("%s", tooltip);
                ImGui::SameLine(0.0f, 4.0f * scale);
            };
            char drawerLabel[96];
            snprintf(drawerLabel, sizeof(drawerLabel), "%s  %s##StatusDrawer", EditorIcons::Folder(), "コンテンツドロワー");
            drawerButton(drawerLabel, "assets", "コンテンツブラウザーを下から一時表示 (Ctrl+Space)");
            snprintf(drawerLabel, sizeof(drawerLabel), "%s  %s##StatusLogDrawer", EditorIcons::ListView(), "出力ログ");
            drawerButton(drawerLabel, "console", "出力ログを下から一時表示");
            const size_t changeCount = ImGuiManager::GetSceneChangeCount();
            char changeLabel[64];
            if (changeCount > 0)
            {
                snprintf(changeLabel, sizeof(changeLabel), "● 変更 %zu##StatusChanges", changeCount);
            }
            else
            {
                snprintf(changeLabel, sizeof(changeLabel), "変更なし##StatusChanges");
            }
            if (changeCount > 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Accent());
            }
            if (ImGui::SmallButton(changeLabel))
            {
                EditorWorkspaceManager::Get().Registry().ShowEditorType("changes");
            }
            if (changeCount > 0)
            {
                ImGui::PopStyleColor();
            }
            ImGui::SetItemTooltip("保存時から変更・追加・削除したオブジェクトの一覧（独自 QOL）");
            ImGui::PopStyleVar();
            ImGui::SameLine(0.0f, 10.0f * scale);
        }
        ImGui::TextColored(dim, "%s", hint);

        // ---- 右：統計
        char stats[384];
        int length = 0;
        const size_t selected = ImGuiManager::m_SelectedEntities.size();
        length += snprintf(stats + length, sizeof(stats) - length, "選択 %zu", selected);
        if (GpuMemoryBudget::Stats.Valid && length < static_cast<int>(sizeof(stats)))
        {
            length += snprintf(stats + length, sizeof(stats) - length, "   VRAM %.2f / %.2f GB",
                               GpuMemoryBudget::Stats.Usage / (1024.0 * 1024.0 * 1024.0),
                               GpuMemoryBudget::Stats.Budget / (1024.0 * 1024.0 * 1024.0));
        }
        if (length < static_cast<int>(sizeof(stats)))
        {
            // #4 ビューポートの統計オーバーレイと同じ内容（品質も含む）をここにまとめる
            length += snprintf(stats + length, sizeof(stats) - length, "   GPU %.2f / %.2f ms   品質 %s   %ux%u",
                               PerformanceGovernor::GetSmoothedGpuMs(), PerformanceGovernor::GetBudgetMs(),
                               PerformanceGovernor::GetTierName(PerformanceGovernor::GetTier()),
                               GraphicsDevice::GetSceneWidth(), GraphicsDevice::GetSceneHeight());
        }
        const float fps = World::GetFrameRate();
        char fpsText[32];
        snprintf(fpsText, sizeof(fpsText), "%.0f FPS", fps);
        // #11 裏で動いている処理（シェーダーのコンパイル / ベイク / サムネイル生成など）
        BackgroundTasks::SetPolled("サムネイルの生成", AssetThumbnailManager::HasPendingVisibleAssets() ? 1 : 0);
        const auto tasks = BackgroundTasks::Snapshot();
        char taskBuffer[160]{};
        if (!tasks.empty())
        {
            static const char* const kSpinner[] = {"◐", "◓", "◑", "◒"};
            const int frame = static_cast<int>(ImGui::GetTime() * 8.0) & 3;
            int total = 0;
            for (const auto& task : tasks)
            {
                total += task.Count;
            }
            if (tasks.size() > 1 || total > 1)
            {
                snprintf(taskBuffer, sizeof(taskBuffer), "%s %s ほか %d 件", kSpinner[frame],
                         tasks.front().Name.c_str(), total - 1);
            }
            else
            {
                snprintf(taskBuffer, sizeof(taskBuffer), "%s %s", kSpinner[frame], tasks.front().Name.c_str());
            }
        }
        float taskWidth = 0.0f;
        if (taskBuffer[0] != '\0')
        {
            taskWidth = ImGui::CalcTextSize(taskBuffer).x + 16.0f * scale;
        }
        const float statsWidth = ImGui::CalcTextSize(stats).x;
        const float fpsWidth = ImGui::CalcTextSize(fpsText).x;
        const float rightStart = ImGui::GetWindowWidth() - statsWidth - fpsWidth - taskWidth - 24.0f * scale;

        // ---- 中央：最新ログ（リビジョンが変わったときだけ文字列を更新する）
        static uint64_t cachedLogRevision = ~0ull;
        static std::string cachedLogText;
        static std::string cachedLogDisplayLine;
        static EditorShell::LogLevel cachedLogLevel = EditorShell::LogLevel::Info;
        {
            std::lock_guard<std::recursive_mutex> lock(ImGuiManager::m_LogMutex);
            if (cachedLogRevision != ImGuiManager::m_LogRevision)
            {
                cachedLogRevision = ImGuiManager::m_LogRevision;
                if (ImGuiManager::m_Logs.empty())
                {
                    cachedLogText.clear();
                    cachedLogDisplayLine.clear();
                    cachedLogLevel = EditorShell::LogLevel::Info;
                }
                else
                {
                    const auto& latest = ImGuiManager::m_Logs.back();
                    cachedLogText = latest.Text;
                    cachedLogLevel = static_cast<EditorShell::LogLevel>(latest.Level);
                    if (latest.Repeat > 1)
                    {
                        char repeatText[24];
                        snprintf(repeatText, sizeof(repeatText), " (×%u)", latest.Repeat);
                        cachedLogDisplayLine = cachedLogText + repeatText;
                    }
                    else
                    {
                        cachedLogDisplayLine = cachedLogText;
                    }
                }
            }
        }
        ImGui::SameLine(0.0f, 24.0f * scale);
        const float logWidth = rightStart - ImGui::GetCursorPosX() - 12.0f * scale;
        if (!cachedLogText.empty() && logWidth > 80.0f * scale)
        {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##StatusLog", ImVec2(logWidth, ImGui::GetTextLineHeight())))
            {
                EditorWorkspaceManager::Get().Registry().ToggleDrawer("console");
                EditorWindowRegistry::s_DrawerToggleClicked = true;
            }
            const bool hovered = ImGui::IsItemHovered();
            ImGui::SetItemTooltip("%s\n(クリックで出力ログを開く)", cachedLogText.c_str());
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImVec4 color = EditorShell::LogLevelColor(cachedLogLevel);
            draw->PushClipRect(start, ImVec2(start.x + logWidth, start.y + ImGui::GetTextLineHeight()), true);
            draw->AddText(start, ImGui::GetColorU32(color), EditorShell::LogLevelIcon(cachedLogLevel));
            ImVec4 textColor = color;
            if (hovered)
            {
                textColor = EditorPreferences::TextColor();
            }
            else if (cachedLogLevel == EditorShell::LogLevel::Info)
            {
                textColor = dim;
            }
            draw->AddText(ImVec2(start.x + 16.0f * scale, start.y), ImGui::GetColorU32(textColor),
                          cachedLogDisplayLine.c_str());
            draw->PopClipRect();
        }

        ImGui::SameLine();
        if (ImGui::GetCursorPosX() < rightStart)
        {
            ImGui::SetCursorPosX(rightStart);
        }
        if (taskBuffer[0] != '\0')
        {
            ImGui::TextColored(EditorPreferences::Accent(), "%s", taskBuffer);
            if (ImGui::IsItemHovered() && ImGui::BeginTooltip())
            {
                ImGui::TextUnformatted("実行中の処理");
                ImGui::Separator();
                for (const auto& task : tasks)
                {
                    ImGui::Text("%s  ×%d", task.Name.c_str(), task.Count);
                }
                ImGui::EndTooltip();
            }
            ImGui::SameLine(0.0f, 16.0f * scale);
        }
        ImGui::TextColored(dim, "%s", stats);
        ImGui::SameLine(0.0f, 12.0f * scale);
        const int target = World::GetTargetFrameRate();
        const ImVec4 fpsColor = fps >= target * 0.97f  ? EditorPreferences::Success()
                                : fps >= target * 0.75f ? EditorPreferences::Warning()
                                                        : EditorPreferences::Error();
        ImGui::TextColored(fpsColor, "%s", fpsText);
    }
    ImGui::End();
}

// ============================================================================ ビューポート
void EditorShell::DrawViewportHeader()
{
    auto& prefs = EditorPreferences::Get();
    const float scale = Scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * scale, 3.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f * scale, 4.0f * scale));

    // ---- #2 左端：投影（パースペクティブ / 正投影）と表示モード（UE の「パースペクティブ」「ライティングあり」）
    {
        const EntityID editorCamera = Camera::GetEditorCameraEntity();
        CameraComponent* camera = ComponentManager::HasComponent<CameraComponent>(editorCamera)
                                      ? &ComponentManager::GetComponentUnchecked<CameraComponent>(editorCamera)
                                      : nullptr;
        const bool ortho = camera && camera->IsOrthographic;
        if (ImGui::Button(ortho ? "正投影 ▾##Projection" : "パースペクティブ ▾##Projection"))
        {
            ImGui::OpenPopup("##ViewportProjection");
        }
        ImGui::SetItemTooltip("投影の切り替え");
        if (ImGui::BeginPopup("##ViewportProjection"))
        {
            if (ImGui::MenuItem("パースペクティブ", nullptr, !ortho, camera != nullptr) && camera)
            {
                camera->IsOrthographic = false;
            }
            if (ImGui::MenuItem("正投影", nullptr, ortho, camera != nullptr) && camera)
            {
                camera->IsOrthographic = true;
                // 今の注視距離で見える範囲に合わせる（切り替えで大きさがほぼ変わらない）
                camera->OrthographicHeight =
                    (std::max)(0.1f, 2.0f * EditorSceneNavigation::PivotDistance() * tanf(camera->Fov * 0.5f));
            }
            if (camera && camera->IsOrthographic)
            {
                ImGui::SetNextItemWidth(160.0f * scale);
                ImGui::DragFloat("表示の高さ", &camera->OrthographicHeight, 0.05f, 0.1f, 10000.0f, "%.2f m",
                                 ImGuiSliderFlags_Logarithmic);
            }
            ImGui::Separator();
            ImGui::TextDisabled("カメラ操作モード");
            {
                using CamMode = UnifiedField::PlanetGlobe::CameraNavigationMode;
                const bool isPlanetCam = UnifiedField::PlanetGlobe::IsPlanetCameraModeEnabled();
                if (ImGui::MenuItem("通常カメラ（ワールド Y 軸）", nullptr, !isPlanetCam))
                {
                    EditorSceneNavigation::SetPlanetCameraMode(CamMode::Standard);
                }
                if (ImGui::MenuItem("地球カメラ（水平追従・倍精度）", nullptr, isPlanetCam))
                {
                    EditorSceneNavigation::SetPlanetCameraMode(CamMode::Planet);
                }
            }
            ImGui::Separator();
            ImGui::TextDisabled("視点");
            DrawViewDirectionItems();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        using EditorPreferences::ViewMode;
        const bool deferred = RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED;
        std::string viewLabel = std::string(EditorPreferences::ViewModeName(prefs.ViewportViewMode));
        if (const auto bracket = viewLabel.find("（"); bracket != std::string::npos)
        {
            viewLabel.resize(bracket); // ボタンには短い名前だけ
        }
        viewLabel += " ▾##ViewMode";
        if (ImGui::Button(viewLabel.c_str()))
        {
            ImGui::OpenPopup("##ViewportViewMode");
        }
        ImGui::SetItemTooltip("表示モード（G-Buffer の確認）");
        if (ImGui::BeginPopup("##ViewportViewMode"))
        {
            for (int i = 0; i < static_cast<int>(ViewMode::Count); ++i)
            {
                const auto mode = static_cast<ViewMode>(i);
                if (ImGui::MenuItem(EditorPreferences::ViewModeName(mode), nullptr,
                                    prefs.ViewportViewMode == mode, i == 0 || deferred))
                {
                    prefs.ViewportViewMode = mode;
                }
            }
            if (!deferred)
            {
                ImGui::Separator();
                ImGui::TextDisabled("G-Buffer の表示はディファード描画のときだけ使えます");
            }
            ImGui::Separator();
            int lumenView = RendererSettings::GetLumenDebugView();
            ImGui::TextDisabled("GI（Lumen）");
            const char* lumenViews[] = {"ライティング", "プローブの範囲", "サーフェスキャッシュの範囲"};
            for (int i = 0; i < 3; ++i)
            {
                if (ImGui::MenuItem(lumenViews[i], nullptr, lumenView == i))
                {
                    RendererSettings::SetLumenDebugView(i);
                }
            }
            ImGui::EndPopup();
        }
        VerticalSeparator();
    }

    // ---- 変形ツール（UE のビューポートツールバーと同じ並び）
    struct Tool
    {
        const char* Icon;
        int Operation;
        const char* Tooltip;
    };
    const Tool tools[] = {{"✋", 3, "ハンド (Q)"}, {"✥", 0, "移動 (W)"}, {"↻", 1, "回転 (E)"}, {"⤢", 2, "スケール (R)"}};
    const float toolWidth = ImGui::GetFrameHeight() * 1.3f;
    for (int i = 0; i < 4; ++i)
    {
        if (i > 0)
        {
            ImGui::SameLine(0.0f, 1.0f);
        }
        ImGui::PushID(i);
        if (ToggleButton(tools[i].Icon, ImGuiManager::m_GizmoOperation == tools[i].Operation, tools[i].Tooltip,
                         ImVec2(toolWidth, 0.0f)))
        {
            ImGuiManager::m_GizmoOperation = tools[i].Operation;
        }
        ImGui::PopID();
    }
    const char* spaceLabel = ImGuiManager::m_GizmoLocalSpace ? "⊙ ローカル" : "⊕ ワールド";
    SameLineIfFits(ImGui::CalcTextSize(spaceLabel).x + 20.0f * scale);
    if (ImGui::Button(spaceLabel))
    {
        ImGuiManager::m_GizmoLocalSpace = !ImGuiManager::m_GizmoLocalSpace;
    }
    ImGui::SetItemTooltip("座標系の切り替え (X)\nスケールは常にローカル");

    // ---- 再生状態（左のツール群の直後）
    if (ProjectManager::IsPlaying())
    {
        const char* state = ProjectManager::IsPaused() ? "❚❚ 一時停止中" : "● 実行中";
        ImGui::SameLine(0.0f, 10.0f * scale);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ProjectManager::IsPaused() ? EditorPreferences::Warning() : EditorPreferences::Success(),
                           "%s", state);
    }

    // ---- 右端：スナップ / 表示 / 追加（UE と同じく右寄せ）
    //  幅は前フレームに測った値を使う（初回は概算）。収まらないときは次の行の右端へ折り返す
    static float rightGroupWidth = 360.0f;
    ImGui::SameLine();
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail < rightGroupWidth)
    {
        ImGui::NewLine();
    }
    const float startX = ImGui::GetCursorPosX() + (std::max)(0.0f, ImGui::GetContentRegionAvail().x - rightGroupWidth);
    ImGui::SetCursorPosX(startX);
    ImGui::BeginGroup();
    if (ProceduralScene::WantsGpuGlobe())
    {
        using CamMode = UnifiedField::PlanetGlobe::CameraNavigationMode;
        const bool isPlanetCam = UnifiedField::PlanetGlobe::IsPlanetCameraModeEnabled();
        const char* modeLabel = "通常カメラ##PlanetCamToggle";
        if (isPlanetCam)
        {
            modeLabel = "地球カメラ##PlanetCamToggle";
        }
        if (ToggleButton(modeLabel, isPlanetCam,
                         "カメラ操作モードの切り替え\n通常: ワールド Y 軸固定\n地球: 地表水平追従・倍精度（赤道対応）"))
        {
            if (isPlanetCam)
            {
                EditorSceneNavigation::SetPlanetCameraMode(CamMode::Standard);
            }
            else
            {
                EditorSceneNavigation::SetPlanetCameraMode(CamMode::Planet);
            }
        }
        ImGui::SameLine();
    }
    // #3 カメラ速度（右ドラッグ中のホイールでも変更）
    if (prefs.ShowViewportSpeed)
    {
        char speedLabel[48];
        snprintf(speedLabel, sizeof(speedLabel), "%s %.2g##CameraSpeed", EditorIcons::Camera(), prefs.EditorCameraSpeed);
        if (ImGui::Button(speedLabel))
        {
            ImGui::OpenPopup("##CameraSpeedPopup");
        }
        ImGui::SetItemTooltip("カメラの移動速度\n右ドラッグ中のマウスホイールでも変更");
        if (ImGui::BeginPopup("##CameraSpeedPopup"))
        {
            ImGui::SetNextItemWidth(180.0f * scale);
            ImGui::SliderFloat("速度", &prefs.EditorCameraSpeed, 0.03125f, 32.0f, "×%.3g", ImGuiSliderFlags_Logarithmic);
            static const float presets[] = {0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};
            for (int i = 0; i < IM_ARRAYSIZE(presets); ++i)
            {
                char item[16];
                snprintf(item, sizeof(item), "×%g", presets[i]);
                if (i > 0)
                {
                    ImGui::SameLine();
                }
                if (ImGui::SmallButton(item))
                {
                    prefs.EditorCameraSpeed = presets[i];
                }
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    }
    SnapControl("SnapT", "⊞", prefs.Snap.Translate, prefs.Snap.TranslateStep, kTranslateSteps,
                IM_ARRAYSIZE(kTranslateSteps), "%.2f", "移動スナップ（Ctrl で反転）");
    ImGui::SameLine();
    SnapControl("SnapR", "∠", prefs.Snap.Rotate, prefs.Snap.RotateStep, kRotateSteps, IM_ARRAYSIZE(kRotateSteps),
                "%.0f°", "回転スナップ（Ctrl で反転）");
    ImGui::SameLine();
    SnapControl("SnapS", "⇲", prefs.Snap.Scale, prefs.Snap.ScaleStep, kScaleSteps, IM_ARRAYSIZE(kScaleSteps), "%.2f",
                "スケールスナップ（Ctrl で反転）");
    ImGui::SameLine(0.0f, 8.0f * scale);
    if (ImGui::Button("表示 ▾"))
    {
        ImGui::OpenPopup("##ViewportViewMenu");
    }
    if (ImGui::BeginPopup("##ViewportViewMenu"))
    {
        DrawViewMenuItems();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("追加 ▾"))
    {
        ImGui::OpenPopup("##ViewportAddMenuButton");
    }
    ImGui::SetItemTooltip("Shift+A");
    if (ImGui::BeginPopup("##ViewportAddMenuButton"))
    {
        DrawAddMenuItems();
        ImGui::EndPopup();
    }
    ImGui::EndGroup();
    rightGroupWidth = ImGui::GetItemRectSize().x;
    ImGui::PopStyleVar(2);
}

const float* EditorShell::GizmoSnap(int gizmoOperation)
{
    const auto& snap = EditorPreferences::Get().Snap;
    const bool invert = ImGui::GetIO().KeyCtrl; // Blender と同じく Ctrl で一時的に反転
    switch (gizmoOperation)
    {
        case 0:
            if (snap.Translate != invert)
            {
                g_SnapValues[0] = g_SnapValues[1] = g_SnapValues[2] = snap.TranslateStep;
                return g_SnapValues;
            }
            break;
        case 1:
            if (snap.Rotate != invert)
            {
                g_SnapValues[0] = g_SnapValues[1] = g_SnapValues[2] = snap.RotateStep;
                return g_SnapValues;
            }
            break;
        case 2:
            if (snap.Scale != invert)
            {
                g_SnapValues[0] = g_SnapValues[1] = g_SnapValues[2] = snap.ScaleStep;
                return g_SnapValues;
            }
            break;
        default:
            break;
    }
    return nullptr;
}

void EditorShell::SetViewDirection(float forwardX, float forwardY, float forwardZ)
{
    EntityID cameraEntity;
    if (!EditorCamera(cameraEntity))
    {
        return;
    }
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
    const float length = sqrtf(forwardX * forwardX + forwardY * forwardY + forwardZ * forwardZ);
    if (length < 1e-5f)
    {
        return;
    }
    forwardX /= length;
    forwardY /= length;
    forwardZ /= length;
    auto& animation = g_ViewAnimation;
    animation.Distance = (std::max)(EditorSceneNavigation::PivotDistance(), 0.5f);
    const XMVECTOR eye = XMLoadFloat3(&transform.Position);
    XMStoreFloat3(&animation.Pivot,
                  XMVectorAdd(eye, XMVectorScale(EditorSceneNavigation::ForwardOf(transform), animation.Distance)));
    animation.FromPitch = transform.Rotation.x;
    animation.FromYaw = transform.Rotation.y;
    // forward = (cos p * sin y, -sin p, cos p * cos y)（EditorSceneNavigation::ForwardOf と同じ規約）
    animation.ToPitch = (std::clamp)(asinf((std::clamp)(-forwardY, -1.0f, 1.0f)), -XM_PIDIV2 + 0.01f, XM_PIDIV2 - 0.01f);
    animation.ToYaw = (fabsf(forwardX) + fabsf(forwardZ) < 1e-4f) ? transform.Rotation.y : atan2f(forwardX, forwardZ);
    while (animation.ToYaw - animation.FromYaw > XM_PI)
    {
        animation.ToYaw -= XM_2PI;
    }
    while (animation.ToYaw - animation.FromYaw < -XM_PI)
    {
        animation.ToYaw += XM_2PI;
    }
    animation.Time = 0.0f;
    animation.Active = true;
    EditorSceneNavigation::Focus().Active = false;
}

bool EditorShell::DrawNavigationGizmo(ImDrawList* drawList, ImVec2 imageMin, ImVec2 imageSize)
{
    const float scale = Scale();
    const float radius = 44.0f * scale;
    EntityID cameraEntity;
    if (!EditorPreferences::Get().ShowNavigationGizmo || !drawList || imageSize.x < radius * 4.0f ||
        imageSize.y < radius * 3.0f || !EditorCamera(cameraEntity))
    {
        g_NavPressedAxis = -1;
        return false;
    }
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity);
    const ImVec2 center(imageMin.x + imageSize.x - radius - 10.0f * scale, imageMin.y + radius + 10.0f * scale);

    XMFLOAT4X4 basis;
    XMStoreFloat4x4(&basis, XMMatrixRotationRollPitchYaw(transform.Rotation.x, transform.Rotation.y, 0.0f));
    const float right[3] = {basis._11, basis._12, basis._13};
    const float up[3] = {basis._21, basis._22, basis._23};
    const float forward[3] = {basis._31, basis._32, basis._33};

    struct AxisItem
    {
        int Axis;
        float Sign;
        ImVec2 Position;
        float Depth;
    };
    AxisItem items[6];
    for (int axis = 0; axis < 3; ++axis)
    {
        for (int s = 0; s < 2; ++s)
        {
            const float sign = s == 0 ? 1.0f : -1.0f;
            AxisItem& item = items[axis * 2 + s];
            item.Axis = axis;
            item.Sign = sign;
            item.Position = ImVec2(center.x + sign * right[axis] * radius * 0.72f,
                                   center.y - sign * up[axis] * radius * 0.72f);
            item.Depth = sign * forward[axis];
        }
    }

    // InvisibleButton でマウスを確保する（ウィンドウ移動・ピッキング・カメラ操作と競合させない）
    // 注意：InvisibleButton の後でカーソルを戻すと、アイテムなしでカーソルを動かしたことになり
    // ImGui 1.92 の「SetCursorPos()/SetCursorScreenPos() to extend window boundaries」エラーになる。
    // 呼び出し側（シーンビュー）は以降カーソルを使わないので、元に戻さない。
    // 修正：ボタンは常に置かず、カーソルが円の中にあるとき（またはドラッグ中）だけ置く。
    // 以前は常に四角いボタンを置いていたため、その範囲（とホバー履歴）が ImGuizmo の
    // 「他のアイテムがホバーされていない」判定を妨げ、右上付近でギズモを掴めないことがあった。
    static bool navActiveLastFrame = false;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const float dx = mouse.x - center.x;
    const float dy = mouse.y - center.y;
    const bool inDisk = dx * dx + dy * dy <= radius * radius;
    bool hovered = false;
    bool active = false;
    bool activated = false;
    bool deactivated = false;
    if ((inDisk && !ImGuizmo::IsUsingAny()) || navActiveLastFrame)
    {
        ImGui::SetCursorScreenPos(ImVec2(center.x - radius, center.y - radius));
        ImGui::InvisibleButton("##NavigationGizmo", ImVec2(radius * 2.0f, radius * 2.0f));
        hovered = ImGui::IsItemHovered() && inDisk;
        active = ImGui::IsItemActive();
        activated = ImGui::IsItemActivated();
        deactivated = ImGui::IsItemDeactivated();
    }
    navActiveLastFrame = active;

    const float bubble = 9.0f * scale;
    int hoveredItem = -1;
    // 修正：以前は !active の条件があり、押した瞬間（activated のフレームは active も true）に
    // hoveredItem が常に -1 になって g_NavPressedAxis が設定されず、クリックで視点が切り替わらなかった。
    // ドラッグ中（オービット）はハイライトしない
    if (hovered && !(active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)))
    {
        float bestDepth = 1e9f;
        for (int i = 0; i < 6; ++i)
        {
            const float ix = mouse.x - items[i].Position.x;
            const float iy = mouse.y - items[i].Position.y;
            if (ix * ix + iy * iy <= bubble * bubble && items[i].Depth < bestDepth)
            {
                bestDepth = items[i].Depth;
                hoveredItem = i;
            }
        }
    }
    if (activated)
    {
        g_NavPressedAxis = hoveredItem;
    }
    if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f))
    {
        g_NavPressedAxis = -1;
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        if (delta.x != 0.0f || delta.y != 0.0f)
        {
            OrbitEditorCamera(delta.x * 0.008f, delta.y * 0.008f);
        }
    }
    if (deactivated && g_NavPressedAxis >= 0 && inDisk)
    {
        const AxisItem& item = items[g_NavPressedAxis];
        float direction[3] = {0.0f, 0.0f, 0.0f};
        direction[item.Axis] = -item.Sign; // 軸の側から中心を見る
        SetViewDirection(direction[0], direction[1], direction[2]);
        g_NavPressedAxis = -1;
    }

    if (hovered || active)
    {
        drawList->AddCircleFilled(center, radius, IM_COL32(255, 255, 255, active ? 36 : 22), 48);
    }
    int order[6] = {0, 1, 2, 3, 4, 5};
    std::sort(std::begin(order), std::end(order), [&](int a, int b) { return items[a].Depth > items[b].Depth; });
    static const char* kLabels[] = {"X", "Y", "Z"};
    for (int index : order)
    {
        const AxisItem& item = items[index];
        const bool positive = item.Sign > 0.0f;
        const float facing = 0.65f + 0.35f * (1.0f - (item.Depth + 1.0f) * 0.5f); // 手前ほど明るい
        const ImU32 color = EditorPreferences::AxisColor(item.Axis, facing);
        if (positive)
        {
            drawList->AddLine(center, item.Position, color, 2.0f * scale);
            drawList->AddCircleFilled(item.Position, bubble, color, 20);
            const ImVec2 labelSize = ImGui::CalcTextSize(kLabels[item.Axis]);
            drawList->AddText(ImVec2(item.Position.x - labelSize.x * 0.5f, item.Position.y - labelSize.y * 0.5f),
                              IM_COL32(20, 20, 20, 255), kLabels[item.Axis]);
        }
        else
        {
            drawList->AddCircleFilled(item.Position, bubble * 0.8f, EditorPreferences::AxisColor(item.Axis, 0.30f), 20);
            drawList->AddCircle(item.Position, bubble * 0.8f, color, 20, 1.5f * scale);
        }
        if (index == hoveredItem)
        {
            drawList->AddCircle(item.Position, bubble + 2.0f * scale, IM_COL32(255, 255, 255, 230), 20, 2.0f * scale);
        }
    }
    if (hoveredItem >= 0)
    {
        static const char* kViewNames[3][2] = {{"右", "左"}, {"上", "下"}, {"背面", "正面"}};
        const AxisItem& item = items[hoveredItem];
        ImGui::SetTooltip("%s から見る", kViewNames[item.Axis][item.Sign > 0.0f ? 0 : 1]);
    }
    return hovered || active;
}

bool EditorShell::IsPieOpen()
{
    return g_Pie.Open;
}

void EditorShell::UpdateViewportInteractions()
{
    UpdateViewAnimation();

    ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGuiManager::m_IsSceneViewHovered;
    const bool canUseKeys = hovered && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
                            !ImGui::IsMouseDown(ImGuiMouseButton_Right) && !ImGuizmo::IsUsingAny() && !g_Pie.Open;
    if (canUseKeys)
    {
        const bool editing = !ProjectManager::IsPlaying();
        if (editing && io.KeyShift && !io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_A, false))
        {
            g_OpenViewportAddMenu = true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad1, false))
        {
            SetViewDirection(0.0f, 0.0f, io.KeyCtrl ? -1.0f : 1.0f);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad3, false))
        {
            SetViewDirection(io.KeyCtrl ? 1.0f : -1.0f, 0.0f, 0.0f);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad7, false))
        {
            SetViewDirection(0.0f, io.KeyCtrl ? 1.0f : -1.0f, 0.0f);
        }
        if (ImGui::IsKeyPressed(ImGuiKey_KeypadDecimal, false))
        {
            EditorSceneNavigation::FocusOn(ImGuiManager::m_SelectedEntity);
        }
        if (editing && !io.KeyShift && !io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_Z, false))
        {
            g_Pie = {};
            g_Pie.Open = true;
            g_Pie.Center = io.MousePos;
            g_Pie.OpenTime = ImGui::GetTime();
        }
    }

    if (!g_Pie.Open)
    {
        return;
    }

    // ---- パイメニュー（Blender 風：長押しで選んで離す / タップで開いたままクリック）
    // パイ表示中はシーンのピッキング・カメラ操作・ギズモを止める
    ImGuiManager::m_IsSceneViewHovered = false;
    ImGuiManager::m_SceneGizmoCapturesMouse = true;

    struct PieItem
    {
        const char* Icon;
        const char* Label;
        bool Active;
    };
    const auto& snap = EditorPreferences::Get().Snap;
    const PieItem items[8] = {
        {"↻", "回転", ImGuiManager::m_GizmoOperation == 1},                                          // 右
        {"☀", "ライト可視化", ImGuiManager::m_ShowLightDebug},                                       // 右下
        {"⤢", "スケール", ImGuiManager::m_GizmoOperation == 2},                                      // 下
        {"◎", "フォーカス", false},                                                                    // 左下
        {"✋", "ハンド", ImGuiManager::m_GizmoOperation == 3},                                        // 左
        {ImGuiManager::m_GizmoLocalSpace ? "⊙" : "⊕", ImGuiManager::m_GizmoLocalSpace ? "ローカル" : "ワールド",
         false},                                                                                       // 左上
        {"✥", "移動", ImGuiManager::m_GizmoOperation == 0},                                          // 上
        {"⊞", "スナップ", snap.Translate || snap.Rotate || snap.Scale},                                // 右上
    };

    const float scale = Scale();
    const float deadZone = 22.0f * scale;
    const float itemRadius = 112.0f * scale;
    const ImVec2 delta(io.MousePos.x - g_Pie.Center.x, io.MousePos.y - g_Pie.Center.y);
    const float distance = sqrtf(delta.x * delta.x + delta.y * delta.y);
    g_Pie.Hovered = -1;
    if (distance > deadZone)
    {
        float angle = atan2f(delta.y, delta.x); // 0 = 右、時計回り（画面座標）
        if (angle < 0.0f)
        {
            angle += XM_2PI;
        }
        g_Pie.Hovered = static_cast<int>(floorf(angle / (XM_2PI / 8.0f) + 0.5f)) % 8;
    }

    bool confirm = false;
    bool cancel = false;
    if (ImGui::IsKeyReleased(ImGuiKey_Z))
    {
        if (g_Pie.Hovered >= 0)
        {
            confirm = true;
        }
        else if (ImGui::GetTime() - g_Pie.OpenTime < 0.35)
        {
            g_Pie.Sticky = true;
        }
        else
        {
            cancel = true;
        }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        (g_Pie.Hovered >= 0 ? confirm : cancel) = true;
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        cancel = true;
    }

    // ---- 描画
    ImDrawList* draw = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
    const ImU32 ring = ImGui::GetColorU32(WithAlpha(EditorPreferences::PanelDark(), 0.9f));
    draw->AddCircleFilled(g_Pie.Center, deadZone, ring, 32);
    draw->AddCircle(g_Pie.Center, deadZone, ImGui::GetColorU32(ImGuiCol_Border), 32, 2.0f * scale);
    if (g_Pie.Hovered >= 0)
    {
        const float angle = g_Pie.Hovered * (XM_2PI / 8.0f);
        draw->PathArcTo(g_Pie.Center, deadZone - 2.0f * scale, angle - 0.35f, angle + 0.35f, 12);
        draw->PathStroke(EditorPreferences::AccentU32(), 0, 4.0f * scale);
    }
    for (int i = 0; i < 8; ++i)
    {
        const float angle = i * (XM_2PI / 8.0f);
        const ImVec2 anchor(g_Pie.Center.x + cosf(angle) * itemRadius, g_Pie.Center.y + sinf(angle) * itemRadius);
        char label[64];
        snprintf(label, sizeof(label), "%s  %s", items[i].Icon, items[i].Label);
        const ImVec2 textSize = ImGui::CalcTextSize(label);
        const ImVec2 padding(10.0f * scale, 6.0f * scale);
        const ImVec2 min(anchor.x - textSize.x * 0.5f - padding.x, anchor.y - textSize.y * 0.5f - padding.y);
        const ImVec2 max(anchor.x + textSize.x * 0.5f + padding.x, anchor.y + textSize.y * 0.5f + padding.y);
        const bool hot = i == g_Pie.Hovered;
        ImVec4 background = hot ? EditorPreferences::Accent() : EditorPreferences::PanelDark();
        background.w = hot ? 1.0f : 0.94f;
        draw->AddRectFilled(ImVec2(min.x + 2.0f, min.y + 3.0f), ImVec2(max.x + 2.0f, max.y + 3.0f),
                            IM_COL32(0, 0, 0, 80), 12.0f * scale);
        draw->AddRectFilled(min, max, ImGui::GetColorU32(background), 12.0f * scale);
        if (items[i].Active && !hot)
        {
            draw->AddRect(min, max, EditorPreferences::AccentU32(), 12.0f * scale, 0, 1.5f * scale);
        }
        draw->AddText(ImVec2(min.x + padding.x, min.y + padding.y),
                      hot ? IM_COL32(255, 255, 255, 255) : ImGui::GetColorU32(ImGuiCol_Text), label);
    }

    if (confirm && g_Pie.Hovered >= 0)
    {
        switch (g_Pie.Hovered)
        {
            case 0:
                ImGuiManager::m_GizmoOperation = 1;
                break;
            case 1:
                ImGuiManager::m_ShowLightDebug = !ImGuiManager::m_ShowLightDebug;
                break;
            case 2:
                ImGuiManager::m_GizmoOperation = 2;
                break;
            case 3:
                EditorSceneNavigation::FocusOn(ImGuiManager::m_SelectedEntity);
                break;
            case 4:
                ImGuiManager::m_GizmoOperation = 3;
                break;
            case 5:
                ImGuiManager::m_GizmoLocalSpace = !ImGuiManager::m_GizmoLocalSpace;
                break;
            case 6:
                ImGuiManager::m_GizmoOperation = 0;
                break;
            case 7: {
                auto& snapSettings = EditorPreferences::Get().Snap;
                const bool enable = !(snapSettings.Translate || snapSettings.Rotate || snapSettings.Scale);
                snapSettings.Translate = snapSettings.Rotate = snapSettings.Scale = enable;
                break;
            }
            default:
                break;
        }
    }
    if (confirm || cancel)
    {
        g_Pie = {};
    }
}

void EditorShell::DrawOverlays()
{
    DrawCommandPalette();

    if (g_OpenViewportAddMenu)
    {
        ImGui::OpenPopup("##ViewportAddMenu");
        g_OpenViewportAddMenu = false;
    }
    if (ImGui::BeginPopup("##ViewportAddMenu"))
    {
        ImGui::TextDisabled("追加");
        ImGui::Separator();
        DrawAddMenuItems();
        ImGui::EndPopup();
    }

    DrawShortcutHelp();
    DrawToasts();

    if (g_DeferredCommand)
    {
        auto command = std::move(g_DeferredCommand);
        g_DeferredCommand = nullptr;
        command();
    }
}

// ============================================================================ Undo History / 設定
void EditorShell::DrawHistoryWindow()
{
    ImGui::SetNextWindowSize(ImVec2(320.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("Undo History", &ImGuiManager::m_ShowHistoryWindow))
    {
        ImGui::End();
        return;
    }
    auto label = [](const std::vector<ImGuiManager::EntitySnapshot>& group) {
        if (group.empty())
        {
            return std::string("（空）");
        }
        const auto& first = group.front();
        std::string name;
        if (first.HasName)
        {
            name = first.Name.Name;
        }
        else if (Registry::IsAlive(first.Entity))
        {
            name = ImGuiManager::GetEntityDisplayName(first.Entity);
        }
        else
        {
            name = "#" + std::to_string(first.Entity);
        }
        std::string result = (first.WasAlive ? "編集  " : "作成  ") + name;
        if (group.size() > 1)
        {
            result += "  ほか " + std::to_string(group.size() - 1) + " 件";
        }
        return result;
    };

    auto& undo = ImGuiManager::m_UndoStack;
    auto& redo = ImGuiManager::m_RedoStack;
    ImGui::BeginDisabled(undo.empty());
    if (ImGui::Button("↶ 元に戻す"))
    {
        ImGuiManager::Undo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(redo.empty());
    if (ImGui::Button("↷ やり直し"))
    {
        ImGuiManager::Redo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%zu / %d", undo.size(), EditorPreferences::Get().UndoLimit);
    ImGui::Separator();

    int undoSteps = 0;
    int redoSteps = 0;
    ImGui::BeginChild("##HistoryList");
    if (ImGui::Selectable("◇  初期状態（保持している最古）", undo.empty()))
    {
        undoSteps = static_cast<int>(undo.size());
    }
    for (size_t i = 0; i < undo.size(); ++i)
    {
        ImGui::PushID(static_cast<int>(i));
        const bool current = i + 1 == undo.size();
        const std::string text = std::to_string(i + 1) + ".  " + label(undo[i]);
        if (current)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::AccentHovered());
        }
        if (ImGui::Selectable(text.c_str(), current))
        {
            undoSteps = static_cast<int>(undo.size() - 1 - i);
        }
        if (current)
        {
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
    if (!redo.empty())
    {
        ImGui::SeparatorText("やり直し可能");
        for (size_t d = 0; d < redo.size(); ++d)
        {
            const size_t index = redo.size() - 1 - d;
            ImGui::PushID(static_cast<int>(10000 + d));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            const std::string text = "↷  " + label(redo[index]);
            if (ImGui::Selectable(text.c_str(), false))
            {
                redoSteps = static_cast<int>(d + 1);
            }
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::End();

    for (int i = 0; i < undoSteps; ++i)
    {
        ImGuiManager::Undo();
    }
    for (int i = 0; i < redoSteps; ++i)
    {
        ImGuiManager::Redo();
    }
}

void EditorShell::DrawPreferencesWindow()
{
    ImGui::SetNextWindowSize(ImVec2(520.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("エディター設定", &ImGuiManager::m_ShowPreferencesWindow))
    {
        ImGui::End();
        return;
    }
    EditorPreferences::DrawPreferencesContent();
    ImGui::End();
}



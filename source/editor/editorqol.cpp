#include "pch.h"
#include "editorqol.h"
#include "imguimanager.h"
#include "editorpreferences.h"
#include "editorscenenavigation.h"
#include "editorwidgets.h"
#include "editorworkspace.h"
#include "editorshell.h"
#include "projectmanager.h"
#include "camera.h"
#include "sun.h"
#include "world.h"
#include "gpuscene/gpuscenechanges.h"
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    // ======================================================================== コンポーネントの型消去アクセス
    //  Details の各項目のポインタが、主選択のどのコンポーネントのどのオフセットにあるかを調べる。
    //  扱うのは float / int / bool の配列だけ（memcpy で安全に複製できる値）
    struct ComponentAccess
    {
        const char* Id;    // ピン留めの保存キー
        const char* Label; // 表示名
        void* (*Get)(EntityID);
        size_t Size;
        const unsigned char* (*Default)();
    };

    template <typename T> ComponentAccess MakeAccess(const char* id, const char* label)
    {
        return {id, label,
                [](EntityID entity) -> void* {
                    return Registry::IsAlive(entity) && ComponentManager::HasComponent<T>(entity)
                               ? static_cast<void*>(&ComponentManager::GetComponentUnchecked<T>(entity))
                               : nullptr;
                },
                sizeof(T),
                []() -> const unsigned char* {
                    static const T instance{};
                    return reinterpret_cast<const unsigned char*>(&instance);
                }};
    }

    const std::vector<ComponentAccess>& Components()
    {
        static const std::vector<ComponentAccess> list = {
            MakeAccess<TransformComponent>("transform", "トランスフォーム"),
            MakeAccess<LightComponent>("light", "ライト"),
            MakeAccess<SunComponent>("sun", "太陽光"),
            MakeAccess<MaterialComponent>("material", "マテリアル"),
            MakeAccess<CameraComponent>("camera", "カメラ"),
            MakeAccess<PostProcessComponent>("postProcess", "ポストプロセス"),
            MakeAccess<PhysicsComponent>("physics", "物理"),
            MakeAccess<ProceduralMotionComponent>("motion", "プロシージャルモーション"),
            MakeAccess<GeometryGraphComponent>("geometryGraph", "ジオメトリグラフ"),
            MakeAccess<NiagaraComponent>("niagara", "Niagara"),
            MakeAccess<ScriptComponent>("script", "UNA スクリプト"),
            MakeAccess<TimelineComponent>("timeline", "タイムライン"),
            MakeAccess<AABBComponent>("aabb", "AABB"),
            MakeAccess<PlaneChunkComponent>("planeChunks", "地形チャンク"),
            MakeAccess<ProceduralTerrainComponent>("terrain", "地形"),
            MakeAccess<SpriteComponent>("sprite", "スプライト"),
            MakeAccess<MoveComponent>("move", "移動"),
            MakeAccess<LODComponent>("lod", "LOD"),
            MakeAccess<AnimationModelComponent>("animationModel", "アニメーションモデル"),
            MakeAccess<StaticModelComponent>("staticModel", "スタティックモデル"),
            MakeAccess<MeshComponent>("mesh", "メッシュ"),
        };
        return list;
    }

    const ComponentAccess* FindAccess(const std::string& id)
    {
        for (const auto& access : Components())
        {
            if (id == access.Id)
            {
                return &access;
            }
        }
        return nullptr;
    }

    size_t ValueBytes(EditorQol::PropertyKind kind, int components)
    {
        switch (kind)
        {
            case EditorQol::PropertyKind::Checkbox:
                return sizeof(bool);
            case EditorQol::PropertyKind::DragInt:
            case EditorQol::PropertyKind::SliderInt:
                return sizeof(int) * components;
            case EditorQol::PropertyKind::Color3:
                return sizeof(float) * 3;
            case EditorQol::PropertyKind::Color4:
                return sizeof(float) * 4;
            default:
                return sizeof(float) * components;
        }
    }

    // ポインタが entity のどのコンポーネントの中にあるか
    bool Resolve(EntityID entity, const void* data, size_t bytes, const ComponentAccess*& outAccess, size_t& outOffset)
    {
        const auto* pointer = static_cast<const unsigned char*>(data);
        for (const auto& access : Components())
        {
            const auto* base = static_cast<const unsigned char*>(access.Get(entity));
            if (base && pointer >= base && pointer + bytes <= base + access.Size)
            {
                outAccess = &access;
                outOffset = static_cast<size_t>(pointer - base);
                return true;
            }
        }
        return false;
    }

    std::string VisibleLabel(const char* label)
    {
        std::string text = label ? label : "";
        if (const size_t hidden = text.find("##"); hidden != std::string::npos)
        {
            text.resize(hidden);
        }
        return text;
    }

    // 値を書き換えたエンティティの後処理（Details の各処理が自分の主選択に対して行うことの共通部分）
    void AfterValueEdit(EntityID entity, const ComponentAccess& access)
    {
        if (!Registry::IsAlive(entity))
        {
            return;
        }
        if (ComponentManager::HasComponent<TransformComponent>(entity))
        {
            ComponentManager::GetComponentUnchecked<TransformComponent>(entity).IsDirty = true;
        }
        if (std::strcmp(access.Id, "sun") == 0 && ComponentManager::HasComponent<SunComponent>(entity))
        {
            Sun::Sync(entity);
        }
        else if (std::strcmp(access.Id, "light") == 0 || std::strcmp(access.Id, "transform") == 0)
        {
            EditorWidgets::ApplyLightEntityToRuntime(entity);
        }
        GpuSceneChanges::Notify(entity);
    }

    // ======================================================================== Details の状態
    EntityID g_DetailsEntity = g_kINVALID_ENTITY;
    bool g_DetailsActive = false;

    // ======================================================================== ピン留め
    struct Pin
    {
        std::string Component;
        size_t Offset = 0;
        size_t ComponentSize = 0; // 構造体の大きさが変わったら（ビルドで配置が変わったら）使わない
        EditorQol::PropertyKind Kind = EditorQol::PropertyKind::DragFloat;
        int Components = 1;
        std::string Label;
        float Speed = 1.0f;
        float Min = 0.0f;
        float Max = 0.0f;
        std::string Format;
        int Flags = 0;
    };

    std::vector<Pin> g_Pins;
    bool g_PinsLoaded = false;
    bool g_ShowViewportPins = true;
    const char* kPinsPath = "Save/editor_pins.cfg";

    Pin* FindPin(const std::string& component, size_t offset, EditorQol::PropertyKind kind)
    {
        for (auto& pin : g_Pins)
        {
            if (pin.Component == component && pin.Offset == offset && pin.Kind == kind)
            {
                return &pin;
            }
        }
        return nullptr;
    }

    std::string Sanitize(std::string text)
    {
        std::replace(text.begin(), text.end(), '\t', ' ');
        std::replace(text.begin(), text.end(), '\n', ' ');
        std::replace(text.begin(), text.end(), '\r', ' ');
        return text;
    }

    void SavePins()
    {
        std::filesystem::create_directories("Save");
        std::ofstream out(kPinsPath, std::ios::binary | std::ios::trunc);
        if (!out)
        {
            return;
        }
        out << "viewport\t" << (g_ShowViewportPins ? 1 : 0) << "\n";
        for (const auto& pin : g_Pins)
        {
            out << "pin\t" << pin.Component << '\t' << pin.Offset << '\t' << pin.ComponentSize << '\t'
                << static_cast<int>(pin.Kind) << '\t' << pin.Components << '\t' << pin.Speed << '\t' << pin.Min << '\t'
                << pin.Max << '\t' << pin.Flags << '\t' << Sanitize(pin.Format) << '\t' << Sanitize(pin.Label) << "\n";
        }
    }

    void LoadPins()
    {
        if (g_PinsLoaded)
        {
            return;
        }
        g_PinsLoaded = true;
        std::ifstream in(kPinsPath, std::ios::binary);
        std::string line;
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            std::vector<std::string> fields;
            std::stringstream stream(line);
            std::string field;
            while (std::getline(stream, field, '\t'))
            {
                fields.push_back(field);
            }
            try
            {
                if (fields.size() == 2 && fields[0] == "viewport")
                {
                    g_ShowViewportPins = fields[1] != "0";
                }
                else if (fields.size() == 12 && fields[0] == "pin")
                {
                    Pin pin;
                    pin.Component = fields[1];
                    pin.Offset = std::stoull(fields[2]);
                    pin.ComponentSize = std::stoull(fields[3]);
                    pin.Kind = static_cast<EditorQol::PropertyKind>(std::stoi(fields[4]));
                    pin.Components = std::clamp(std::stoi(fields[5]), 1, 4);
                    pin.Speed = std::stof(fields[6]);
                    pin.Min = std::stof(fields[7]);
                    pin.Max = std::stof(fields[8]);
                    pin.Flags = std::stoi(fields[9]);
                    pin.Format = fields[10];
                    pin.Label = fields[11];
                    const ComponentAccess* access = FindAccess(pin.Component);
                    // 構造体の大きさが変わっていたら、オフセットが別の項目を指すおそれがあるので捨てる
                    if (access && access->Size == pin.ComponentSize &&
                        pin.Offset + ValueBytes(pin.Kind, pin.Components) <= access->Size)
                    {
                        g_Pins.push_back(std::move(pin));
                    }
                }
            }
            catch (...)
            {
                // 壊れた行は読み飛ばす
            }
        }
    }

    // ピン留めした項目を 1 つ描く。値を変えたら true
    bool DrawPinWidget(const Pin& pin, void* data)
    {
        const std::string label = pin.Label + "##Pin" + pin.Component + std::to_string(pin.Offset);
        const char* format = pin.Format.empty() ? nullptr : pin.Format.c_str();
        switch (pin.Kind)
        {
            case EditorQol::PropertyKind::DragFloat:
                return ImGui::DragScalarN(label.c_str(), ImGuiDataType_Float, data, pin.Components, pin.Speed,
                                          pin.Min < pin.Max ? &pin.Min : nullptr,
                                          pin.Min < pin.Max ? &pin.Max : nullptr, format ? format : "%.3f",
                                          pin.Flags);
            case EditorQol::PropertyKind::SliderFloat:
                return ImGui::SliderScalarN(label.c_str(), ImGuiDataType_Float, data, pin.Components, &pin.Min,
                                            &pin.Max, format ? format : "%.3f", pin.Flags);
            case EditorQol::PropertyKind::DragInt:
            {
                const int minValue = static_cast<int>(pin.Min);
                const int maxValue = static_cast<int>(pin.Max);
                return ImGui::DragScalarN(label.c_str(), ImGuiDataType_S32, data, pin.Components, pin.Speed,
                                          minValue < maxValue ? &minValue : nullptr,
                                          minValue < maxValue ? &maxValue : nullptr, format ? format : "%d",
                                          pin.Flags);
            }
            case EditorQol::PropertyKind::SliderInt:
            {
                const int minValue = static_cast<int>(pin.Min);
                const int maxValue = static_cast<int>(pin.Max);
                return ImGui::SliderScalarN(label.c_str(), ImGuiDataType_S32, data, pin.Components, &minValue,
                                            &maxValue, format ? format : "%d", pin.Flags);
            }
            case EditorQol::PropertyKind::Checkbox:
                return ImGui::Checkbox(label.c_str(), static_cast<bool*>(data));
            case EditorQol::PropertyKind::Color3:
                return ImGui::ColorEdit3(label.c_str(), static_cast<float*>(data), pin.Flags);
            case EditorQol::PropertyKind::Color4:
                return ImGui::ColorEdit4(label.c_str(), static_cast<float*>(data), pin.Flags);
            case EditorQol::PropertyKind::SliderAngle:
                return ImGui::SliderAngle(label.c_str(), static_cast<float*>(data), pin.Min, pin.Max,
                                          format ? format : "%.0f deg", pin.Flags);
        }
        return false;
    }

    // 選択中のエンティティについて、ピン留めした項目をまとめて描く（Details とビューポートで共用）
    // 戻り値：描いた項目の数
} // namespace

int EditorQol::DrawPinnedWidgets(EntityID entity, const char* scope)
{
    if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity))
    {
        return 0;
    }
    int drawn = 0;
    size_t removeIndex = SIZE_MAX;
    ImGui::PushID(scope);
    for (size_t index = 0; index < g_Pins.size(); ++index)
    {
        const Pin& pin = g_Pins[index];
        const ComponentAccess* access = FindAccess(pin.Component);
        void* base = access ? access->Get(entity) : nullptr;
        if (!base)
        {
            continue;
        }
        ++drawn;
        ImGui::PushID(static_cast<int>(index));
        const auto before = ImGuiManager::CaptureEntity(entity);
        void* data = static_cast<unsigned char*>(base) + pin.Offset;
        const size_t bytes = ValueBytes(pin.Kind, pin.Components);
        std::vector<unsigned char> previous(static_cast<unsigned char*>(data),
                                            static_cast<unsigned char*>(data) + bytes);
        bool changed = DrawPinWidget(pin, data);
        ImGui::SetItemTooltip("%s / %s（右クリックでピン留めを外す）", access->Label, pin.Label.c_str());
        if (ImGui::BeginPopupContextItem())
        {
            if (ImGui::MenuItem("既定値に戻す"))
            {
                std::memcpy(data, access->Default() + pin.Offset, bytes);
                changed = true;
            }
            if (ImGui::MenuItem("ピン留めを外す"))
            {
                removeIndex = index;
            }
            ImGui::EndPopup();
        }
        if (changed)
        {
            // 値は書き換え済み。Undo には変更前を記録し、選択中のほかのオブジェクトにも同じ値を入れる
            ImGuiManager::BeginUndoCapture(entity, before);
            AfterValueEdit(entity, *access);
            for (EntityID other : ImGuiManager::m_SelectedEntities)
            {
                void* otherBase = other != entity ? access->Get(other) : nullptr;
                if (!otherBase)
                {
                    continue;
                }
                ImGuiManager::BeginUndoCapture(other, ImGuiManager::CaptureEntity(other));
                std::memcpy(static_cast<unsigned char*>(otherBase) + pin.Offset, data, bytes);
                AfterValueEdit(other, *access);
            }
        }
        (void)previous;
        ImGui::PopID();
    }
    ImGui::PopID();
    if (removeIndex != SIZE_MAX)
    {
        g_Pins.erase(g_Pins.begin() + static_cast<std::ptrdiff_t>(removeIndex));
        SavePins();
    }
    return drawn;
}

namespace
{

    // ======================================================================== 選択履歴
    std::vector<std::vector<EntityID>> g_History;
    size_t g_HistoryIndex = 0;
    bool g_HistoryNavigating = false;
    constexpr size_t kHistoryLimit = 64;

    bool AnyAlive(const std::vector<EntityID>& selection)
    {
        return std::any_of(selection.begin(), selection.end(), [](EntityID entity) { return Registry::IsAlive(entity); });
    }

} // namespace

void EditorQol::ApplyHistorySelection(const std::vector<EntityID>& selection)
{
    ImGuiManager::FinalizeUndoCaptureIfIdle(true);
    ImGuiManager::m_SelectedEntities.clear();
    for (EntityID entity : selection)
    {
        if (Registry::IsAlive(entity))
        {
            ImGuiManager::m_SelectedEntities.push_back(entity);
        }
    }
    ImGuiManager::m_SelectedEntity =
        ImGuiManager::m_SelectedEntities.empty() ? g_kINVALID_ENTITY : ImGuiManager::m_SelectedEntities.back();
    ImGuiManager::m_EntitySelectionAnchor = ImGuiManager::m_SelectedEntity;
    g_HistoryNavigating = true;
}

namespace
{

    // ======================================================================== ブックマーク
    struct Bookmark
    {
        bool Valid = false;
        XMFLOAT3 Position{};
        XMFLOAT3 Rotation{};
        float Pivot = 10.0f;
        std::vector<EntityID> Selection;
    };

    std::array<Bookmark, 10> g_Bookmarks;
    std::string g_BookmarkScene;
    const char* kBookmarksPath = "Save/editor_bookmarks.cfg";

} // namespace

std::string EditorQol::SceneKey()
{
    return ImGuiManager::m_ScenePath.empty() ? std::string("<untitled>") : ImGuiManager::m_ScenePath.generic_string();
}

namespace
{

    // ファイル全体を読み、ほかのシーンの行を残したまま今のシーンの行を書き換える
} // namespace

void EditorQol::SaveBookmarks()
{
    std::vector<std::string> kept;
    {
        std::ifstream in(kBookmarksPath, std::ios::binary);
        std::string line;
        const std::string prefix = SceneKey() + "\t";
        while (std::getline(in, line))
        {
            if (!line.empty() && line.back() == '\r')
            {
                line.pop_back();
            }
            if (!line.empty() && line.rfind(prefix, 0) != 0)
            {
                kept.push_back(line);
            }
        }
    }
    std::filesystem::create_directories("Save");
    std::ofstream out(kBookmarksPath, std::ios::binary | std::ios::trunc);
    for (const auto& line : kept)
    {
        out << line << "\n";
    }
    for (int slot = 0; slot < 10; ++slot)
    {
        const auto& mark = g_Bookmarks[slot];
        if (!mark.Valid)
        {
            continue;
        }
        out << SceneKey() << '\t' << slot << '\t' << mark.Position.x << ' ' << mark.Position.y << ' '
            << mark.Position.z << ' ' << mark.Rotation.x << ' ' << mark.Rotation.y << ' ' << mark.Rotation.z << ' '
            << mark.Pivot << '\t';
        for (size_t i = 0; i < mark.Selection.size(); ++i)
        {
            out << (i ? " " : "") << mark.Selection[i];
        }
        out << "\n";
    }
}

namespace
{

} // namespace

void EditorQol::LoadBookmarks()
{
    g_Bookmarks = {};
    g_BookmarkScene = SceneKey();
    std::ifstream in(kBookmarksPath, std::ios::binary);
    std::string line;
    const std::string prefix = g_BookmarkScene + "\t";
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line.rfind(prefix, 0) != 0)
        {
            continue;
        }
        std::vector<std::string> fields;
        std::stringstream stream(line.substr(prefix.size()));
        std::string field;
        while (std::getline(stream, field, '\t'))
        {
            fields.push_back(field);
        }
        if (fields.size() < 2)
        {
            continue;
        }
        try
        {
            const int slot = std::stoi(fields[0]);
            if (slot < 0 || slot > 9)
            {
                continue;
            }
            Bookmark mark;
            std::stringstream values(fields[1]);
            values >> mark.Position.x >> mark.Position.y >> mark.Position.z >> mark.Rotation.x >> mark.Rotation.y >>
                mark.Rotation.z >> mark.Pivot;
            if (fields.size() > 2)
            {
                std::stringstream ids(fields[2]);
                EntityID id;
                while (ids >> id)
                {
                    mark.Selection.push_back(id);
                }
            }
            mark.Valid = !values.fail();
            g_Bookmarks[slot] = std::move(mark);
        }
        catch (...)
        {
        }
    }
}

namespace
{

    // ======================================================================== PIE の変更保持
    std::unordered_set<EntityID> g_KeepOnStop;

} // namespace

bool EditorQol::CanUseViewportKeys()
{
    const ImGuiIO& io = ImGui::GetIO();
    return !io.WantTextInput && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsingAny() &&
           !ViewportInputGate::g_RightLookActive &&
           (ImGuiManager::m_IsSceneViewHovered || ImGuiManager::m_SceneViewFocused);
}

// ============================================================================ 初期化 / 毎フレーム
void EditorQol::Initialize()
{
    LoadPins();
    ProjectManager::s_BeforeRestore = [] { EditorQol::PlayRestoreHook(false); };
    ProjectManager::s_AfterRestore = [] { EditorQol::PlayRestoreHook(true); };
}

// 停止時：保持を指定したオブジェクトの「再生中の状態」を復元の前に記録し、復元の後に戻す
void EditorQol::PlayRestoreHook(bool after)
{
    static std::vector<ImGuiManager::EntitySnapshot> kept;
    if (!after)
    {
        kept.clear();
        for (EntityID entity : g_KeepOnStop)
        {
            if (Registry::IsAlive(entity))
            {
                kept.push_back(ImGuiManager::CaptureEntity(entity));
            }
        }
        return;
    }
    int count = 0;
    std::vector<ImGuiManager::EntitySnapshot> undo;
    for (const auto& snapshot : kept)
    {
        if (!Registry::IsAlive(snapshot.Entity))
        {
            continue;
        }
        undo.push_back(ImGuiManager::CaptureEntity(snapshot.Entity));
        auto restored = snapshot;
        restored.Transform.IsDirty = true;
        restored.Transform.HasPreviousWorld = false;
        ImGuiManager::ApplySnapshot(restored);
        GpuSceneChanges::Notify(snapshot.Entity);
        ++count;
    }
    if (!undo.empty())
    {
        ImGuiManager::PushUndoGroup(undo); // Ctrl+Z で再生前の状態に戻せる
    }
    kept.clear();
    g_KeepOnStop.clear();
    if (count > 0)
    {
        ImGuiManager::AddLog("再生中の変更を保持しました（%d 個のオブジェクト）", count);
    }
}

void EditorQol::OnSceneChanged()
{
    g_History.clear();
    g_HistoryIndex = 0;
    g_KeepOnStop.clear();
    LoadBookmarks();
}

void EditorQol::Update()
{
    if (g_BookmarkScene != SceneKey())
    {
        LoadBookmarks();
    }
    // 選択の変化を履歴に積む（履歴の移動による変化は積まない）
    ImGuiManager::SyncEntitySelection();
    const auto& selection = ImGuiManager::m_SelectedEntities;
    if (g_HistoryNavigating)
    {
        g_HistoryNavigating = false;
    }
    else if (!selection.empty() && (g_History.empty() || g_History[g_HistoryIndex] != selection))
    {
        if (!g_History.empty())
        {
            g_History.resize(g_HistoryIndex + 1);
        }
        g_History.push_back(selection);
        if (g_History.size() > kHistoryLimit)
        {
            g_History.erase(g_History.begin());
        }
        g_HistoryIndex = g_History.size() - 1;
    }
    if (ProjectManager::GetPlayState() == ProjectPlayState::Edit && !g_KeepOnStop.empty())
    {
        g_KeepOnStop.clear();
    }
}

void EditorQol::HandleShortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput)
    {
        return;
    }
    // 選択履歴：マウスのサイドボタン（どこでも）/ Alt+← →
    if (ImGui::IsMouseClicked(3) || (io.KeyAlt && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)))
    {
        GoBack();
    }
    if (ImGui::IsMouseClicked(4) || (io.KeyAlt && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_RightArrow, false)))
    {
        GoForward();
    }
    if (!CanUseViewportKeys())
    {
        return;
    }
    // ブックマーク：Ctrl+数字で記録、数字で呼び出し（UE と同じ）
    for (int slot = 0; slot < 10; ++slot)
    {
        const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_0 + slot);
        if (!io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(key, false))
        {
            if (io.KeyCtrl)
            {
                SetBookmark(slot);
            }
            else
            {
                JumpToBookmark(slot);
            }
        }
    }
    // End：接地（UE）
    if (!io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_End, false))
    {
        ImGuiManager::DropSelectionToFloor();
    }
    // K：再生中の変更を保持（UE の Keep Simulation Changes）
    if (ProjectManager::IsPlaying() && !io.KeyCtrl && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_K, false))
    {
        KeepSelectionOnStop();
    }
}

// ============================================================================ 選択履歴
bool EditorQol::CanGoBack()
{
    for (size_t i = g_HistoryIndex; i-- > 0;)
    {
        if (AnyAlive(g_History[i]))
        {
            return true;
        }
    }
    return false;
}

bool EditorQol::CanGoForward()
{
    for (size_t i = g_HistoryIndex + 1; i < g_History.size(); ++i)
    {
        if (AnyAlive(g_History[i]))
        {
            return true;
        }
    }
    return false;
}

void EditorQol::GoBack()
{
    for (size_t i = g_HistoryIndex; i-- > 0;)
    {
        if (AnyAlive(g_History[i]))
        {
            g_HistoryIndex = i;
            ApplyHistorySelection(g_History[i]);
            return;
        }
    }
}

void EditorQol::GoForward()
{
    for (size_t i = g_HistoryIndex + 1; i < g_History.size(); ++i)
    {
        if (AnyAlive(g_History[i]))
        {
            g_HistoryIndex = i;
            ApplyHistorySelection(g_History[i]);
            return;
        }
    }
}

void EditorQol::DrawSelectionHistoryButtons()
{
    ImGui::BeginDisabled(!CanGoBack());
    if (ImGui::ArrowButton("##SelectionBack", ImGuiDir_Left))
    {
        GoBack();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("前の選択へ戻る（マウスの戻るボタン / Alt+←）");
    ImGui::SameLine(0.0f, 1.0f);
    ImGui::BeginDisabled(!CanGoForward());
    if (ImGui::ArrowButton("##SelectionForward", ImGuiDir_Right))
    {
        GoForward();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("次の選択へ進む（マウスの進むボタン / Alt+→）");
}

// ============================================================================ ブックマーク
void EditorQol::SetBookmark(int slot)
{
    if (slot < 0 || slot > 9)
    {
        return;
    }
    const EntityID camera = Camera::GetEditorCameraEntity();
    if (!ComponentManager::HasComponent<TransformComponent>(camera))
    {
        return;
    }
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(camera);
    Bookmark mark;
    mark.Valid = true;
    mark.Position = transform.Position;
    mark.Rotation = transform.Rotation;
    mark.Pivot = EditorSceneNavigation::PivotDistance();
    mark.Selection = ImGuiManager::m_SelectedEntities;
    g_Bookmarks[slot] = std::move(mark);
    SaveBookmarks();
    EditorShell::PushToast(EditorShell::LogLevel::Success,
                           ("ブックマーク " + std::to_string(slot) + " に視点と選択を記録しました").c_str());
}

void EditorQol::JumpToBookmark(int slot)
{
    if (slot < 0 || slot > 9 || !g_Bookmarks[slot].Valid)
    {
        return;
    }
    const auto& mark = g_Bookmarks[slot];
    EntityID camera;
    if (EditorSceneNavigation::GetEditorCamera(camera))
    {
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(camera);
        auto& component = ComponentManager::GetComponentUnchecked<CameraComponent>(camera);
        transform.Rotation = mark.Rotation;
        EditorSceneNavigation::Focus().Active = false;
        EditorSceneNavigation::PivotDistance() = mark.Pivot;
        EditorSceneNavigation::Store(transform, component, XMLoadFloat3(&mark.Position),
                                     EditorSceneNavigation::ForwardOf(transform));
        Camera::NotifyCut();
    }
    if (AnyAlive(mark.Selection))
    {
        ImGuiManager::FinalizeUndoCaptureIfIdle(true);
        ImGuiManager::m_SelectedEntities.clear();
        for (EntityID entity : mark.Selection)
        {
            if (Registry::IsAlive(entity))
            {
                ImGuiManager::m_SelectedEntities.push_back(entity);
            }
        }
        ImGuiManager::m_SelectedEntity = ImGuiManager::m_SelectedEntities.back();
    }
}

bool EditorQol::HasBookmark(int slot)
{
    return slot >= 0 && slot <= 9 && g_Bookmarks[slot].Valid;
}

void EditorQol::DrawBookmarkMenuItems()
{
    for (int slot = 1; slot <= 10; ++slot)
    {
        const int index = slot % 10; // 1〜9, 0 の順（キーボードの並び）
        char label[64];
        const auto& mark = g_Bookmarks[index];
        if (mark.Valid)
        {
            snprintf(label, sizeof(label), "ブックマーク %d へ移動（選択 %zu 件）", index, mark.Selection.size());
        }
        else
        {
            snprintf(label, sizeof(label), "ブックマーク %d（未設定）", index);
        }
        char shortcut[8];
        snprintf(shortcut, sizeof(shortcut), "%d", index);
        if (ImGui::MenuItem(label, shortcut, false, mark.Valid))
        {
            JumpToBookmark(index);
        }
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("今の視点と選択を記録"))
    {
        for (int slot = 1; slot <= 10; ++slot)
        {
            const int index = slot % 10;
            char label[32];
            char shortcut[16];
            snprintf(label, sizeof(label), "ブックマーク %d", index);
            snprintf(shortcut, sizeof(shortcut), "Ctrl+%d", index);
            if (ImGui::MenuItem(label, shortcut, g_Bookmarks[index].Valid))
            {
                SetBookmark(index);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("このシーンのブックマークをすべて消す"))
    {
        g_Bookmarks = {};
        SaveBookmarks();
    }
}

// ============================================================================ PIE の変更保持
void EditorQol::ToggleKeepOnStop(EntityID entity)
{
    if (!ProjectManager::IsPlaying() || !Registry::IsAlive(entity))
    {
        return;
    }
    if (!g_KeepOnStop.erase(entity))
    {
        g_KeepOnStop.insert(entity);
    }
}

void EditorQol::KeepSelectionOnStop()
{
    if (!ProjectManager::IsPlaying())
    {
        return;
    }
    int count = 0;
    for (EntityID entity : ImGuiManager::m_SelectedEntities)
    {
        if (Registry::IsAlive(entity))
        {
            g_KeepOnStop.insert(entity);
            ++count;
        }
    }
    if (count > 0)
    {
        EditorShell::PushToast(EditorShell::LogLevel::Info,
                               ("停止後も変更を保持します（" + std::to_string(count) + " 個）").c_str());
    }
}

bool EditorQol::IsKeptOnStop(EntityID entity)
{
    return g_KeepOnStop.contains(entity);
}

size_t EditorQol::KeptOnStopCount()
{
    return g_KeepOnStop.size();
}

// ============================================================================ Details のプロパティ層
void EditorQol::BeginDetails(EntityID primary)
{
    g_DetailsEntity = primary;
    g_DetailsActive = Registry::IsAlive(primary);
}

void EditorQol::EndDetails()
{
    g_DetailsActive = false;
    g_DetailsEntity = g_kINVALID_ENTITY;
}

bool EditorQol::IsMultiEditing()
{
    return g_DetailsActive && ImGuiManager::m_SelectedEntities.size() > 1;
}

bool EditorQol::AfterProperty(PropertyKind kind, void* data, int components, const char* label, float speed,
                              float minValue, float maxValue, const char* format, int flags, bool changed)
{
    if (!g_DetailsActive || !data || !Registry::IsAlive(g_DetailsEntity))
    {
        return false;
    }
    const size_t bytes = ValueBytes(kind, components);
    const ComponentAccess* access = nullptr;
    size_t offset = 0;
    if (!Resolve(g_DetailsEntity, data, bytes, access, offset))
    {
        return false; // 一時変数の編集（位置・回転の表示値など）は対象外
    }
    ImGuiContext& context = *GImGui;
    const ImGuiLastItemData lastItem = context.LastItemData; // 呼び出し側の SetItemTooltip 等が効くように戻す
    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    const unsigned char* defaults = access->Default() + offset;
    const bool modified = std::memcmp(data, defaults, bytes) != 0;
    bool reset = false;

    // 既定値から変えた項目：左の余白に印（クリックで既定値に戻す）
    if (modified)
    {
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const float scale = EditorPreferences::Get().UiScale;
        const float gutterRight = itemMin.x - 2.0f * scale;
        const float gutterLeft = (std::max)(window->Pos.x + 1.0f, itemMin.x - ImGui::GetStyle().WindowPadding.x);
        const float centerY = (itemMin.y + itemMax.y) * 0.5f;
        const ImVec2 dotCenter((gutterLeft + gutterRight) * 0.5f, centerY);
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup) &&
                             ImGui::IsMouseHoveringRect(ImVec2(gutterLeft, itemMin.y), ImVec2(gutterRight, itemMax.y));
        ImU32 color = EditorPreferences::AccentU32(hovered ? 1.0f : 0.75f);
        window->DrawList->AddCircleFilled(dotCenter, (hovered ? 3.5f : 2.5f) * scale, color);
        if (hovered)
        {
            ImGui::SetTooltip("既定値から変更されています（クリックで既定値に戻す）");
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                reset = true;
            }
        }
    }

    // 右クリック：既定値に戻す / ピン留め
    context.LastItemData = lastItem;
    if (ImGui::BeginPopupContextItem())
    {
        ImGui::TextDisabled("%s / %s", access->Label, VisibleLabel(label).c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("既定値に戻す", nullptr, false, modified))
        {
            reset = true;
        }
        Pin* pin = FindPin(access->Id, offset, kind);
        if (ImGui::MenuItem(pin ? "ピン留めを外す" : "ピン留め（Details の先頭とビューポートに表示）"))
        {
            if (pin)
            {
                g_Pins.erase(g_Pins.begin() + (pin - g_Pins.data()));
            }
            else
            {
                Pin added;
                added.Component = access->Id;
                added.Offset = offset;
                added.ComponentSize = access->Size;
                added.Kind = kind;
                added.Components = components;
                added.Label = Sanitize(VisibleLabel(label));
                added.Speed = speed;
                added.Min = minValue;
                added.Max = maxValue;
                added.Format = format ? format : "";
                added.Flags = flags;
                g_Pins.push_back(std::move(added));
            }
            SavePins();
        }
        if (ImGuiManager::m_SelectedEntities.size() > 1 && ImGui::MenuItem("この値を選択中のすべてに適用"))
        {
            changed = true; // 下の複数選択の処理で配る
        }
        ImGui::EndPopup();
    }
    context.LastItemData = lastItem;

    if (reset)
    {
        std::memcpy(data, defaults, bytes);
        changed = true;
    }
    // 複数選択：同じコンポーネントを持つほかの選択にも同じ値を入れる（UE の複数選択編集）
    if (changed && ImGuiManager::m_SelectedEntities.size() > 1)
    {
        for (EntityID other : ImGuiManager::m_SelectedEntities)
        {
            void* otherBase = other != g_DetailsEntity ? access->Get(other) : nullptr;
            if (!otherBase)
            {
                continue;
            }
            unsigned char* target = static_cast<unsigned char*>(otherBase) + offset;
            if (std::memcmp(target, data, bytes) == 0)
            {
                continue;
            }
            ImGuiManager::BeginUndoCapture(other, ImGuiManager::CaptureEntity(other));
            std::memcpy(target, data, bytes);
            AfterValueEdit(other, *access);
        }
    }
    return reset;
}

void EditorQol::DrawPinnedSection(EntityID entity)
{
    LoadPins();
    if (g_Pins.empty() || !Registry::IsAlive(entity))
    {
        return;
    }
    bool any = false;
    for (const auto& pin : g_Pins)
    {
        const ComponentAccess* access = FindAccess(pin.Component);
        if (access && access->Get(entity))
        {
            any = true;
            break;
        }
    }
    if (!any)
    {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Header, EditorPreferences::AccentActive());
    const bool open = EditorPreferences::SectionHeader("★ ピン留め##DetailsPinned", ImGuiTreeNodeFlags_DefaultOpen);
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("各項目の右クリック →「ピン留め」で追加 / 外す");
    if (open)
    {
        DrawPinnedWidgets(entity, "DetailsPins");
        ImGui::Spacing();
    }
}

bool& EditorQol::ShowViewportPins()
{
    LoadPins();
    return g_ShowViewportPins;
}

bool EditorQol::DrawViewportPinnedPanel(ImVec2 imagePos, ImVec2 imageSize)
{
    LoadPins();
    const EntityID entity = ImGuiManager::m_SelectedEntity;
    if (!g_ShowViewportPins || g_Pins.empty() || entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
        imageSize.x < 320.0f || imageSize.y < 200.0f)
    {
        return false;
    }
    int count = 0;
    for (const auto& pin : g_Pins)
    {
        const ComponentAccess* access = FindAccess(pin.Component);
        count += access && access->Get(entity) ? 1 : 0;
    }
    if (count == 0)
    {
        return false;
    }
    const float scale = EditorPreferences::Get().UiScale;
    const float width = (std::min)(300.0f * scale, imageSize.x * 0.45f);
    const float rowHeight = ImGui::GetFrameHeightWithSpacing();
    const float height = (std::min)(rowHeight * (count + 1) + 12.0f * scale, imageSize.y * 0.5f);
    const ImVec2 restore = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(
        ImVec2(imagePos.x + imageSize.x - width - 10.0f * scale, imagePos.y + imageSize.y - height - 10.0f * scale));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorPreferences::OverlayBg());
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 6.0f * scale));
    bool hovered = false;
    if (ImGui::BeginChild("##ViewportPinnedPanel", ImVec2(width, height), ImGuiChildFlags_AlwaysUseWindowPadding,
                          ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::TextColored(EditorPreferences::Accent(), "★ %s", ImGuiManager::GetEntityDisplayName(entity));
        ImGui::PushItemWidth(-ImGui::GetContentRegionAvail().x * 0.42f);
        DrawPinnedWidgets(entity, "ViewportPins");
        ImGui::PopItemWidth();
        hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                  ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    ImGui::SetCursorScreenPos(restore);
    return hovered;
}

// ============================================================================ 変更点の可視化
void EditorQol::DrawDetailsChangeSummary(EntityID entity)
{
    const auto state = ImGuiManager::GetEntityChangeState(entity);
    if (state == ImGuiManager::EntityChangeState::None)
    {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Accent());
    if (state == ImGuiManager::EntityChangeState::Added)
    {
        ImGui::TextWrapped("● 保存後に追加したオブジェクトです");
        ImGui::PopStyleColor();
        return;
    }
    const auto components = ImGuiManager::GetModifiedComponents(entity);
    ImGui::TextUnformatted("● 保存時から変更あり");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("すべて保存時に戻す##RevertEntity"))
    {
        ImGuiManager::RevertEntityToSaved(entity);
        return;
    }
    ImGui::SetItemTooltip("このオブジェクトを最後に保存 / 読み込みした状態へ戻します（Ctrl+Z で取り消し）");
    for (const auto& key : components)
    {
        ImGui::PushID(key.c_str());
        ImGui::Bullet();
        ImGui::TextUnformatted(ImGuiManager::SceneComponentLabel(key));
        ImGui::SameLine();
        if (ImGui::SmallButton("戻す"))
        {
            ImGuiManager::RevertEntityToSaved(entity, key);
            ImGui::PopID();
            break;
        }
        ImGui::SetItemTooltip("このコンポーネントだけ保存時の状態へ戻します");
        ImGui::PopID();
    }
}

void EditorQol::DrawChangesWindow()
{
    ImGui::SetNextWindowSize(ImVec2(360.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("変更一覧", &s_ShowChangesWindow))
    {
        ImGui::End();
        return;
    }
    std::vector<EntityID> added;
    std::vector<EntityID> modified;
    std::vector<std::string> removed;
    ImGuiManager::CollectSceneChanges(added, modified, removed);
    if (ProjectManager::IsPlaying())
    {
        ImGui::TextDisabled("再生中は表示しません（停止すると再生前の状態に戻ります）");
        ImGui::End();
        return;
    }
    if (added.empty() && modified.empty() && removed.empty())
    {
        ImGui::TextDisabled("保存時からの変更はありません");
        ImGui::End();
        return;
    }
    ImGui::TextWrapped("変更 %zu / 追加 %zu / 削除 %zu", modified.size(), added.size(), removed.size());
    EditorWidgets::NextButtonOnRow("保存 (Ctrl+S)");
    if (ImGui::SmallButton("保存 (Ctrl+S)"))
    {
        ImGuiManager::SaveCurrentScene(false);
    }
    ImGui::Separator();
    if (ImGui::BeginChild("##ChangesList"))
    {
        auto row = [](EntityID entity, const char* tag) {
            ImGui::PushID(static_cast<int>(entity));
            const bool selected = ImGuiManager::IsEntitySelected(entity);
            ImGui::TextColored(EditorPreferences::Accent(), "%s", tag);
            ImGui::SameLine();
            if (ImGui::Selectable(ImGuiManager::GetEntityDisplayName(entity), selected,
                                  ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap))
            {
                ImGuiManager::SelectEntity(entity, ImGui::GetIO().KeyCtrl);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    EditorSceneNavigation::FocusOn(entity);
                }
            }
            ImGui::SetItemTooltip("クリックで選択 / ダブルクリックでフォーカス");
            ImGui::PopID();
        };
        if (!modified.empty())
        {
            ImGui::SeparatorText("変更");
            for (EntityID entity : modified)
            {
                row(entity, "●");
                ImGui::PushID(static_cast<int>(entity));
                ImGui::Indent();
                for (const auto& key : ImGuiManager::GetModifiedComponents(entity))
                {
                    ImGui::TextDisabled("%s", ImGuiManager::SceneComponentLabel(key));
                    ImGui::SameLine();
                    ImGui::PushID(key.c_str());
                    if (ImGui::SmallButton("戻す"))
                    {
                        ImGuiManager::RevertEntityToSaved(entity, key);
                    }
                    ImGui::PopID();
                }
                if (ImGui::SmallButton("すべて保存時に戻す"))
                {
                    ImGuiManager::RevertEntityToSaved(entity);
                }
                ImGui::Unindent();
                ImGui::PopID();
            }
        }
        if (!added.empty())
        {
            ImGui::SeparatorText("追加");
            for (EntityID entity : added)
            {
                row(entity, "+");
            }
        }
        if (!removed.empty())
        {
            ImGui::SeparatorText("削除");
            for (const auto& name : removed)
            {
                ImGui::TextDisabled("−  %s", name.c_str());
            }
            ImGui::TextDisabled("削除したものは Ctrl+Z（Undo History）で戻せます");
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

// ============================================================================ EditorProps（ImGui の置き換え）
namespace EditorProps
{
    using Kind = EditorQol::PropertyKind;

    std::string RowLabel(const char* label)
    {
        ImGuiContext& g = *GImGui;
        ImGuiWindow* window = g.CurrentWindow;
        const char* visibleEnd = ImGui::FindRenderedTextEnd(label);
        // 見えるラベルが無い / 行の途中（SameLine の後）/ 表の中では、呼び出し側の並びを崩さない
        const bool canUseRow = visibleEnd != label && !window->SkipItems && !window->DC.IsSameLine &&
                               g.CurrentTable == nullptr;
        if (!canUseRow)
        {
            return label;
        }
        const ImGuiStyle& style = g.Style;
        const float scale = EditorPreferences::Get().UiScale;
        const float available = ImGui::GetContentRegionAvail().x;
        const float labelWidth = EditorPreferences::PropertyLabelWidth(available);
        // 狭いドックではラベルを上に逃がす。入力欄の ID と次のウィジェットへの指定はそのまま。
        const bool stacked = available - labelWidth - style.ItemSpacing.x < ImGui::GetFontSize() * 6.0f;
        const ImVec2 rowMin = window->DC.CursorPos;
        const float rowHeight = ImGui::GetFrameHeight();
        // ラベル列の右端は、既定値から変えた印（AfterProperty が値の左に描く点）のために空けておく
        const float textMaxX = rowMin.x + (std::max)(1.0f, stacked ? available : labelWidth - 8.0f * scale);
        const ImVec2 textSize = ImGui::CalcTextSize(label, visibleEnd);
        ImGui::RenderTextEllipsis(window->DrawList, ImVec2(rowMin.x, rowMin.y + style.FramePadding.y),
                                  ImVec2(textMaxX, rowMin.y + rowHeight), textMaxX, label, visibleEnd, &textSize);
        const bool truncated = textSize.x > textMaxX - rowMin.x;
        if (truncated && ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(rowMin, ImVec2(textMaxX, rowMin.y + rowHeight)))
        {
            ImGui::SetTooltip("%.*s", static_cast<int>(visibleEnd - label), label);
        }
        // ラベルは ImGui のアイテムにせず、カーソルだけ値の列へ進める。
        // こうすると呼び出し側の SetNextItemWidth などの指定が、そのままウィジェットに届く
        if (stacked)
        {
            ImGui::SetCursorScreenPos(ImVec2(rowMin.x, rowMin.y + rowHeight + style.ItemInnerSpacing.y));
        }
        else
        {
            ImGui::SetCursorScreenPos(ImVec2(rowMin.x + labelWidth + style.ItemSpacing.x, rowMin.y));
        }
        if (!(g.NextItemData.HasFlags & ImGuiNextItemDataFlags_HasWidth))
        {
            ImGui::SetNextItemWidth(-FLT_MIN);
        }
        return std::string("##") + label;
    }

    bool DragFloat(const char* label, float* v, float speed, float minValue, float maxValue, const char* format,
                   ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::DragFloat(RowLabel(label).c_str(), v, speed, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::DragFloat, v, 1, label, speed, minValue, maxValue, format, flags, changed) ||
               changed;
    }

    bool DragFloat2(const char* label, float v[2], float speed, float minValue, float maxValue, const char* format,
                    ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::DragFloat2(RowLabel(label).c_str(), v, speed, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::DragFloat, v, 2, label, speed, minValue, maxValue, format, flags, changed) ||
               changed;
    }

    bool DragFloat3(const char* label, float v[3], float speed, float minValue, float maxValue, const char* format,
                    ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::DragFloat3(RowLabel(label).c_str(), v, speed, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::DragFloat, v, 3, label, speed, minValue, maxValue, format, flags, changed) ||
               changed;
    }

    bool DragFloat4(const char* label, float v[4], float speed, float minValue, float maxValue, const char* format,
                    ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::DragFloat4(RowLabel(label).c_str(), v, speed, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::DragFloat, v, 4, label, speed, minValue, maxValue, format, flags, changed) ||
               changed;
    }

    bool SliderFloat(const char* label, float* v, float minValue, float maxValue, const char* format,
                     ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::SliderFloat(RowLabel(label).c_str(), v, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::SliderFloat, v, 1, label, 0.0f, minValue, maxValue, format, flags,
                                        changed) ||
               changed;
    }

    bool SliderFloat2(const char* label, float v[2], float minValue, float maxValue, const char* format,
                      ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::SliderFloat2(RowLabel(label).c_str(), v, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::SliderFloat, v, 2, label, 0.0f, minValue, maxValue, format, flags,
                                        changed) ||
               changed;
    }

    bool SliderFloat3(const char* label, float v[3], float minValue, float maxValue, const char* format,
                      ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::SliderFloat3(RowLabel(label).c_str(), v, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::SliderFloat, v, 3, label, 0.0f, minValue, maxValue, format, flags,
                                        changed) ||
               changed;
    }

    bool DragInt(const char* label, int* v, float speed, int minValue, int maxValue, const char* format,
                 ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::DragInt(RowLabel(label).c_str(), v, speed, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::DragInt, v, 1, label, speed, static_cast<float>(minValue),
                                        static_cast<float>(maxValue), format, flags, changed) ||
               changed;
    }

    bool SliderInt(const char* label, int* v, int minValue, int maxValue, const char* format, ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::SliderInt(RowLabel(label).c_str(), v, minValue, maxValue, format, flags);
        return EditorQol::AfterProperty(Kind::SliderInt, v, 1, label, 0.0f, static_cast<float>(minValue),
                                        static_cast<float>(maxValue), format, flags, changed) ||
               changed;
    }

    bool Checkbox(const char* label, bool* v)
    {
        const bool changed = ImGui::Checkbox(RowLabel(label).c_str(), v);
        return EditorQol::AfterProperty(Kind::Checkbox, v, 1, label, 0.0f, 0.0f, 0.0f, nullptr, 0, changed) || changed;
    }

    bool ColorEdit3(const char* label, float color[3], ImGuiColorEditFlags flags)
    {
        const bool changed = ImGui::ColorEdit3(RowLabel(label).c_str(), color, flags);
        return EditorQol::AfterProperty(Kind::Color3, color, 3, label, 0.0f, 0.0f, 0.0f, nullptr, flags, changed) ||
               changed;
    }

    bool ColorEdit4(const char* label, float color[4], ImGuiColorEditFlags flags)
    {
        const bool changed = ImGui::ColorEdit4(RowLabel(label).c_str(), color, flags);
        return EditorQol::AfterProperty(Kind::Color4, color, 4, label, 0.0f, 0.0f, 0.0f, nullptr, flags, changed) ||
               changed;
    }

    bool SliderAngle(const char* label, float* radians, float minDegrees, float maxDegrees, const char* format,
                     ImGuiSliderFlags flags)
    {
        const bool changed = ImGui::SliderAngle(RowLabel(label).c_str(), radians, minDegrees, maxDegrees, format, flags);
        return EditorQol::AfterProperty(Kind::SliderAngle, radians, 1, label, 0.0f, minDegrees, maxDegrees, format,
                                        flags, changed) ||
               changed;
    }
} // namespace EditorProps

#include "pch.h"
#include "geometrynodewindow.h"
#include "editordesign.h"
#include "editorworkspace.h"
#include "geometrygraphruntime.h"
#include "geometrynodeeditor.h"
#include "geometrynodes/geometryoutput.h"
#include "geometrynodes/nodelibrary.h"
#include "imguimanager.h"
#include "materialmanager.h"
#include "proceduralio.h"
#include "projectmanager.h"
#include "world.h"
#include <imgui_internal.h>
#include <set>

using VectorIcons::Icon;
namespace Design = EditorDesign;
namespace Runtime = GeometryGraphRuntime;

// ImGuiManager の非公開の操作のうち、このウィンドウが使うもの
struct GeometryNodeWindowAccess
{
    template <typename... T> static void Log(const char* format, T... values) { ImGuiManager::AddLog(format, values...); }
    static void Select(EntityID entity) { ImGuiManager::SelectEntity(entity); }
    static void RecordUndo(EntityID entity) { ImGuiManager::PushUndoSnapshot(ImGuiManager::CaptureEntity(entity)); }
};
using Access = GeometryNodeWindowAccess;

namespace
{
    constexpr wchar_t kFilter[] = L"Geometry Graph (*.geograph)\0*.geograph\0";
    constexpr const char* kUnsavedPopup = "保存していない変更があります##GeometryGraph";

    std::string Utf8(const filesystem::path& path)
    {
        const auto text = path.generic_u8string();
        return {text.begin(), text.end()};
    }
    // プロジェクトを別の場所に移しても開けるよう、作業フォルダーからの相対パスで記録する
    filesystem::path ProjectPath(const filesystem::path& path)
    {
        std::error_code code;
        const auto relative = filesystem::relative(path, filesystem::current_path(code), code);
        return code || relative.empty() || *relative.begin() == ".." ? path : relative;
    }

    struct State
    {
        GeometryNodeEditor Editor;
        std::string LivePath;       // シーンへ反映中のグラフ
        uint64_t LiveRevision = 0;
        filesystem::path PendingOpen;
        bool PendingNew = false, AskUnsaved = false, Ready = false;
        std::string Error;
    };
    State& Get()
    {
        static State state;
        return state;
    }

    std::vector<std::string> MaterialNames()
    {
        // 一覧を開いている間は毎フレーム呼ばれる。フォルダーの走査は 2 秒に 1 回にする
        static std::vector<std::string> names;
        static double refreshed = -10;
        if (ImGui::GetTime() - refreshed < 2)
            return names;
        refreshed = ImGui::GetTime();
        names.clear();
        for (const auto& m : GeoNodes::BuiltinMaterials())
            names.push_back(std::string("builtin:") + m.Name);
        std::error_code code;
        for (filesystem::recursive_directory_iterator it("asset", filesystem::directory_options::skip_permission_denied, code), end; !code && it != end; it.increment(code))
            if (it->path().extension() == ".material")
                names.push_back(Utf8(it->path()));
        std::sort(names.begin() + static_cast<std::ptrdiff_t>(GeoNodes::BuiltinMaterials().size()), names.end());
        return names;
    }
    std::vector<std::string> SceneNames(bool folders)
    {
        std::set<std::string> names;
        for (const EntityID entity : ComponentManager::GetDenseEntities<NameComponent>())
        {
            const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
            if (const auto& text = folders ? name.EditorFolder : name.Name; !text.empty())
                names.insert(text);
        }
        return {names.begin(), names.end()};
    }

    // コンテンツブラウザーから .geograph をドロップされたら、そのパスを返す
    filesystem::path AcceptGraphDrop()
    {
        if (const auto* payload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
        {
            const std::string text(static_cast<const char*>(payload->Data), strnlen(static_cast<const char*>(payload->Data), static_cast<size_t>(payload->DataSize)));
            const filesystem::path path(std::u8string(text.begin(), text.end()));
            if (GeometryNodeWindow::IsGraphFile(path))
                return path;
            Access::Log("ジオメトリグラフ（.geograph）ではありません: %s", text.c_str());
        }
        return {};
    }

    void StopLive(State& s)
    {
        Runtime::SetLiveDocument(s.LivePath, nullptr); // 保存していない変更はシーンから外れ、ファイルの内容に戻る
        s.LivePath.clear(), s.LiveRevision = 0;
    }
    void OpenNow(State& s, const filesystem::path& path)
    {
        StopLive(s);
        if (!s.Editor.Open(Utf8(ProjectPath(path)), s.Error))
            Access::Log("ジオメトリグラフを開けません: %s", s.Error.c_str());
        else
            s.Error.clear();
    }
    bool Save(State& s, bool choose)
    {
        filesystem::path path(std::u8string(s.Editor.Path().begin(), s.Editor.Path().end()));
        if ((path.empty() || choose) && !ProceduralIO::SaveFileDialog(kFilter, L"geograph", L"NewGeometryGraph", path))
            return false;
        path = ProjectPath(path);
        std::string error;
        if (!s.Editor.Save(Utf8(path), error))
        {
            s.Error = error;
            Access::Log("ジオメトリグラフを保存できません: %s", error.c_str());
            return false;
        }
        s.Error.clear();
        return true;
    }
    void SelectPlaced(const std::string& path)
    {
        const auto entity = Runtime::CreateObject(path, Utf8(filesystem::path(std::u8string(path.begin(), path.end())).stem()));
        if (entity == g_kINVALID_ENTITY)
            Access::Log("オブジェクト数の上限に達しています");
        else
            Access::Select(entity);
    }

    void DrawFileButtons()
    {
        State& s = Get();
        if (Design::Button("new", Icon::File, nullptr, "新しいグラフ"))
            s.PendingNew = true, s.AskUnsaved = s.Editor.Dirty();
        ImGui::SameLine();
        if (Design::Button("open", Icon::Open, nullptr, "開く"))
        {
            filesystem::path path;
            if (ProceduralIO::OpenFileDialog(kFilter, path))
                s.PendingOpen = path, s.AskUnsaved = s.Editor.Dirty();
        }
        ImGui::SameLine();
        if (Design::Button("save", Icon::Save, nullptr, "保存  (Ctrl+S)", false, s.Editor.Dirty() || s.Editor.Path().empty()))
            Save(s, false);
        ImGui::SameLine();
        const auto users = Runtime::Users(s.Editor.Path());
        if (s.Editor.Path().empty() || users.empty())
        {
            if (Design::Button("place", Icon::Mesh, "シーンに置く", "このグラフを使うオブジェクトを作ります。先に保存が必要です"))
                if (!s.Editor.Path().empty() || Save(s, false))
                    SelectPlaced(s.Editor.Path());
        }
        else if (Design::Button("users", Icon::Mesh, (std::to_string(users.size()) + " 個で使用中").c_str(), "使っているオブジェクトを選択します"))
            Access::Select(users.front());
    }

    void Setup(State& s)
    {
        s.Ready = true;
        GeometryNodeEditor::Host host;
        host.OnResult = [&s](const auto& result) { Runtime::PublishLive(s.LivePath, s.Editor.Parameters(), result); };
        host.PrepareSettings = [&s](GeoNodes::EvalSettings& settings) { Runtime::PrepareSettings(settings, s.Editor.Document()); };
        host.Materials = MaterialNames;
        host.Objects = [] { return SceneNames(false); };
        host.Collections = [] { return SceneNames(true); };
        host.DrawToolbarExtra = DrawFileButtons;
        host.BakeToScene = [&s](const std::string& name) {
            std::string error;
            const auto users = Runtime::Users(s.Editor.Path());
            const size_t count = Runtime::Bake(*s.Editor.Result(), name.empty() ? "Geometry" : name, users.empty() ? g_kINVALID_ENTITY : users.front(), error);
            if (count)
                Access::Log("シーンにベイクしました（%zu 個）", count);
            else
                s.Error = error;
        };
        s.Editor.SetHost(host);
    }

    void DrawUnsaved(State& s)
    {
        if (s.AskUnsaved)
            ImGui::OpenPopup(kUnsavedPopup), s.AskUnsaved = false;
        if (ImGui::BeginPopupModal(kUnsavedPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            const std::string& path = s.Editor.Path();
            ImGui::Text("「%s」の変更を保存しますか？", path.empty() ? "名前のないグラフ" : path.c_str());
            ImGui::Spacing();
            bool proceed = false, cancel = false;
            if (ImGui::Button("保存して続ける"))
                proceed = Save(s, false);
            ImGui::SameLine();
            if (ImGui::Button("変更を破棄"))
                proceed = true;
            ImGui::SameLine();
            if (ImGui::Button("キャンセル") || ImGui::IsKeyPressed(ImGuiKey_Escape))
                cancel = true;
            if (proceed || cancel)
                ImGui::CloseCurrentPopup();
            if (cancel)
                s.PendingNew = false, s.PendingOpen.clear();
            ImGui::EndPopup();
            if (!proceed)
                return;
        }
        else if (ImGui::IsPopupOpen(kUnsavedPopup))
            return;
        if (s.PendingNew)
            StopLive(s), s.Editor.New();
        else if (!s.PendingOpen.empty())
            OpenNow(s, s.PendingOpen);
        s.PendingNew = false, s.PendingOpen.clear();
    }
}

bool GeometryNodeWindow::IsGraphFile(const filesystem::path& path)
{
    return path.extension() == ".geograph";
}

void GeometryNodeWindow::Draw()
{
    State& s = Get();
    if (!s.Ready)
        Setup(s);
    // 保存していない編集も、このグラフを使うオブジェクトへすぐ反映する
    const std::string& path = s.Editor.Path();
    if (path != s.LivePath)
        StopLive(s), s.LivePath = path;
    if (!path.empty() && s.LiveRevision != s.Editor.Revision() && !ImGui::IsAnyMouseDown())
    {
        // 値をドラッグしている間は、エディター側の結果（PublishLive）だけを使う
        s.LiveRevision = s.Editor.Revision();
        Runtime::SetLiveDocument(path, std::make_shared<const GeoNodes::Document>(s.Editor.Document()));
    }
    s.Editor.Tick(ImGui::GetIO().DeltaTime);

    ImGui::SetNextWindowSize(ImVec2(1100, 640), ImGuiCond_FirstUseEver);
    if (EditorWindowRegistry::BeginEditorWindow("ジオメトリノード", &s_Visible, s.Editor.Dirty() ? ImGuiWindowFlags_UnsavedDocument : 0))
    {
        if (!s.Error.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, Design::kError);
            ImGui::TextWrapped("%s", s.Error.c_str());
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (Design::Button("dismiss", Icon::Remove, nullptr, "閉じる"))
                s.Error.clear();
        }
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, ImGuiInputFlags_RouteFocused))
            Save(s, false);
        s.Editor.Draw();
        DrawUnsaved(s);
        const ImGuiWindow* window = ImGui::GetCurrentWindow();
        if (ImGui::BeginDragDropTargetCustom(window->InnerRect, window->ID))
        {
            if (const auto dropped = AcceptGraphDrop(); !dropped.empty())
                Open(dropped);
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::End();
    if (!s_Visible && !s.Editor.Dirty())
        StopLive(s);
}

void GeometryNodeWindow::Open(const filesystem::path& path)
{
    State& s = Get();
    s_Visible = true;
    if (Utf8(ProjectPath(path)) == s.Editor.Path())
        return;
    s.PendingOpen = path, s.PendingNew = false, s.AskUnsaved = s.Editor.Dirty();
}

void GeometryNodeWindow::Create(const filesystem::path& path)
{
    GeometryNodeEditor blank;
    std::string error;
    if (blank.Save(Utf8(ProjectPath(path)), error))
        Open(path);
    else
        Access::Log("ジオメトリグラフを作成できません: %s", error.c_str());
}

EntityID GeometryNodeWindow::Place(const filesystem::path& path)
{
    const EntityID entity = Runtime::CreateObject(Utf8(ProjectPath(path)), Utf8(path.stem()));
    if (entity != g_kINVALID_ENTITY)
        Access::Select(entity);
    return entity;
}

void GeometryNodeWindow::DrawInspector(EntityID entity)
{
    auto& component = ComponentManager::GetComponentUnchecked<GeometryGraphComponent>(entity);
    static GeometryGraphComponent before; // 操作を始めたときの値。1 回のドラッグを 1 つの履歴にまとめる
    static EntityID editing = g_kINVALID_ENTITY;
    const auto edit = [&](bool changed, auto&& apply) {
        if (ImGui::IsItemActivated() || (changed && editing != entity))
            before = component, editing = entity;
        if (changed)
            apply();
        if (editing == entity && (ImGui::IsItemDeactivatedAfterEdit() || (changed && !ImGui::IsItemActive())))
        {
            const GeometryGraphComponent after = std::exchange(component, before);
            Access::RecordUndo(entity);
            component = after, editing = g_kINVALID_ENTITY;
        }
    };

    Design::PropertyLabel("グラフ");
    const float buttons = ImGui::GetFrameHeight() * 2 + 8;
    ImGui::SetNextItemWidth(-buttons);
    ImGui::InputTextWithHint("##asset", "グラフが選ばれていません", component.AssetPath.data(), component.AssetPath.size() + 1, ImGuiInputTextFlags_ReadOnly);
    const auto assign = [&](const filesystem::path& path) {
        if (path.empty())
            return;
        Access::RecordUndo(entity);
        component.AssetPath = Utf8(ProjectPath(path)), component.Parameters.clear();
    };
    if (ImGui::BeginDragDropTarget())
    {
        assign(AcceptGraphDrop());
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine(0, 4);
    if (Design::Button("pick", Icon::Open, nullptr, "グラフを選ぶ"))
    {
        filesystem::path path;
        if (ProceduralIO::OpenFileDialog(kFilter, path))
            assign(path);
    }
    ImGui::SameLine(0, 4);
    if (Design::Button("edit", Icon::Node, nullptr, "ノードで編集", false, !component.AssetPath.empty()))
        Open(filesystem::path(std::u8string(component.AssetPath.begin(), component.AssetPath.end())));

    std::string error;
    const auto document = component.AssetPath.empty() ? nullptr : Runtime::LoadDocument(component.AssetPath, error);
    if (document)
    {
        auto values = Runtime::ReadParameters(component);
        for (const auto& input : document->Root().Inputs)
        {
            if (!GeoNodes::IsNumeric(input.Type))
                continue;
            const auto it = values.find(input.Id);
            const bool overridden = it != values.end();
            GeoNodes::SocketValue value = overridden ? it->second : input.Default;
            float* v = &value.Number.x;
            const bool ranged = input.Min < input.Max;
            const float lo = ranged ? input.Min : -FLT_MAX, hi = ranged ? input.Max : FLT_MAX, speed = ranged ? (input.Max - input.Min) * 0.003f : 0.02f;
            ImGui::PushID(input.Id.c_str());
            Design::PropertyLabel((input.Name + (overridden ? " •" : "")).c_str(), overridden ? "このオブジェクトだけの値です。右クリックで既定値に戻せます" : nullptr);
            ImGui::SetNextItemWidth(-FLT_MIN);
            bool changed = false;
            switch (input.Type)
            {
                case GeoNodes::SocketType::Bool: {
                    bool on = v[0] > 0;
                    changed = ImGui::Checkbox("##v", &on), v[0] = on ? 1.0f : 0.0f;
                    break;
                }
                case GeoNodes::SocketType::Int: {
                    int n = static_cast<int>(std::lround(v[0]));
                    changed = ImGui::DragInt("##v", &n, (std::max)(speed, 0.05f), ranged ? static_cast<int>(lo) : INT_MIN, ranged ? static_cast<int>(hi) : INT_MAX, "%d", ImGuiSliderFlags_AlwaysClamp), v[0] = static_cast<float>(n);
                    break;
                }
                case GeoNodes::SocketType::Vector: changed = ImGui::DragFloat3("##v", v, speed, lo, hi, "%.3g"); break;
                case GeoNodes::SocketType::Color: changed = ImGui::ColorEdit4("##v", v, ImGuiColorEditFlags_Float); break;
                default: changed = ImGui::DragFloat("##v", v, speed, lo, hi, "%.4g", ImGuiSliderFlags_AlwaysClamp); break;
            }
            edit(changed, [&] { values[input.Id] = value, Runtime::WriteParameters(component, values); });
            if (overridden && ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                Access::RecordUndo(entity);
                values.erase(input.Id), Runtime::WriteParameters(component, values);
            }
            ImGui::PopID();
        }
    }
    const auto toggle = [&](const char* label, bool GeometryGraphComponent::*member, const char* tip) {
        Design::PropertyLabel(label, tip);
        bool on = component.*member;
        const bool changed = ImGui::Checkbox((std::string("##") + label).c_str(), &on);
        edit(changed, [&] { component.*member = on; });
    };
    toggle("有効", &GeometryGraphComponent::Enabled, nullptr);
    toggle("時間で動かす", &GeometryGraphComponent::Animate, "Scene Time や Simulation を使うグラフを、時間とともに評価し直します");
    if (component.Animate)
    {
        Design::PropertyLabel("再生速度");
        ImGui::SetNextItemWidth(-FLT_MIN);
        float scale = component.TimeScale;
        const bool changed = ImGui::DragFloat("##timescale", &scale, 0.01f, 0.0f, 10.0f, "%.2f 倍", ImGuiSliderFlags_AlwaysClamp);
        edit(changed, [&] { component.TimeScale = scale; });
    }

    const auto status = Runtime::GetStatus(entity);
    if (!error.empty() || !status.Error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, Design::kError);
        ImGui::TextWrapped("%s", (error.empty() ? status.Error : error).c_str());
        ImGui::PopStyleColor();
    }
    if (!status.Warning.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, Design::kWarning);
        ImGui::TextWrapped("%s", status.Warning.c_str());
        ImGui::PopStyleColor();
    }
    if (status.Evaluating)
        ImGui::TextDisabled("計算中…");
    else if (status.Parts)
        ImGui::TextDisabled("三角形 %zu · インスタンス %zu · GPU %.1f MB\n評価 %.1f ms · 変換 %.1f ms · 反映 %.2f ms", status.DrawnTriangles, status.Instances,
                            static_cast<double>(status.GpuBytes) / 1048576.0, status.EvaluateMs, status.PrepareMs, status.PublishMs);
}

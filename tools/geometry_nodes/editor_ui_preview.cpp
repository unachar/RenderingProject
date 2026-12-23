// エディターの外枠を、ウィンドウを作らずに Vulkan で描く。ワークスペースの配置・テーマ・表示の細かさは
// エンジンと同じソース（editorworkspace.cpp / editorpreferences.cpp）をそのまま使う。
// ジオメトリノード・プロファイラー・Render Graph の画面も実物。それ以外のパネルは、名前だけの枠で代用する。
// プロファイラーと Render Graph に渡す数値は、画面を確かめるための作り物（計測値ではない）。
//   editor_ui_preview <spv> <保存先のフォルダー> [--theme 0..5] [--size WxH] [--bench 1]
//   editor_ui_preview <spv> <以前の版の editor_workspaces.json> --migrate 1
#include "editor_stub/pch.h"
#include "../../source/editor/editordesign.h"
#include "../../source/editor/editorpreferences.h"
#include "../../source/editor/editorsearch.h"
#include "../../source/editor/editorshell.h"
#include "../../source/editor/editortheme.h"
#include "../../source/editor/editorworkspace.h"
#include "../../source/editor/geometrynodeeditor.h"
#include "../../source/editor/profilerview.h"
#include "../../source/editor/rendergraphview.h"
#include "previewrenderer.h"
#include "samplegraphs.h"
#include <chrono>
#include <fstream>
#include <json/json.h>
#include <thread>

using namespace GeoTool;
namespace Design = EditorDesign;

void EditorShell::PushToast(LogLevel, const char* text) { std::printf("toast: %s\n", text); }

// エンジンでは一時ファイルから置き換える。ここでは直接書く
bool WriteAssetFile(const std::filesystem::path& path, const std::string& contents, std::string& error)
{
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream out(path, std::ios::binary);
    out << contents;
    return out ? true : (error = "write failed", false);
}

namespace
{
    int g_Failed = 0;
#define CHECK(...)                                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(__VA_ARGS__))                                                                                            \
            ++g_Failed, std::printf("FAILED line %d  %s\n", __LINE__, #__VA_ARGS__);                                   \
    } while (0)

    struct Panel
    {
        const char *Id, *Label, *Title, *Group;
        bool Visible = false;
    };
    using namespace EditorWindowGroup;
    // editorworkspaces.cpp の登録と同じ id・表示名
    Panel g_Panels[] = {{"scene", "ビューポート", "シーンビュー", kScene}, {"hierarchy", "アウトライナー", "ヒエラルキー", kScene},
                        {"inspector", "インスペクター", "インスペクター", kScene}, {"assets", "コンテンツブラウザー", "プロジェクト", kScene},
                        {"console", "出力ログ", "ログ", kScene}, {"history", "操作履歴", "Undo History", kScene},
                        {"material", "マテリアルエディター", "マテリアルエディター", kAuthoring}, {"geometry_nodes", "ジオメトリノード", "ジオメトリノード", kAuthoring},
                        {"procedural_studio", "プロシージャルスタジオ", "プロシージャルスタジオ", kAuthoring}, {"procedural", "プロシージャルパラメーター", "プロシージャルエディター", kAuthoring},
                        {"animation", "アニメーションプレビュー", "アニメーションプレビュー", kAuthoring}, {"niagara", "Niagara（パーティクル）", "Niagara", kAuthoring},
                        {"science_settings", "科学設定", "科学設定", kAuthoring}, {"sequencer", "シーケンサー", "シーケンサー", kAuthoring}, {"textures", "テクスチャ一覧", "テクスチャ一覧", kAuthoring},
                        {"render_settings", "レンダー設定", "レンダーコントロール", kRendering}, {"atmosphere", "大気シミュレーション", "大気シミュレーション", kRendering},
                        {"clouds", "プロシージャルクラウド", "プロシージャルクラウド", kRendering}, {"raytracing", "レイトレーシング", "レイトレーシング", kRendering},
                        {"project_settings", "環境設定", "環境設定", kSettings}, {"preferences", "エディター設定", "エディター設定", kSettings},
                        {"profiler", "プロファイラー", "プロファイラー", kDebug}, {"render_graph", "Render Graph", "Render Graph", kDebug},
                        {"render_debug", "描画の概要", "描画概要", kDebug}, {"performance", "パフォーマンス", "パフォーマンス", kDebug}, {"gbuffer", "G バッファー表示", "Gバッファ", kDebug},
                        {"gpu_driven", "GPU Driven Rendering", "GPU Driven Rendering", kDebug}, {"virtual_geometry", "Nanite / LOD", "Nanite / LOD", kDebug},
                        {"asset_streaming", "Asset Streaming", "Asset Streaming", kDebug}};

    ProfilerSnapshot SampleFrame(uint64_t serial)
    {
        ProfilerSnapshot f;
        f.Serial = serial;
        const double wave = std::sin(double(serial) * 0.21) * 0.6 + (serial % 67 == 40 ? 5 : 0);
        double t = 0;
        const auto pass = [&](const char* name, double ms, std::initializer_list<std::pair<const char*, double>> children = {}) {
            f.Events.push_back({name, t, ms, 1});
            double at = t, inside = 0;
            for (const auto& [child, part] : children)
                f.Events.push_back({child, at, ms * part, 2}), at += ms * part, inside += ms * part, f.Passes.push_back({child, 0.05, ms * part, ms * part, 12});
            f.Passes.push_back({name, 0.12 + ms * 0.03, ms, ms - inside, uint64_t(ms * 20)});
            t += ms;
        };
        pass("GPU Scene", 0.3), pass("Visibility Buffer", 1.4, {{"Hi-Z", 0.2}, {"Phase 1", 0.45}, {"Phase 2", 0.3}}), pass("Shadow", 2.1 + wave, {{"VSM pages", 0.7}});
        pass("Compute GBuffer", 1.1), pass("GI", 3.0, {{"Trace", 0.55}, {"Denoise", 0.35}}), pass("Reflections", 1.9, {{"Trace", 0.5}, {"Denoise", 0.4}}), pass("MegaLights", 1.2);
        pass("Volumetrics", 0.8), pass("TSR", 1.3), pass("Post Process", 0.7);
        f.Events.insert(f.Events.begin(), {"Frame", 0, t, 0});
        f.GpuMs = t, f.CpuMs = 5.2 + wave * 0.3, f.FrameMs = t + 0.6, f.GpuValid = true;
        f.Counters = {{"描画命令（直接）", "182"}, {"ExecuteIndirect", "24"}, {"Dispatch", "311"}, {"バリア", "402"}};
        f.MemoryBudget = 3584ull << 20, f.MemoryUsed = 2890ull << 20;
        f.MemoryParts = {{"テクスチャ", 512ull << 20}, {"Virtual Geometry のページ", 256ull << 20}, {"ジオメトリグラフのインスタンス", 48ull << 20}};
        return f;
    }
    std::vector<RenderGraphSnapshot> SampleGraph()
    {
        RenderGraphSnapshot g;
        g.Name = "GPU Driven 描画（表示例）";
        const auto res = [&](const char* name, bool transient, uint64_t mb) { g.Resources.push_back({name, transient, UINT32_MAX, 0, mb << 20}); };
        res("Instances", false, 2), res("Visibility", false, 1), res("Commands", false, 1), res("Depth", false, 32), res("Hi-Z", true, 11), res("Tile Mask", true, 2), res("Exposure Histogram", true, 1), res("Lens Buffer", true, 16), res("Back Buffer", false, 8);
        const auto pass = [&](const char* name, uint32_t barriers, std::vector<RenderGraphSnapshot::Use> uses, bool compute = false, bool culled = false) {
            const uint32_t index = uint32_t(g.Passes.size());
            for (const auto& u : uses)
                if (!culled)
                    g.Resources[u.Resource].First = (std::min)(g.Resources[u.Resource].First, index), g.Resources[u.Resource].Last = (std::max)(g.Resources[u.Resource].Last, index);
            g.Passes.push_back({name, compute, culled, culled ? 0 : barriers, uses});
        };
        pass("Cull 1", 3, {{0, true, false, "SRV"}, {1, true, true, "UAV"}, {2, false, true, "UAV"}}, true), pass("Draw 1", 2, {{2, true, false, "間接引数"}, {3, false, true, "深度（書）"}});
        pass("Build Hi-Z", 2, {{3, true, false, "SRV"}, {4, false, true, "UAV"}}, true), pass("Cull 2", 3, {{4, true, false, "SRV"}, {1, true, true, "UAV"}, {2, false, true, "UAV"}}, true);
        pass("Debug Tiles", 0, {{4, true, false, "SRV"}, {5, false, true, "UAV"}}, true, true), pass("Draw 2", 2, {{2, true, false, "間接引数"}, {3, false, true, "深度（書）"}});
        pass("Histogram", 1, {{6, false, true, "UAV"}}, true), pass("Lens", 2, {{6, true, false, "SRV"}, {7, false, true, "UAV"}}, true), pass("Composite", 2, {{7, true, false, "SRV"}, {8, false, true, "RTV"}});
        g.FinalBarriers = 2, g.TransientBytes = 16ull << 20, g.SavedBytes = 12ull << 20;
        return {g};
    }

    // アウトライナーの行の作り方の比較（editorscene.cpp の drawEntity と同じ手順の部分だけを抜き出したもの）
    void OutlinerRows(int count, bool skipOffscreen)
    {
        const float line = ImGui::GetTextLineHeight(), top = ImGui::GetWindowPos().y, bottom = top + ImGui::GetWindowHeight(), margin = line * 24;
        for (int i = 0; i < count; ++i)
        {
            const float y = ImGui::GetCursorScreenPos().y;
            ImGui::PushID(i);
            if (skipOffscreen && (y + margin < top || y - margin > bottom))
                ImGui::Dummy(ImVec2(0, line));
            else
            {
                const std::string name = "Object " + std::to_string(i) + " #" + std::to_string(i);
                if (ImGui::TreeNodeEx("Entity", ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap, "    %s", name.c_str()))
                    ImGui::TreePop();
                if (ImGui::BeginPopupContextItem("EntityActions"))
                    ImGui::EndPopup();
            }
            ImGui::PopID();
        }
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
        return std::printf("usage: editor_ui_preview <spv> <folder> [--theme n] [--size WxH] [--bench 1]\n"), 1;
    uint32_t width = 1920, height = 1080;
    int theme = 5;
    bool bench = false, migrate = false;
    for (int i = 3; i + 1 < argc; i += 2)
    {
        const std::string option = argv[i];
        if (option == "--theme")
            theme = std::atoi(argv[i + 1]);
        else if (option == "--size")
            std::sscanf(argv[i + 1], "%ux%u", &width, &height);
        else if (option == "--bench")
            bench = true;
        else if (option == "--migrate")
            migrate = true;
    }
    const std::string folder = argv[2];
    VulkanDevice device(argv[1]);
    PreviewRenderer renderer(device);
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(width), float(height)), io.DeltaTime = 1.0f / 60;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.Fonts->AddFontFromFileTTF("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 16);
    EditorPreferences::Get().Theme = static_cast<EditorPreferences::ThemePreset>(theme);
    EditorPreferences::ApplyNow();
    const ImagePtr target = device.CreateImage(width, height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    if (migrate)
    {
        // 以前の版（6 ワークスペース・改訂 3）の保存ファイルを読み、利用者の配置と名前が残ることを確かめる
        const auto work = std::filesystem::temp_directory_path() / "editor_ui_preview_migration";
        std::filesystem::create_directories(work / "Save"), std::filesystem::current_path(work);
        Json::Value root;
        std::ifstream sample(argv[2]);
        sample >> root;
        std::ofstream("Save/editor_workspaces.json") << root;
        static bool shown[std::size(g_Panels)];
        auto& manager = EditorWorkspaceManager::Get();
        for (size_t i = 0; i < std::size(g_Panels); ++i)
            manager.Registry().RegisterWindow({g_Panels[i].Id, g_Panels[i].Label, g_Panels[i].Title, &shown[i], [] {}, g_Panels[i].Group, ""});
        manager.Initialize(true);
        std::string names;
        for (size_t i = 0; i < manager.WorkspaceCount(); ++i)
            names += (i == manager.ActiveWorkspace() ? "[" : "") + manager.WorkspaceName(i) + (i == manager.ActiveWorkspace() ? "] " : " ");
        std::printf("%s\n", names.c_str());
        CHECK(manager.WorkspaceCount() == 13);
        ImGui::NewFrame();
        manager.Shutdown();
        Json::Value saved;
        std::ifstream("Save/editor_workspaces.json") >> saved;
        for (const auto& before : root["workspaces"])
        {
            bool found = false;
            for (const auto& after : saved["workspaces"])
                if (after["id"] == before["id"])
                {
                    found = true;
                    CHECK(after["preset"] == before["preset"]);
                    CHECK(before["id"] == root["active"] || after["layout"] == before["layout"]); // 表示中のものは現在の配置で書き直される
                }
            CHECK(found);
        }
        std::printf("%d failed\n", g_Failed);
        return g_Failed != 0;
    }
    if (bench)
    {
        for (const int count : {1000, 5000, 15000})
        {
            double ms[2]{};
            for (int mode = 0; mode < 2; ++mode)
            {
                for (int i = 0; i < 5 + 100; ++i)
                {
                    const auto start = std::chrono::steady_clock::now();
                    ImGui::NewFrame();
                    ImGui::SetNextWindowSize(ImVec2(300, 900));
                    ImGui::Begin("Outliner");
                    OutlinerRows(count, mode == 1);
                    ImGui::End();
                    ImGui::Render();
                    if (i >= 5)
                        ms[mode] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 100;
                }
            }
            std::printf("outliner %5d rows: all rows %.3f ms, visible rows only %.3f ms (%.1fx)\n", count, ms[0], ms[1], ms[0] / ms[1]);
        }
        return 0;
    }

    // 検索：略字・日本語・語順
    using EditorSearch::Match;
    CHECK(Match("sav", "シーンを保存 save scene", "") > 0 && Match("保存", "シーンを保存", "") > 0);
    CHECK(Match("rndr grph", "render graph", "") > 0 && Match("zzz", "render graph", "") < 0);
    CHECK(Match("light 影", "directional light", "影 ライト") > 0);
    CHECK(Match("材質", "素材と材料", "") < 0); // 日本語は、飛び飛びの文字で一致させない

    GeometryNodeEditor nodes;
    PreviewSettings view;
    RenderOutput output;
    for (const auto& s : Samples())
        if (std::string(s.File) == "01_forest")
            nodes.SetDocument(s.Build()), view.Camera.Yaw = s.Yaw, view.Camera.Pitch = s.Pitch;
    GeometryNodeEditor::Host host;
    host.OnResult = [&](const auto& result) { output = BuildRenderOutput(result->Geometry), renderer.SetScene(output), view.Camera.Frame(renderer.SceneBounds(), 0.8f); };
    nodes.SetHost(host);
    ProfilerView profiler;
    for (uint64_t i = 1; i <= 240; ++i)
        profiler.Push(SampleFrame(i));
    const auto graphs = SampleGraph();
    ImagePtr viewport;

    auto& workspaces = EditorWorkspaceManager::Get();
    for (auto& p : g_Panels)
        workspaces.Registry().RegisterWindow({p.Id, p.Label, p.Title, &p.Visible,
                                              [&p, &nodes, &profiler, &graphs, &viewport, &renderer] {
                                                  const std::string id = p.Id;
                                                  if (EditorWindowRegistry::BeginEditorWindow(p.Title, &p.Visible))
                                                  {
                                                      if (id == "geometry_nodes")
                                                          nodes.Draw();
                                                      else if (id == "profiler")
                                                          profiler.Draw();
                                                      else if (id == "render_graph")
                                                          RenderGraphView::Draw(graphs);
                                                      else if (id == "preferences")
                                                          EditorPreferences::DrawPreferencesContent();
                                                      else if (id == "scene" && viewport)
                                                      {
                                                          const ImVec2 area = ImGui::GetContentRegionAvail();
                                                          const float s = (std::max)(area.x / float(viewport->Width), area.y / float(viewport->Height)), u = area.x / (s * float(viewport->Width)) * 0.5f, v = area.y / (s * float(viewport->Height)) * 0.5f;
                                                          ImGui::Image(renderer.RegisterTexture(viewport), area, ImVec2(0.5f - u, 0.5f - v), ImVec2(0.5f + u, 0.5f + v));
                                                      }
                                                      else
                                                          Design::EmptyState(VectorIcons::Icon::Panel, p.Label, "この検証ツールでは中身を表示しません");
                                                  }
                                                  ImGui::End();
                                              },
                                              p.Group, ""});
    workspaces.Initialize(false);
    const auto frame = [&](bool render) {
        workspaces.BeginFrame();
        ImGui::NewFrame();
        nodes.Tick(io.DeltaTime);
        if (ImGui::BeginMainMenuBar())
        {
            for (const char* menu : {"ファイル", "編集", "作成", "表示", "ウィンドウ", "ヘルプ"})
                if (ImGui::BeginMenu(menu))
                    ImGui::EndMenu();
            ImGui::EndMainMenuBar();
        }
        workspaces.DrawTabBar();
        // ImGuiManager::DrawDockSpace と同じ、画面全体を覆う枠の中に置く
        const ImGuiViewport* main = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(main->WorkPos), ImGui::SetNextWindowSize(main->WorkSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0)), ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
        ImGui::Begin("EditorDockSpace", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground);
        ImGui::PopStyleVar(2);
        workspaces.DrawDockSpace();
        ImGui::End();
        workspaces.Registry().DrawVisibleWindows();
        ImGui::Render();
        if (render)
            renderer.RenderUi(ImGui::GetDrawData(), *target, {0.04f, 0.04f, 0.05f, 1});
    };
    for (int i = 0; i < 1200 && (i < 10 || nodes.Evaluating()); ++i)
        frame(false), std::this_thread::sleep_for(std::chrono::milliseconds(3));
    frame(false);
    view.Width = 1600, view.Height = 900;
    viewport = renderer.Render(view);

    CHECK(workspaces.WorkspaceCount() == 11);
    static const char* const files[] = {"scene", "modeling", "geometry", "material", "lighting", "world", "terrain", "animation", "vfx", "rendering", "profiling"};
    for (size_t w = 0; w < workspaces.WorkspaceCount(); ++w)
    {
        workspaces.RequestSwitch(w);
        for (int i = 0; i < 40; ++i)
            frame(false);
        CHECK(workspaces.ActiveWorkspace() == w);
        // 既定の配置では、各区画の先頭のパネルが前面に来る（最後に現れたパネルではない）
        const auto front = [](const char* id) {
            const ImGuiWindow* window = ImGui::FindWindowByName((std::string("###EditorArea_") + id).c_str());
            return window && window->DockTabIsVisible;
        };
        static const std::pair<const char*, const char*> kFront[] = {{"assets", "console"}, {"assets", nullptr}, {"geometry_nodes", "assets"}, {"assets", "console"}, {"raytracing", "render_settings"}, {"clouds", "science_settings"},
                                                                     {"geometry_nodes", "procedural_studio"}, {"sequencer", nullptr}, {"assets", "console"}, {"render_settings", "project_settings"}, {"render_graph", "asset_streaming"}};
        CHECK(front(kFront[w].first) && (!kFront[w].second || !front(kFront[w].second)));
        nodes.Focus(false);
        for (int i = 0; i < 3; ++i)
            frame(false);
        frame(true);
        SavePng(folder + "/ws_" + files[w] + ".png", width, height, device.ReadImage(*target).data());
        std::printf("%-12s %s\n", files[w], workspaces.WorkspaceName(w).c_str());
    }
    CHECK(device.ValidationErrors() == 0);
    std::printf("%d failed\n", g_Failed);
    return g_Failed != 0;
}

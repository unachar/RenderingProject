// ノードエディターの実物（source/editor/geometrynode*.cpp）を、ウィンドウを作らずに Vulkan で動かす。
// 入力イベントを合成して実際の操作を再現し、画面を PNG に保存する。
//   geometry_nodes_studio <spv> shot <sample|file> <out.png> [--spreadsheet 1] [--theme 0..5] [--select 名前] [--size WxH] [--frame 名前]
//   geometry_nodes_studio <spv> test [画面の保存先]
//   geometry_nodes_studio <spv> bench                 大規模グラフの UI と評価の時間
#include "../../source/editor/editortheme.h"
#include "../../source/editor/geometrynodeeditor.h"
#include "previewrenderer.h"
#include "samplegraphs.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace GeoTool;

namespace
{
    int g_Failed = 0, g_Checked = 0;
    void Check(bool ok, const char* text, int line)
    {
        ++g_Checked;
        if (!ok)
            ++g_Failed, std::printf("FAILED line %d  %s\n", line, text);
    }
#define CHECK(...) Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __LINE__)
    double Milliseconds()
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
}

class Studio
{
  public:
    GeometryNodeEditor Editor;
    PreviewSettings View;
    bool ShowViewport = true;

    Studio(VulkanDevice& device, uint32_t width, uint32_t height, int theme) : m_Device(device), m_Renderer(device), m_Width(width), m_Height(height)
    {
        Context = ImGui::CreateContext();
        ImGui::SetCurrentContext(Context);
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(float(width), float(height)), io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        for (const char* font : {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "C:/Windows/Fonts/YuGothM.ttc"})
            if (std::filesystem::exists(font))
            {
                io.Fonts->AddFontFromFileTTF(font, 15);
                break;
            }
        EditorTheme::Apply(ImGui::GetStyle(), EditorTheme::MakePalette(static_cast<EditorPreferences::ThemePreset>(theme)), {});
        m_Target = device.CreateImage(width, height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        View.Grid = true;
        GeometryNodeEditor::Host host;
        host.OnResult = [this](const auto& result) {
            OutputSettings settings;
            settings.ShowPoints = true;
            const bool viewer = Editor.HasViewer() && result->HasViewer;
            if (viewer)
                settings.ColorAttribute = "viewer";
            const GeometrySet& g = viewer ? result->Viewer : result->Geometry;
            bool colored = false;
            for (const AttributeSet* a : {g.MeshData ? &g.MeshData->Attributes : nullptr, g.InstanceData ? &g.InstanceData->Attributes : nullptr})
                colored |= viewer && a && a->Find("viewer");
            if (!colored)
                settings.ColorAttribute.clear();
            m_Output = BuildRenderOutput(g, settings);
            m_Renderer.SetScene(m_Output);
            View.Mode = colored ? ShadeMode::Attribute : ShadeMode::Rendered;
            if (AutoFrame)
                View.Camera.Frame(m_Renderer.SceneBounds(), 0.72f);
            m_ViewDirty = true, ++Results;
        };
        host.Materials = [] {
            std::vector<std::string> names;
            for (const auto& m : BuiltinMaterials())
                names.push_back(std::string("builtin:") + m.Name);
            return names;
        };
        Editor.SetHost(host);
    }
    ~Studio()
    {
        if (Context)
            ImGui::DestroyContext(Context);
    }
    ImGuiContext* Context = nullptr;

    bool AutoFrame = true;
    int Results = 0;

    void Frame(bool render = false)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1.0f / 60;
        ImGui::NewFrame();
        Editor.Tick(io.DeltaTime);
        const float split = ShowViewport ? io.DisplaySize.y * 0.44f : 0;
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
        if (ShowViewport)
        {
            ImGui::SetNextWindowPos(ImVec2(0, 0)), ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, split));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("viewport", nullptr, flags);
            ImGui::PopStyleVar();
            if (render || m_ViewDirty)
            {
                View.Width = uint32_t(io.DisplaySize.x), View.Height = uint32_t(split);
                m_View = m_Renderer.Render(View), m_ViewDirty = false;
            }
            if (m_View)
                ImGui::Image(m_Renderer.RegisterTexture(m_View), ImVec2(float(m_View->Width), float(m_View->Height)));
            ImGui::End();
        }
        ImGui::SetNextWindowPos(ImVec2(0, split)), ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, io.DisplaySize.y - split));
        ImGui::Begin("Geometry Nodes", nullptr, flags);
        Editor.Draw();
        ImGui::End();
        ImGui::Render();
        // 文字のテクスチャは毎フレーム更新される。画面を保存しないフレームでも処理しておく
        if (render)
            m_Renderer.RenderUi(ImGui::GetDrawData(), *m_Target, {0.05f, 0.05f, 0.06f, 1});
        else
            for (ImTextureData* t : ImGui::GetPlatformIO().Textures)
                (void)t;
    }
    // 評価が終わるまで進める
    void Settle(int limit = 4000)
    {
        for (int i = 0; i < 3; ++i)
            Frame();
        for (int i = 0; i < limit && Editor.Evaluating(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            Frame();
        }
        for (int i = 0; i < 3; ++i)
            Frame();
    }
    void Shot(const std::string& path)
    {
        Frame(), Frame(true);
        SavePng(path, m_Width, m_Height, m_Device.ReadImage(*m_Target).data());
    }

    // ---- 操作の合成
    void Move(ImVec2 p) { ImGui::GetIO().AddMousePosEvent(p.x, p.y), Frame(); }
    void Button(int button, bool down) { ImGui::GetIO().AddMouseButtonEvent(button, down), Frame(); }
    void Click(ImVec2 p, int button = 0) { Move(p), Button(button, true), Button(button, false), Frame(); }
    void Drag(ImVec2 a, ImVec2 b, int button = 0)
    {
        Move(a), Button(button, true);
        for (int i = 1; i <= 6; ++i)
            Move(ImVec2(a.x + (b.x - a.x) * float(i) / 6, a.y + (b.y - a.y) * float(i) / 6));
        Button(button, false), Frame();
    }
    void Key(ImGuiKey key, bool ctrl = false, bool shift = false)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, ctrl), io.AddKeyEvent(ImGuiMod_Shift, shift), io.AddKeyEvent(key, true), Frame();
        io.AddKeyEvent(key, false), io.AddKeyEvent(ImGuiMod_Ctrl, false), io.AddKeyEvent(ImGuiMod_Shift, false);
        for (int i = 0; i < 3; ++i) // ポップアップが開き、入力欄にフォーカスが移るまで
            Frame();
    }
    void Type(const char* text)
    {
        for (const char* c = text; *c; ++c)
            ImGui::GetIO().AddInputCharacter(static_cast<unsigned char>(*c));
        Frame(), Frame();
    }
    const RenderOutput& Output() const { return m_Output; }

  private:
    VulkanDevice& m_Device;
    PreviewRenderer m_Renderer;
    RenderOutput m_Output;
    uint32_t m_Width, m_Height;
    ImagePtr m_Target, m_View;
    bool m_ViewDirty = true;
};

static Document Load(const std::string& name, PreviewSettings* view = nullptr)
{
    for (const auto& s : Samples())
        if (name == s.File)
        {
            if (view)
                view->Camera.Yaw = s.Yaw, view->Camera.Pitch = s.Pitch;
            return s.Build();
        }
    std::ifstream in(name, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    Document d;
    std::string error;
    if (!Document::FromJson(text.str(), d, error))
        std::printf("%s: %s\n", name.c_str(), error.c_str()), std::exit(1);
    return d;
}
static int FindNode(const Document& d, const std::string& type, int skip = 0)
{
    for (const auto& n : d.Root().Nodes)
        if (n.Type == type && skip-- == 0)
            return n.Id;
    return 0;
}

// 人がするのと同じ手順で、空のグラフから形を作る
static int RunTest(VulkanDevice& device, const std::string& directory)
{
    Studio s(device, 1500, 950, 5);
    auto& e = s.Editor;
    const auto shot = [&](const char* name) {
        if (!directory.empty())
            s.Shot(directory + "/" + name + ".png");
    };
    s.Settle();
    const ImVec2 empty(500, 800);
    CHECK(e.Document().Root().Nodes.size() == 2);

    // 1. Shift+A → 検索 → Enter で追加
    s.Click(empty);
    s.Key(ImGuiKey_A, false, true);
    s.Type("cube");
    shot("ui_add_menu");
    s.Key(ImGuiKey_Enter);
    s.Settle();
    const int cube = FindNode(e.Document(), "mesh_cube"), output = FindNode(e.Document(), "group_output");
    CHECK(cube != 0);
    if (!cube)
        return 1;
    CHECK(e.Selection().count(cube) == 1);

    // 2. ソケットからソケットへドラッグして接続 → 形が出る
    s.Drag(e.SocketScreenPosition(cube, "mesh", true), e.SocketScreenPosition(output, "geometry", false));
    s.Settle();
    CHECK(e.Document().Root().Links.size() == 1);
    CHECK(s.Output().Triangles == 12);

    // 3. 出力を空白へドラッグ → 候補から選ぶと、つながった状態で追加される
    s.Drag(e.SocketScreenPosition(cube, "mesh", true), ImVec2(e.SocketScreenPosition(cube, "mesh", true).x + 60, 880));
    s.Type("subdivide");
    s.Key(ImGuiKey_Enter);
    s.Settle();
    const int subdivide = FindNode(e.Document(), "subdivide_mesh");
    CHECK(subdivide != 0 && e.Document().Root().InputLink(subdivide, "geometry"));
    if (!subdivide)
        return shot("ui_failed"), 1;

    // 4. 元に戻す / やり直す
    s.Key(ImGuiKey_Z, true);
    CHECK(!FindNode(e.Document(), "subdivide_mesh"));
    s.Key(ImGuiKey_Y, true);
    CHECK(FindNode(e.Document(), "subdivide_mesh") == subdivide);

    // 5. 型が合わない接続は拒否され、文書は変わらない
    s.Key(ImGuiKey_Home), s.Settle();
    const size_t links = e.Document().Root().Links.size();
    s.Drag(e.SocketScreenPosition(cube, "mesh", true), e.SocketScreenPosition(subdivide, "level", false));
    CHECK(e.Document().Root().Links.size() == links);
    CHECK(!e.Document().Root().InputLink(subdivide, "level"));

    // 6. ノードを動かす
    const auto before = e.Document().Root().Find(cube)->Position;
    const ImVec2 p = e.NodeScreenPosition(cube);
    s.Drag(p, ImVec2(p.x + 40, p.y + 60));
    const auto after = e.Document().Root().Find(cube)->Position;
    CHECK(after.x > before.x + 10 && after.y > before.y + 10);

    // 7. ノードの上の値をドラッグで変える（1 回の操作が 1 つの履歴になる）
    s.Move(e.NodeScreenPosition(cube));
    const ImVec2 socket = e.SocketScreenPosition(cube, "vx", false);
    s.Drag(ImVec2(socket.x + 80, socket.y), ImVec2(socket.x + 330, socket.y));
    s.Settle();
    const auto& inputs = e.Document().Root().Find(cube)->Inputs;
    CHECK(inputs.count("vx") && inputs.at("vx").Number.x > 2);
    s.Key(ImGuiKey_Z, true), s.Settle();
    CHECK(!e.Document().Root().Find(cube)->Inputs.count("vx"));

    // 8. ミュート・折りたたみ・複製・削除
    s.Click(e.NodeScreenPosition(cube));
    s.Key(ImGuiKey_M);
    CHECK(e.Document().Root().Find(cube)->Muted);
    s.Key(ImGuiKey_M);
    const size_t count = e.Document().Root().Nodes.size();
    s.Key(ImGuiKey_D, false, true);
    CHECK(e.Document().Root().Nodes.size() == count + 1);
    s.Key(ImGuiKey_Delete);
    CHECK(e.Document().Root().Nodes.size() == count);

    // 9. グループ化 → 中に入る → 出る
    s.Key(ImGuiKey_Home), s.Frame();
    s.Click(e.NodeScreenPosition(subdivide));
    s.Key(ImGuiKey_G, true);
    s.Settle();
    CHECK(e.Document().Graphs.size() == 2 && FindNode(e.Document(), "group"));
    s.Key(ImGuiKey_Tab), s.Settle();
    shot("ui_group");
    s.Key(ImGuiKey_Tab), s.Settle();
    s.Key(ImGuiKey_G, true, true), s.Settle();
    CHECK(FindNode(e.Document(), "subdivide_mesh") != 0);

    // 10. Viewer
    s.Key(ImGuiKey_Home), s.Frame();
    s.Click(e.NodeScreenPosition(cube));
    s.Key(ImGuiKey_V), s.Settle();
    CHECK(e.HasViewer() && e.Result() && e.Result()->HasViewer && e.Result()->Viewer.MeshData);

    // 10b. 値だけのノードを見ると、その値を使う形状の上に色で表示される
    {
        Studio v(device, 1200, 800, 5);
        v.Editor.SetDocument(Load("03_rock")), v.Settle();
        v.Editor.Select(FindNode(v.Editor.Document(), "fbm")), v.Editor.ViewSelected(), v.Settle();
        CHECK(v.Editor.Result()->HasViewer && v.Editor.Result()->Viewer.MeshData && v.Editor.Result()->Viewer.MeshData->VertexCount() > 1000);
    }
    ImGui::SetCurrentContext(s.Context);

    // 11. 保存して読み直す
    std::string error;
    const auto path = (std::filesystem::temp_directory_path() / "geometry_nodes_studio_test.geograph").string();
    CHECK(e.Dirty() && e.Save(path, error) && !e.Dirty());
    const std::string saved = e.Document().ToJson();
    e.New();
    CHECK(e.Open(path, error) && e.Document().ToJson() == saved);
    s.Settle();
    CHECK(e.Result() && !e.Result()->HasError);
    std::filesystem::remove(path);

    // 12. 検索は日本語でも効く。Esc で閉じる
    s.Click(ImVec2(60, 900));
    s.Key(ImGuiKey_A, false, true);
    ImGui::GetIO().AddInputCharactersUTF8("侵食"), s.Frame(), s.Frame();
    shot("ui_search_japanese");
    s.Key(ImGuiKey_Enter), s.Settle();
    CHECK(FindNode(e.Document(), "terrain_erosion") != 0);

    // 13. どのノードの上にカーソルを置いても、設定の全種類を描いても落ちない
    Document all = Document::Create();
    float x = 0, y = 200;
    for (const auto& d : NodeLibrary::Get().All())
        if (!d.Special)
        {
            all.AddNode("main", d.Type, {x, y});
            if ((x += 220) > 2600)
                x = 0, y += 420;
        }
    e.SetDocument(all);
    s.Settle();
    for (const auto& n : e.Document().Root().Nodes)
        e.Select(n.Id), e.Focus(true), s.Frame(), s.Move(e.NodeScreenPosition(n.Id)), s.Frame();
    CHECK(e.Document().Root().Nodes.size() == all.Root().Nodes.size());

    CHECK(device.ValidationErrors() == 0);
    std::printf("%d checks, %d failed\n", g_Checked, g_Failed);
    return g_Failed ? 1 : 0;
}

// 100 / 500 / 1000 ノードの鎖と格子で、評価と画面の時間を測る
static int RunBench(VulkanDevice& device)
{
    std::printf("| nodes | links | first evaluation ms | re-evaluation ms (no change) | edit one node ms | UI frame ms (all visible) | UI frame ms (zoomed in) |\n|---|---|---|---|---|---|---|\n");
    for (const int count : {100, 500, 1000})
    {
        GraphBuilder b;
        // 実際のグラフに近い形：Field の計算が並び、合流して 1 つの形状を動かす
        const auto grid = b.Add("mesh_grid", -200, 0);
        b.Set(grid, "vx", 101.f).Set(grid, "vz", 101.f);
        GraphBuilder::Port geometry = grid;
        int made = 3, column = 0, last = 0;
        while (made < count)
        {
            const float x = float(column++) * 230;
            const auto noise = b.Add("perlin_noise", x, 240), scale = b.Add("math", x, 520), up = b.Add("combine_xyz", x, 760), set = b.Add("set_position", x + 100, 0);
            b.Set(noise, "seed", float(column)).Set(scale, "b", 0.02f).Prop(scale, "operation", 2);
            b.Link(noise, scale, "a").Link(scale, up, "y").Link(geometry, set, "geometry").Link(up, set, "offset");
            geometry = set, made += 4, last = scale.Node;
        }
        b.Finish(geometry);
        Evaluator evaluator;
        double t = Milliseconds();
        const auto first = evaluator.Run(b.Doc, {});
        const double cold = Milliseconds() - t;
        t = Milliseconds();
        evaluator.Run(b.Doc, {});
        const double warm = Milliseconds() - t;
        b.Doc.Root().Find(last)->Inputs["b"].Number.x = 0.03f;
        t = Milliseconds();
        evaluator.Run(b.Doc, {});
        const double edit = Milliseconds() - t;
        Studio s(device, 1600, 1000, 5);
        s.ShowViewport = false, s.Editor.SetDocument(b.Doc);
        s.Settle();
        const auto frames = [&] {
            const double start = Milliseconds();
            for (int i = 0; i < 60; ++i)
                s.Move(ImVec2(400 + float(i) * 5, 500));
            return (Milliseconds() - start) / 60;
        };
        const double wide = frames();
        s.Editor.Select(last), s.Editor.Focus(true), s.Frame();
        const double close = frames();
        std::printf("| %zu | %zu | %.1f | %.2f | %.1f | %.2f | %.2f |\n", b.Doc.Root().Nodes.size(), b.Doc.Root().Links.size(), cold, warm, edit, wide, close);
        if (first.HasError)
            return 1;
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc < 3)
        return std::printf("usage: geometry_nodes_studio <spv> shot|test|bench ...\n"), 1;
    VulkanDevice device(argv[1]);
    const std::string mode = argv[2];
    if (mode == "test")
        return RunTest(device, argc > 3 ? argv[3] : "");
    if (mode == "bench")
        return RunBench(device);
    if (argc < 5)
        return 1;
    uint32_t width = 1600, height = 1000;
    int theme = 5;
    std::map<std::string, std::string> options;
    for (int i = 5; i + 1 < argc; i += 2)
        options[argv[i]] = argv[i + 1];
    if (options.count("--size"))
        std::sscanf(options["--size"].c_str(), "%ux%u", &width, &height);
    if (options.count("--theme"))
        theme = std::stoi(options["--theme"]);
    Studio s(device, width, height, theme);
    s.Editor.SetDocument(Load(argv[3], &s.View));
    s.Editor.ShowSpreadsheet = options.count("--spreadsheet") != 0;
    s.Settle();
    const auto pick = [&](const std::string& type) {
        if (const int id = FindNode(s.Editor.Document(), type))
            s.Editor.Select(id);
    };
    if (options.count("--select"))
        pick(options["--select"]), s.Frame();
    if (options.count("--frame"))
        pick(options["--frame"]), s.Editor.Focus(true), s.Frame();
    if (options.count("--view"))
        pick(options["--view"]), s.Editor.ViewSelected(), s.Settle();
    s.Move(ImVec2(5, 5));
    s.Shot(argv[4]);
    return device.ValidationErrors() != 0;
}

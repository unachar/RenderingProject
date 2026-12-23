// Drives the real Code Space and Blueprint windows with synthetic keyboard and mouse input, without a display.
// The only engine parts that are replaced are the ones in stub/ and editor_stub/.
//   script_ui_test <spv folder> [folder for screenshots]
#include "pch.h"
#include "componentmanager.h"
#include "editorpreferences.h"
#include "editorshell.h"
#include "editortheme.h"
#include "harness.h"
#include "imguimanager.h"
#include "previewrenderer.h"
#include "projectmanager.h"
#include "scripting/unablueprint.h"
#include "systems/scriptsystem.h"
#include "unablueprintwindow.h"
#include "unacodespacewindow.h"
#include "world.h"
#include <fstream>
#include <imgui_internal.h>
#include <sstream>

using namespace GeoTool;
using UnaTest::Check;

void EditorShell::PushToast(LogLevel, const char* text) { std::printf("toast: %s\n", text); }

bool WriteAssetFile(const std::filesystem::path& path, const std::string& contents, std::string&)
{
    std::ofstream(path) << contents;
    return true;
}

namespace
{
    std::string Read(const std::filesystem::path& path)
    {
        std::ifstream file(path);
        std::stringstream text;
        text << file.rdbuf();
        return text.str();
    }

    class Ui
    {
      public:
        std::filesystem::path Shots;

        Ui(VulkanDevice& device, uint32_t width, uint32_t height) : m_Device(device), m_Renderer(device)
        {
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.DisplaySize = {float(width), float(height)};
            io.DeltaTime = 1.0f / 30.0f;
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
            io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
            io.Fonts->AddFontFromFileTTF("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 16);
            EditorPreferences::ApplyNow();
            m_Target = device.CreateImage(width, height, VK_FORMAT_R8G8B8A8_UNORM,
                                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        }
        std::function<void()> Window;

        void Frame(int count = 1)
        {
            for (int i = 0; i < count; ++i)
            {
                ImGui::NewFrame();
                ImGui::SetNextWindowPos({0, 0});
                ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
                Window();
                ImGui::Render();
                // Textures are uploaded when a frame is drawn, so every frame goes through the renderer.
                m_Renderer.RenderUi(ImGui::GetDrawData(), *m_Target, {0.04f, 0.04f, 0.05f, 1});
            }
        }
        void Key(ImGuiKey key, ImGuiKeyChord mods = 0)
        {
            ImGuiIO& io = ImGui::GetIO();
            const auto modifiers = [&](bool down) {
                if (mods & ImGuiMod_Ctrl) io.AddKeyEvent(ImGuiMod_Ctrl, down);
                if (mods & ImGuiMod_Shift) io.AddKeyEvent(ImGuiMod_Shift, down);
                if (mods & ImGuiMod_Alt) io.AddKeyEvent(ImGuiMod_Alt, down);
            };
            modifiers(true);
            io.AddKeyEvent(key, true);
            Frame();
            io.AddKeyEvent(key, false);
            modifiers(false);
            Frame();
        }
        void Type(const std::string& text)
        {
            for (size_t i = 0; i < text.size();)
            {
                size_t next = i + 1;
                while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xc0) == 0x80) ++next;
                if (text[i] == '\n') Key(ImGuiKey_Enter);
                else ImGui::GetIO().AddInputCharactersUTF8(text.substr(i, next - i).c_str()), Frame();
                i = next;
            }
        }
        void MoveMouse(ImVec2 p) { ImGui::GetIO().AddMousePosEvent(p.x, p.y), Frame(); }
        void Click(ImVec2 p, int button = 0)
        {
            MoveMouse(p);
            ImGui::GetIO().AddMouseButtonEvent(button, true), Frame();
            ImGui::GetIO().AddMouseButtonEvent(button, false), Frame();
        }
        void Shot(const std::string& name)
        {
            if (!Shots.empty()) SavePng((Shots / (name + ".png")).string(), m_Target->Width, m_Target->Height, m_Device.ReadImage(*m_Target).data());
        }

      private:
        VulkanDevice& m_Device;
        PreviewRenderer m_Renderer;
        ImagePtr m_Target;
    };

    const std::string kScript = R"(enum State { Idle, Run, Jump }

// 移動の速さ
@editable(0, 10)
float speed = 3.0f;
State current = State::Idle;
float[] samples = [1, 2, 3];

// 合計を返す
float Sum(float[] values, float start = 0)
{
    float total = start;
    foreach (float value in values)
        total += value;
    return total;
}

void OnUpdate(float dt)
{
    int unused = 1;
    transform.Position.x += speed * dt;
    if (current == State::Run)
    {
        Debug::Log($"合計 {Sum(samples):1}");
    }
}
)";

    void CodeSpace(Ui& ui, const std::filesystem::path& folder)
    {
        const auto path = folder / "sample.una";
        std::ofstream(path) << kScript;
        ui.Window = [] {
            bool open = true;
            UnaCodeSpaceWindow::Draw(&open);
        };
        UnaCodeSpaceWindow::OpenFile(path);
        ui.Frame(12);
        ui.Shot("codespace_01_open");
        const auto save = [&] {
            ui.Key(ImGuiKey_S, ImGuiMod_Ctrl);
            return Read(path);
        };
        const auto goTo = [&](int line) {
            ui.Key(ImGuiKey_G, ImGuiMod_Ctrl);
            ui.Frame(2);
            ui.Type(std::to_string(line));
            ui.Key(ImGuiKey_Enter);
            ui.Frame(3);
        };
        const auto undoAll = [&] {
            for (int i = 0; i < 60; ++i) ui.Key(ImGuiKey_Z, ImGuiMod_Ctrl);
            const auto text = save();
            Check(text == kScript, "undo restores the document:\n" + text);
        };
        ui.Click({500, 300});
        goTo(20);
        Check(save() == kScript, "opening, clicking and moving change nothing");

        // Typing with automatic brackets and indentation.
        ui.Key(ImGuiKey_End);
        ui.Type("\nif (speed > 1)\n{\nspeed = Math::Cla");
        ui.Frame(2);
        ui.Shot("codespace_02_completion");
        ui.Key(ImGuiKey_Tab);
        ui.Frame(2);
        ui.Type("speed, ");
        ui.Frame(2);
        ui.Shot("codespace_03_signature");
        ui.Type("0, 5);");
        auto text = save();
        Check(text.find("    int unused = 1;\n    if (speed > 1)\n    {\n        speed = Math::Clamp(speed, 0, 5);\n    }\n") !=
                  std::string::npos, "typing closes brackets, indents and completes:\n" + text);
        undoAll();

        // Line commands.
        goTo(21);
        ui.Key(ImGuiKey_Slash, ImGuiMod_Ctrl);
        ui.Frame(2);
        Check(save().find("    // transform.Position.x") != std::string::npos, "Ctrl+/ comments the line");
        ui.Key(ImGuiKey_UpArrow, ImGuiMod_Alt);
        ui.Frame(2);
        Check(save().find("    // transform.Position.x += speed * dt;\n    int unused = 1;") != std::string::npos, "Alt+Up moves the line");
        ui.Key(ImGuiKey_D, ImGuiMod_Ctrl);
        ui.Frame(2);
        ui.Key(ImGuiKey_K, ImGuiMod_Ctrl | ImGuiMod_Shift);
        ui.Frame(2);
        ui.Key(ImGuiKey_Tab, ImGuiMod_Shift);
        ui.Frame(2);
        Check(save().find("+= speed * dt;\nint unused = 1;\n    if") != std::string::npos, "duplicate, delete and outdent:\n" + save());
        undoAll();

        // Rename.
        goTo(5);
        for (int i = 0; i < 7; ++i) ui.Key(ImGuiKey_RightArrow);
        ui.Frame(2);
        ui.Key(ImGuiKey_F2);
        ui.Frame(3);
        ui.Type("velocity");
        ui.Shot("codespace_04_rename");
        ui.Key(ImGuiKey_Enter);
        ui.Frame(4);
        text = save();
        Check(text.find("float velocity = 3.0f;") != std::string::npos && text.find("+= velocity * dt") != std::string::npos,
              "F2 renames the variable everywhere:\n" + text);
        undoAll();

        // Find and replace.
        ui.Key(ImGuiKey_H, ImGuiMod_Ctrl);
        ui.Frame(3);
        ui.Type("total");
        ui.Frame(3);
        ui.Shot("codespace_05_find");
        for (int i = 0; i < 7; ++i) ui.Key(ImGuiKey_Tab); // Aa, 単語, ↑, ↓, 置換, ×, then the second field
        ui.Frame(2);
        ui.Type("result");
        ui.Key(ImGuiKey_Enter);
        ui.Frame(4);
        text = save();
        const auto count = [](const std::string& haystack, const std::string& needle) {
            size_t found = 0;
            for (size_t at = haystack.find(needle); at != std::string::npos; at = haystack.find(needle, at + 1)) ++found;
            return found;
        };
        Check(count(text, "result") == 1 && count(text, "total") == 2, "Enter replaces one match and moves on:\n" + text);
        ui.Key(ImGuiKey_Escape);
        ui.Frame(3);
        undoAll();

        // References, hover and the symbol list.
        goTo(7);
        for (int i = 0; i < 9; ++i) ui.Key(ImGuiKey_RightArrow);
        ui.Key(ImGuiKey_F12, ImGuiMod_Shift);
        ui.Frame(4);
        ui.Shot("codespace_06_references");
        ui.Key(ImGuiKey_O, ImGuiMod_Ctrl | ImGuiMod_Shift);
        ui.Frame(3);
        ui.Type("up");
        ui.Frame(2);
        ui.Shot("codespace_07_symbols");
        ui.Key(ImGuiKey_Enter);
        ui.Frame(3);
        ui.Key(ImGuiKey_End);
        ui.Type(" // here");
        Check(save().find("void OnUpdate(float dt) // here") != std::string::npos, "the symbol list jumps to the function");
        undoAll();

        // A broken line shows a squiggle and a message.
        goTo(21);
        ui.Key(ImGuiKey_End);
        ui.Type("\nsped = 1;\ntransform.Positon = float3(1, 2);");
        ui.Frame(12);
        ui.Shot("codespace_08_errors");
        undoAll();

        // Format.
        goTo(1);
        std::string messy = kScript;
        for (size_t at = messy.find("    "); at != std::string::npos; at = messy.find("    ", at)) messy.erase(at, 4);
        ui.Key(ImGuiKey_A, ImGuiMod_Ctrl);
        ImGui::SetClipboardText(messy.c_str());
        ui.Key(ImGuiKey_V, ImGuiMod_Ctrl);
        ui.Frame(2);
        Check(save() == messy, "pasting does not trigger typing helpers");
        ui.Key(ImGuiKey_F, ImGuiMod_Alt | ImGuiMod_Shift);
        ui.Frame(3);
        Check(save() == kScript, "formatting restores the indentation:\n" + save());

        // Bound to an entity: breakpoint and values while playing.
        const EntityID entity = World::CreateEntity().GetID();
        ComponentManager::AddComponent(entity, ComponentType::TRANSFORM);
        ComponentManager::AddComponent(entity, ComponentType::SCRIPT);
        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        script.SourceCode = kScript;
        World::CreateEntity();
        UnaCodeSpaceWindow::OpenForEntity(entity);
        ui.Frame(4);
        ProjectManager::s_Playing = true;
        ui.Click({500, 300});
        goTo(21);
        ui.Key(ImGuiKey_F9);
        ui.Frame(2);
        Check(script.Runtime && script.Runtime->BreakLine == 21, "F9 sets the breakpoint");
        Una::VirtualMachine::InvokeOnUpdate(*script.Runtime, entity, 0.1f);
        Check(script.Runtime->DebugFrame.Function >= 0, "OnUpdate stops there");
        ui.Frame(3);
        ui.Shot("codespace_09_breakpoint");
        ProjectManager::s_Playing = false;
        UnaCodeSpaceWindow::Shutdown();
    }

    void Blueprint(Ui& ui, const std::filesystem::path& folder)
    {
        using namespace Una::Blueprint;
        Asset asset = MakeDefaultAsset();
        const auto variable = [&](const char* name, PinType type, const char* value) {
            Variable v;
            v.Name = name, v.Type = type, v.Default = value;
            asset.Variables.push_back(v);
        };
        variable("Scores", PinType::IntArray, "3;1;2");
        variable("Total", PinType::Int, "0");
        variable("Points", PinType::Float3Array, "1,2,3;4,5,6");
        variable("Alpha", PinType::Float, "0");
        auto& graph = asset.Graphs[0];
        const auto add = [&](const char* key, float x, float y, const char* name = "") { return AddNode(asset, graph, key, x, y, name).Id; };
        const auto link = [&](uint32_t from, const char* output, uint32_t to, const char* input) {
            uint32_t a = 0, b = 0;
            for (const auto& pin : graph.FindNode(from)->Outputs) if (pin.Name == output) a = pin.Id;
            for (const auto& pin : graph.FindNode(to)->Inputs) if (pin.Name == input) b = pin.Id;
            std::string reason;
            Check(Connect(asset, graph, a, b, reason), std::string("link ") + output + " " + reason);
        };
        for (auto& node : graph.Nodes) node.X = 0, node.Y = node.Key == "Event.Tick" ? 620.0f : 0.0f;
        uint32_t begin = 0;
        for (const auto& node : graph.Nodes) if (node.Key == "Event.BeginPlay") begin = node.Id;
        const auto scores = add("Variable.Get", 20, 130, "Scores");
        const auto each = add("Flow.ForEachLoop", 280, 0);
        const auto total = add("Variable.Set", 1000, 0, "Total");
        const auto getTotal = add("Variable.Get", 620, 200, "Total");
        const auto plus = add("Math.Add", 790, 120);
        link(begin, "then", each, "exec"), link(scores, "Value", each, "Array");
        link(getTotal, "Value", plus, "A"), link(each, "ArrayElement", plus, "B");
        link(each, "LoopBody", total, "exec"), link(plus, "ReturnValue", total, "Value");
        const auto timeline = add("Flow.Timeline", 620, 330);
        const auto alpha = add("Variable.Set", 1000, 330, "Alpha");
        SetTimelineKeys(*graph.FindNode(timeline), {{0, 0}, {0.4f, 1}, {1, 0.25f}});
        link(each, "Completed", timeline, "PlayFromStart");
        link(timeline, "Update", alpha, "exec"), link(timeline, "Value", alpha, "Value");
        const auto format = add("String.Format", 640, 640, "合計 {total} 点");
        const auto print = add("Utility.PrintString", 1000, 600);
        link(alpha, "then", print, "exec"), link(format, "ReturnValue", print, "InString"), link(getTotal, "Value", format, "total");
        const auto path = folder / "sample.unabp";
        std::string error;
        Check(SaveToFile(path, asset, error), error);

        UnaBlueprintWindow::OpenFile(path);
        ui.Window = [] {
            bool open = true;
            UnaBlueprintWindow::Draw(&open);
        };
        ui.Frame(30);
        ui.Shot("blueprint_01_open");

        // Positions in the 1500 x 900 screenshot after the initial fit.
        const ImVec2 timelineHeader(760, 347);
        ui.Click(timelineHeader);
        ui.Frame(4);
        ui.Shot("blueprint_02_timeline");
        ui.Click({130, 253}); // the array variable in "My Blueprint"
        ui.Frame(4);
        ui.Shot("blueprint_03_array_variable");

        // Drag a wire from the array and look at what the palette offers.
        ui.MoveMouse({367, 223});
        ImGui::GetIO().AddMouseButtonEvent(0, true), ui.Frame(2);
        ui.MoveMouse({420, 380});
        ui.Frame(2);
        ImGui::GetIO().AddMouseButtonEvent(0, false), ui.Frame(6);
        ui.Shot("blueprint_04_palette");
        ui.Type("contains");
        ui.Frame(2);
        ui.Key(ImGuiKey_Enter);
        ui.Frame(6);
        const auto saved = [&] {
            ui.Key(ImGuiKey_S, ImGuiMod_Ctrl);
            ui.Frame(3);
            Asset loaded;
            std::string reason;
            Check(LoadFromFile(path, loaded, reason), reason);
            return loaded;
        };
        auto after = saved();
        const Node* contains = nullptr;
        for (const auto& node : after.Graphs[0].Nodes) contains = node.Key == "Array.Contains" ? &node : contains;
        Check(contains && contains->ValueType == PinType::Int && after.Graphs[0].Links.size() == asset.Graphs[0].Links.size() + 1,
              "the palette adds a connected node with the array's element type");
        Check(contains && std::fabs(contains->X) < 3000 && std::fabs(contains->Y) < 3000,
              "a new node stays where it was dropped: " + (contains ? std::to_string(contains->X) : ""));
        ui.Key(ImGuiKey_Z, ImGuiMod_Ctrl);
        ui.Frame(4);
        Check(saved().Graphs[0].Nodes.size() == asset.Graphs[0].Nodes.size(), "one undo removes the new node");

        // Select the sum and its variable, then collapse them.
        ui.Click({725, 268});
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true), ui.Frame();
        ui.Click({835, 240});
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false), ui.Frame(2);
        ui.Click({835, 240}, 1);
        ui.Frame(4);
        ui.Shot("blueprint_05_menu");
        ui.Click({905, 463}); // "関数にまとめる"
        ui.Frame(6);
        ui.Shot("blueprint_06_collapsed");
        after = saved();
        Check(after.Graphs.size() == 2 && after.Graphs[1].Kind == GraphKind::Function && after.Graphs[1].HasOutput,
              "the menu collapses the selection into a function");
        auto generated = GenerateSource(after);
        Check(CompileAndMap(generated), "the collapsed Blueprint compiles");
    }
}

int main(int argc, char** argv)
{
    if (argc < 2) return std::printf("usage: script_ui_test <spv folder> [folder for screenshots]\n"), 2;
    const auto folder = std::filesystem::temp_directory_path() / "una_script_ui_test";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    const std::filesystem::path shots = argc > 2 ? std::filesystem::absolute(argv[2]) : std::filesystem::path();
    VulkanDevice device(argv[1]);
    std::filesystem::current_path(folder); // settings files of the editor go here
    Ui ui(device, 1500, 900);
    ui.Shots = shots;
    CodeSpace(ui, folder);
    Blueprint(ui, folder);
    std::printf("%d checks, %d failed, %d Vulkan validation errors\n", UnaTest::g_Checks, UnaTest::g_Failures, device.ValidationErrors());
    std::filesystem::current_path("/");
    std::filesystem::remove_all(folder);
    return UnaTest::g_Failures != 0 || device.ValidationErrors() != 0;
}

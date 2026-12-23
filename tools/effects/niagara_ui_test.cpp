// Drives the real Niagara module graph editor with synthetic input, without a display.
//   niagara_ui_test <spv folder> [folder for screenshots]
#include "pch.h"
#include "check.h"
#include "niagara.h"
#include "niagaragraph.h"
#include "niagaragraphediting.h"
#include "../una/uidriver.h"
#include "../../External/imgui-node-editor/imgui_node_editor.h"

namespace Nodes = ax::NodeEditor;
using Kind = MaterialNodeKind;
using Niagara::ModuleKind;
using Niagara::Module;
using Niagara::System;
using Niagara::Particle;
using Niagara::MakeModule;
using Niagara::DiagnoseGraph;
using Niagara::InspectGraph;

namespace
{
    void EditingOperations()
    {
        using namespace NiagaraGraphEditing;
        MaterialGraph graph;
        graph.AddNode(Kind::Output, 0, 0);
        const auto position = graph.AddNode(Kind::WorldPosition, 0, 0), scale = graph.AddNode(Kind::Multiply, 200, 50);
        std::string error;
        graph.Connect(graph.FindNode(position)->OutputPin, graph.FindNode(scale)->InputPins[0], error);
        graph.FindNode(scale)->PinValues = {std::nanf(""), 3.0f};
        const uint64_t both[] = {position, scale};
        const auto added = Paste(graph, Copy(graph, both), 100, 300, error);
        Check(added.size() == 2 && graph.Nodes.size() == 5 && graph.Links.size() == 2, "paste keeps the inner link: " + error);
        const auto* pasted = graph.FindNode(added.at(1));
        Check(pasted->PinValues.size() == 2 && pasted->PinValues[1] == 3.0f && pasted->Position[0] == 300 && pasted->Position[1] == 350,
              "paste keeps pin values and layout");
        const uint64_t one[] = {scale};
        Paste(graph, Copy(graph, one), 0, 0, error);
        Check(graph.Links.size() == 2, "links to nodes outside the copy are dropped");
        const uint64_t output[] = {graph.Nodes[0].Id};
        Check(Copy(graph, output).Nodes.empty(), "the material output is not copied");
        // Split outputs survive.
        graph.SplitOutput(position, error);
        const uint64_t split[] = {position};
        const auto copy = Paste(graph, Copy(graph, split), 0, 0, error);
        Check(copy.size() == 1 && graph.FindNode(copy[0])->SplitPins.size() == 3, "paste keeps split pins");

        const std::vector<Rect> rects{{1, 0, 0, 100, 20}, {2, 500, 40, 50, 20}, {3, 130, 90, 70, 20}};
        const auto spread = Align(rects, Arrange::SpreadX);
        Check(spread[1].Node == 3 && spread[1].X == 265 && spread[2].X == 500, "equal gaps, ends fixed");
        for (const auto& rect : Align(rects, Arrange::Right))
        {
            Check(rect.X + rect.Width == 550, "right edges");
        }
        const auto* comment = graph.FindNode(AddComment(graph, rects, 0, 0));
        Check(comment->Position[0] < 0 && comment->Position[1] < -40 && comment->GroupSize[0] > 550, "the comment surrounds the nodes");
    }

    void Diagnostics()
    {
        System system;
        Module module = MakeModule(ModuleKind::CustomGraph);
        const auto unused = module.Graph.AddNode(Kind::Time, 0, 0), missing = module.Graph.AddNode(Kind::ScalarParameter, 0, 0),
                   texture = module.Graph.AddNode(Kind::TextureSample, 0, 0);
        module.Graph.FindNode(missing)->Name = "Nothing";
        module.Target = Niagara::Attribute::Size;
        const auto problems = DiagnoseGraph(module, system);
        const auto has = [&](uint64_t node, bool error, const std::string& part) {
            return std::any_of(problems.begin(), problems.end(), [&](const auto& p) {
                return p.Node == node && p.Error == error && p.Message.find(part) != std::string::npos;
            });
        };
        Check(has(unused, false, "出力につながっていない"), "unused node");
        Check(has(missing, true, "Nothing"), "missing parameter");
        Check(has(texture, true, "使えない"), "unsupported node");
        Check(has(module.Graph.FindPinNode(module.OutputPin)->Id, true, "成分"), "wrong output width");
        module.Target = Niagara::Attribute::Velocity;
        for (const auto id : {unused, missing, texture})
        {
            module.Graph.RemoveNode(id);
        }
        Check(DiagnoseGraph(module, system).empty(), "a valid graph has no problems");
    }
}

int main(int argc, char** argv)
{
    EditingOperations();
    Diagnostics();

    VulkanDevice device(argc > 1 ? argv[1] : "spv");
    int errors = 0;
    {
        Ui ui(device, 1500, 860);
        if (argc > 2)
        {
            ui.Shots = argv[2];
        }
        // velocity = lerp(velocity, position swizzled * 2, noise)
        System system = Niagara::MakeDefaultSystem();
        system.Parameters.push_back({"User.Strength", Niagara::ParameterType::Float, Niagara::ParameterScope::User, {2, 0, 0, 0}});
        Module module = MakeModule(ModuleKind::CustomGraph);
        auto& graph = module.Graph;
        graph.RemoveNode(graph.FindPinNode(module.OutputPin)->Id);
        std::string error;
        const auto add = [&](Kind kind, float x, float y) { return graph.AddNode(kind, x, y); };
        const auto link = [&](uint64_t from, uint64_t to, size_t pin) {
            Check(graph.Connect(graph.FindNode(from)->OutputPin, graph.FindNode(to)->InputPins[pin], error), "link: " + error);
        };
        const auto velocity = add(Kind::VectorParameter, 40, 60), position = add(Kind::WorldPosition, 40, 300),
                   swizzle = add(Kind::Swizzle, 330, 300), strength = add(Kind::ScalarParameter, 330, 470),
                   scale = add(Kind::Multiply, 620, 300), noise = add(Kind::Noise, 620, 480), mix = add(Kind::Lerp, 920, 160),
                   unused = add(Kind::Time, 920, 480);
        graph.FindNode(velocity)->Name = "Particles.Velocity";
        graph.FindNode(strength)->Name = "User.Strength";
        link(position, swizzle, 0), link(swizzle, scale, 0), link(strength, scale, 1);
        link(velocity, mix, 0), link(scale, mix, 1), link(noise, mix, 2);
        module.OutputPin = graph.FindNode(mix)->OutputPin;
        Particle particle;
        particle.Position = {1, 2, 3};
        particle.Velocity = {0.5f, 0, -0.5f};
        const auto values = InspectGraph(module, system, particle, 1.5f);
        Check(values.at(swizzle).Value[0] == 3 && values.at(swizzle).Value[2] == 1 && values.at(scale).Value[0] == 6 &&
                  values.at(unused).Value[0] == 1.5f, "inspected values, including unused nodes");

        Nodes::Config config;
        config.SettingsFile = nullptr;
        auto* context = Nodes::CreateEditor(&config);
        Nodes::SetCurrentEditor(context);
        for (const auto& node : graph.Nodes)
        {
            Nodes::SetNodePosition(Nodes::NodeId(node.Id), {node.Position[0], node.Position[1]});
        }
        Nodes::SetCurrentEditor(nullptr);
        bool maximized = false, minimap = false, showValues = true;
        std::string diagnostic;
        int edits = 0;
        ui.Window = [&] {
            ImGui::Begin("Niagara", nullptr, ImGuiWindowFlags_NoCollapse);
            NiagaraGraph::ViewState view{maximized, minimap, showValues};
            edits += NiagaraGraph::Draw(module, context, diagnostic, view, {system, &particle, 1.5f});
            ImGui::End();
        };
        ui.Frame(8);
        Check(edits == 0, "opening a graph is not an edit");
        ui.Shot("niagara_01_graph");
        const auto screen = [&](uint64_t id, float x, float y) {
            Nodes::SetCurrentEditor(context);
            const auto p = Nodes::GetNodePosition(Nodes::NodeId(id));
            const auto s = Nodes::CanvasToScreen({p.x + x, p.y + y});
            Nodes::SetCurrentEditor(nullptr);
            return s;
        };
        const size_t before = graph.Nodes.size();
        ui.Click(screen(scale, 60, 12));
        ui.Key(ImGuiKey_D, ImGuiMod_Ctrl);
        ui.Frame(3);
        Check(graph.Nodes.size() == before + 1 && graph.Nodes.back().Kind == Kind::Multiply, "Ctrl+D duplicates");
        ui.Key(ImGuiKey_Delete);
        ui.Frame(3);
        Check(graph.Nodes.size() == before, "Delete removes the copy only");
        ui.Click(screen(swizzle, 60, 12));
        ui.Key(ImGuiKey_C, ImGuiMod_Ctrl);
        ui.MoveMouse({700, 780});
        ui.Key(ImGuiKey_V, ImGuiMod_Ctrl);
        ui.Frame(3);
        Check(graph.Nodes.size() == before + 1 && graph.Nodes.back().Kind == Kind::Swizzle && graph.Nodes.back().Value[0] == 2, "copy and paste");
        ui.Key(ImGuiKey_C);
        ui.Frame(3);
        Check(graph.Nodes.back().Kind == Kind::Group, "C adds a comment");
        ui.Shot("niagara_02_comment");
        // Drag from the output of Noise into empty space: only nodes that accept it are offered.
        const auto pin = screen(noise, 221, 13);
        ui.MoveMouse(pin);
        ImGui::GetIO().AddMouseButtonEvent(0, true), ui.Frame();
        ui.MoveMouse({1150, 640}), ui.MoveMouse({1180, 660}), ui.Frame(2);
        ImGui::GetIO().AddMouseButtonEvent(0, false), ui.Frame(3);
        ui.Type("sine");
        ui.Frame(2);
        ui.Shot("niagara_03_palette");
        const size_t links = graph.Links.size();
        ui.Key(ImGuiKey_Enter);
        ui.Frame(3);
        Check(graph.Nodes.back().Kind == Kind::Sine && graph.Links.size() == links + 1, "a node added from a pin is connected");
        // The parameter list.
        ui.Click(screen(velocity, 213, 46));
        ui.Frame(3);
        ui.Shot("niagara_04_parameters");
        std::string message;
        Check(edits > 0 && graph.Validate(message), "the edited graph is valid: " + message);
        Nodes::DestroyEditor(context);
        ui.Window = [] {};
        ImGui::DestroyContext();
        errors = device.ValidationErrors();
    }
    std::printf("%d checks, %d failed, %d Vulkan validation errors\n", g_Checks, g_Failures, errors);
    return g_Failures || errors ? 1 : 0;
}

// Material graph nodes have three implementations: the CPU evaluator (previews and bakes), the runtime program that the
// scene shaders interpret, and generated HLSL. The same graph must give the same colour in all of them.
//   material_test <folder for shaders>
#include "pch.h"
#include "check.h"
#include "materialgraphcompiler.h"
#include "materialgraphevaluator.h"
#include "vulkandevice.h"
#include <cmath>
#include <fstream>
#include <map>
#include <set>

using Kind = MaterialNodeKind;
using Type = MaterialGraphType;

namespace
{
    struct Point
    {
        float Position[3], Time;
        float Normal[4];
        float UV[4];
    };

    struct Case
    {
        std::string Name;
        Kind NodeKind = Kind::Constant;
        MaterialGraph Graph;
        uint64_t Node = 0;
        int Components = 1;
        bool Runtime = false;
    };

    std::vector<Point> MakePoints()
    {
        std::vector<Point> points;
        uint32_t state = 7;
        const auto random = [&] {
            state ^= state << 13, state ^= state >> 17, state ^= state << 5;
            return float(state >> 8) / 16777216.0f;
        };
        for (int i = 0; i < 64; ++i)
        {
            Point p{};
            float length = 0;
            for (int c = 0; c < 3; ++c)
            {
                p.Position[c] = random() * 2 - 1;
                p.Normal[c] = random() * 2 - 1;
                length += p.Normal[c] * p.Normal[c];
            }
            for (int c = 0; c < 3; ++c)
            {
                p.Normal[c] /= std::sqrt(length);
            }
            p.Time = random() * 5;
            p.UV[0] = random(), p.UV[1] = random();
            points.push_back(p);
        }
        return points;
    }

    // Values that do not exist outside the engine, or that depend on neighbouring pixels.
    const std::set<Kind> kNotComparable = {
        Kind::DDX, Kind::DDY, Kind::NormalFromHeight, Kind::AntialiasedTextureMask,                         // screen derivatives
        Kind::PixelDepth, Kind::ScreenPosition, Kind::CameraPosition,        // the preview uses a fixed camera
        Kind::CameraDistance, Kind::DistanceFade, Kind::DitherOpacity, Kind::DepthFade,
        Kind::SceneTexture, Kind::ViewSize, Kind::SceneTexelSize,
        Kind::CustomHLSL};                                                    // the user's own code

    std::vector<Case> MakeCases()
    {
        std::vector<Case> cases;
        for (const auto& definition : MaterialGraph::Definitions())
        {
            const auto kind = definition.Kind;
            if (kind == Kind::Output || kind == Kind::Group || kind == Kind::FunctionCall || kind == Kind::FunctionInput ||
                kind == Kind::FunctionOutput || kind == Kind::NamedRerouteUsage || definition.OutputType == Type::Shading ||
                kNotComparable.contains(kind))
            {
                continue;
            }
            for (int variant = 0; variant < 3; ++variant)
            {
                Case test;
                test.NodeKind = kind;
                test.Name = std::string(definition.Name) + (variant == 1 ? " (connected)" : variant ? " (whole numbers, zero and negative)" : "");
                auto& graph = test.Graph;
                graph.AddNode(Kind::Output, 0, 0);
                test.Node = graph.AddNode(kind, 0, 0);
                const auto* node = graph.FindNode(test.Node);
                if (!node || (variant && node->InputPins.empty()))
                {
                    continue;
                }
                std::string error;
                const auto pins = node->InputPins;
                if (variant == 2)
                {
                    // Every numeric or scalar input receives -3..2, where square roots, logarithms and divisions break.
                    size_t used = 0;
                    for (size_t pin = 0; pin < pins.size() && pin < definition.Inputs.size(); ++pin)
                    {
                        const auto type = definition.Inputs[pin].Type;
                        if (type == Type::Vector2 || (definition.Inputs.size() > 5 && type == Type::Scalar))
                        {
                            continue;
                        }
                        const auto scale = graph.AddNode(Kind::Multiply, 0, 0), floor = graph.AddNode(Kind::Floor, 0, 0),
                                   order = graph.AddNode(Kind::Swizzle, 0, 0);
                        graph.FindNode(order)->Value = used % 3 == 0   ? std::array<float, 4>{0, 1, 2, -1}
                                                       : used % 3 == 1 ? std::array<float, 4>{1, 2, 0, -1}
                                                                       : std::array<float, 4>{2, 0, 1, -1};
                        if (type == Type::Scalar || (kind == Kind::AppendVector && pin == 1))
                        {
                            graph.FindNode(order)->Value = {float(used % 3), -1, -1, -1};
                        }
                        graph.FindNode(scale)->PinValues = {std::nanf(""), 3};
                        const auto connect = [&](uint64_t from, uint64_t to) {
                            graph.Connect(graph.FindNode(from)->OutputPin, graph.FindNode(to)->InputPins[0], error);
                        };
                        connect(graph.AddNode(Kind::WorldPosition, 0, 0), scale);
                        connect(scale, floor);
                        connect(floor, order);
                        ++used;
                        graph.Connect(graph.FindNode(order)->OutputPin, pins[pin], error);
                    }
                    if (used)
                    {
                        cases.push_back(std::move(test));
                    }
                    continue;
                }
                for (size_t pin = 0; variant && pin < pins.size() && pin < definition.Inputs.size(); ++pin)
                {
                    const auto type = definition.Inputs[pin].Type;
                    // Scalars keep their defaults except the first: ranges such as octave counts stay meaningful.
                    const Kind source = type == Type::Vector2 ? Kind::UV
                                        : type == Type::Vector3 || type == Type::Numeric ? Kind::WorldPosition
                                                                                          : Kind::Time;
                    if (source == Kind::Time && pin != 0)
                    {
                        continue;
                    }
                    if (kind == Kind::AppendVector && pin == 1)
                    {
                        graph.Connect(graph.FindNode(graph.AddNode(Kind::Time, 0, 0))->OutputPin, pins[pin], error);
                        continue;
                    }
                    graph.Connect(graph.FindNode(graph.AddNode(source, 0, 0))->OutputPin, pins[pin], error);
                }
                cases.push_back(std::move(test));
            }
        }
        return cases;
    }

    bool CompileShader(const std::filesystem::path& folder, int mode)
    {
        const std::string name = mode ? "material_generated" : "material_runtime";
        const auto root = std::filesystem::path(EFFECTS_TEST_DIR);
        // Written next to generated_nodes.hlsl, so the engine shaders need absolute paths.
        std::ifstream file(root / "material_nodes.hlsl");
        std::string text(std::istreambuf_iterator<char>(file), {});
        for (size_t at = 0; (at = text.find("../../shader", at)) != std::string::npos;)
        {
            const auto engine = std::filesystem::canonical(EFFECTS_ROOT).string();
            text.replace(at, 5, engine);
            at += engine.size();
        }
        std::ofstream(folder / (name + ".hlsl")) << "#define MODE " << mode << "\n" << text;
        const auto command = "python3 '" + (root / "compile_material_shader.py").string() + "' '" + (folder / (name + ".hlsl")).string() +
                             "' '" + (folder / (name + ".spv")).string() + "'";
        return std::system(command.c_str()) == 0;
    }
}

namespace
{
    void UnusedNodes()
    {
        MaterialGraph graph;
        graph.AddNode(Kind::Output, 0, 0);
        std::string error;
        const auto color = graph.AddNode(Kind::Constant3Vector, 0, 0), stray = graph.AddNode(Kind::Sine, 0, 0),
                   strayInput = graph.AddNode(Kind::Time, 0, 0), declaration = graph.AddNode(Kind::NamedRerouteDeclaration, 0, 0);
        const auto usage = graph.AddNamedRerouteUsage(declaration, 0, 0);
        graph.AddNode(Kind::Group, 0, 0);
        graph.Connect(graph.FindNode(color)->OutputPin, graph.FindNode(declaration)->InputPins[0], error);
        graph.Connect(graph.FindNode(strayInput)->OutputPin, graph.FindNode(stray)->InputPins[0], error);
        Check(graph.UnusedNodes() == std::vector<uint64_t>{color, stray, strayInput, declaration, usage}, "nothing reaches the output yet");
        graph.Connect(graph.FindNode(usage)->OutputPin, graph.Nodes[0].InputPins[0], error);
        Check(graph.UnusedNodes() == std::vector<uint64_t>{stray, strayInput}, "a named reroute keeps its source: " + error);
        for (const auto id : graph.UnusedNodes())
        {
            graph.RemoveNode(id);
        }
        Check(graph.UnusedNodes().empty() && graph.Nodes.size() == 5 && graph.Validate(error), "clean up: " + error);
    }
}

int main(int argc, char** argv)
{
    UnusedNodes();
    std::filesystem::path folder = std::filesystem::absolute(argc > 1 ? argv[1] : "shaders");
    std::filesystem::create_directories(folder);
    std::filesystem::current_path(EFFECTS_ROOT); // the compiler finds shader/hlsl from here
    auto cases = MakeCases();
    const auto points = MakePoints();

    // ---- Compile every case for both GPU paths
    std::vector<std::array<float, 4>> programs(cases.size() * 1024);
    std::string helpers, functions, dispatch;
    std::vector<Case> kept;
    std::string skipped;
    for (auto& test : cases)
    {
        const auto resolve = [](AssetHandle, MaterialSamplerType) { return 0; };
        MaterialGraphVm::Options options;
        options.TargetNode = test.Node;
        const auto program = MaterialGraphVm::Compile(test.Graph, resolve, options);
        const auto generated = MaterialGraphCompiler::Generate(test.Graph, test.Node);
        if (!generated.Success)
        {
            skipped += "  " + test.Name + ": " + generated.Error + "\n";
            continue;
        }
        const size_t index = kept.size();
        test.Runtime = program.Success;
        test.Components = generated.TargetDimensions;
        if (program.Success)
        {
            std::copy(program.Texels.begin(), program.Texels.end(), programs.begin() + index * 1024);
        }
        else
        {
            skipped += "  " + test.Name + " (runtime only): " + program.Error + "\n";
        }
        const auto at = generated.Hlsl.find("float4 EvaluateMaterialNode(");
        // Helpers differ only by the optional libraries, so the longest version contains all of them.
        if (auto text = generated.Hlsl.substr(0, at); text.size() > helpers.size())
        {
            helpers = std::move(text);
        }
        auto body = generated.Hlsl.substr(at);
        body.replace(body.find("EvaluateMaterialNode"), 20, "EvaluateNode" + std::to_string(index));
        for (size_t i = 0; i < generated.Parameters.size(); ++i)
        {
            const auto& v = generated.Parameters[i];
            const std::string name = "GraphParameters[" + std::to_string(i) + "]";
            for (size_t found; (found = body.find(name)) != std::string::npos;)
            {
                body.replace(found, name.size(), "float4(" + std::to_string(v[0]) + "," + std::to_string(v[1]) + "," +
                                                     std::to_string(v[2]) + "," + std::to_string(v[3]) + ")");
            }
        }
        functions += body;
        dispatch += "case " + std::to_string(index) + ": return EvaluateNode" + std::to_string(index) + "(context);\n";
        kept.push_back(std::move(test));
    }
    std::ofstream(folder / "generated_nodes.hlsl")
        << helpers << functions << "\nfloat4 EvaluateGenerated(uint graph, MaterialGraphContext context) { switch (graph) {\n" << dispatch
        << "default: return 0; } }\n";
    const bool compiled = CompileShader(folder, 0) & CompileShader(folder, 1);
    if (!Check(compiled, "both shaders compile"))
    {
        return 1;
    }

    // ---- Run
    int errors = 0;
    std::vector<std::array<float, 4>> results[2];
    {
        GeoTool::VulkanDevice device(folder.string());
        const auto pointBuffer = device.CreateBuffer(points.size() * sizeof(Point), sizeof(Point), points.data());
        const auto programBuffer = device.CreateBuffer(programs.size() * 16, 16, programs.data());
        const std::vector<uint8_t> white(4, 255);
        const auto texture = device.CreateImage(1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                                VK_SAMPLE_COUNT_1_BIT, white.data());
        const uint32_t settings[4] = {uint32_t(points.size()), uint32_t(kept.size()), 0, 0};
        for (int mode = 0; mode < 2; ++mode)
        {
            VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                          device.Shader(mode ? "material_generated" : "material_runtime"), "main", nullptr};
            info.layout = device.Layout();
            VkPipeline pipeline = nullptr;
            VK(vkCreateComputePipelines(device.Handle(), nullptr, 1, &info, nullptr, &pipeline));
            results[mode].resize(points.size() * kept.size());
            const auto output = device.CreateBuffer(results[mode].size() * 16, 16);
            const auto set = device.Bind({{0, pointBuffer}, {1, programBuffer}, {16, output}}, settings, sizeof(settings), {{40, texture.get()}});
            const auto commands = device.Commands();
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, device.Layout(), 0, 1, &set, 0, nullptr);
            vkCmdDispatch(commands, 1, uint32_t(kept.size()), 1);
            device.Read(output, 0, results[mode].size() * 16, results[mode].data());
            vkDestroyPipeline(device.Handle(), pipeline, nullptr);
        }
        errors = device.ValidationErrors();
    }

    // ---- Compare with the CPU
    const auto sampler = [](AssetHandle, float, float, bool, float out[4]) {
        out[0] = out[1] = out[2] = out[3] = 1;
        return true;
    };
    for (size_t index = 0; index < kept.size(); ++index)
    {
        const auto& test = kept[index];
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(test.Graph, topology);
        MaterialGraphEval::Evaluator evaluator(test.Graph, topology, sampler);
        const int components = std::clamp(test.Components, 1, 4);
        int worst[2] = {-1, -1}, bad[2] = {};
        std::string detail[2];
        for (size_t i = 0; i < points.size(); ++i)
        {
            const auto& p = points[i];
            MaterialGraphEval::Context context;
            std::copy_n(p.UV, 2, context.UV);
            std::copy_n(p.Position, 3, context.Position);
            std::copy_n(p.Normal, 3, context.Normal);
            context.Time = p.Time;
            evaluator.Reset(context);
            const auto cpu = evaluator.Node(topology.Index.at(test.Node));
            for (int mode = 0; mode < 2; ++mode)
            {
                const auto& gpu = results[mode][index * points.size() + i];
                bool same = true;
                for (int c = 0; c < components; ++c)
                {
                    const float a = cpu.V[c], b = gpu[c];
                    same &= (std::isnan(a) && std::isnan(b)) || a == b || std::abs(a - b) <= 2e-3f * (1 + std::abs(a));
                }
                if (!same && bad[mode]++ == 0)
                {
                    char text[256];
                    snprintf(text, sizeof(text), "CPU (%g %g %g %g) GPU (%g %g %g %g)", cpu.V[0], cpu.V[1], cpu.V[2], cpu.V[3], gpu[0],
                             gpu[1], gpu[2], gpu[3]);
                    detail[mode] = text;
                }
            }
        }
        for (int mode = 0; mode < 2; ++mode)
        {
            if (mode == 1 || test.Runtime)
            {
                // One point in 64 may sit on a discontinuity where rounding decides the side.
                // The value-noise hash keeps the low bits of a large product, which fused multiply-adds change.
                Check(bad[mode] <= (test.NodeKind == Kind::Noise ? 4 : 1), test.Name + (mode ? " generated: " : " runtime: ") + std::to_string(bad[mode]) + "/64 " +
                                          std::to_string(components) + "c " + detail[mode]);
            }
        }
    }
    std::printf("Not compared:\n%s%zu cases, %d checks, %d failed, %d Vulkan validation errors\n", skipped.c_str(), kept.size(), g_Checks,
                g_Failures, errors);
    return g_Failures || errors ? 1 : 0;
}

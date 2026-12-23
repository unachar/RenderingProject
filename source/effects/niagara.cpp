#include "pch.h"
#include "niagara.h"
#include "niagaragpu.h"
#include "../assets/materialgraphmath.h"
#include <json/json.h>
#include <cmath>
#include <chrono>
#include <fstream>
#include <limits>
#include <optional>
#include <unordered_set>

namespace Niagara
{
    namespace
    {
        constexpr float StepSeconds = 1.0f / 60.0f;
        constexpr size_t MaxEmitters = 128, MaxModules = 128, MaxParameters = 1024;
        constexpr uint32_t MaxParticleCount = 200000;
        constexpr uint64_t MaxIdentity = uint64_t(1) << 52;
        constexpr uint64_t MaxSteps = 60 * 60 * 24;
        using Vector = std::array<float, 4>;
        using Kind = MaterialNodeKind;

        int Components(ParameterType type)
        {
            if (type == ParameterType::Vector2)
            {
                return 2;
            }
            if (type == ParameterType::Vector3)
            {
                return 3;
            }
            if (type == ParameterType::Vector4 || type == ParameterType::Color)
            {
                return 4;
            }
            return 1;
        }

        bool Finite(const Vector& value)
        {
            return std::all_of(value.begin(), value.end(), [](float v) {
                return std::isfinite(v) && std::abs(v) <= 1e7f;
            });
        }

        bool Int32Value(float value)
        {
            const double widened = value;
            return std::isfinite(value) && std::trunc(value) == value &&
                   widened >= static_cast<double>((std::numeric_limits<int32_t>::min)()) &&
                   widened <= static_cast<double>((std::numeric_limits<int32_t>::max)());
        }

        const Parameter* FindParameter(const System& system, const std::string& name)
        {
            for (const auto& parameter : system.Parameters)
            {
                if (parameter.Name == name)
                {
                    return &parameter;
                }
            }
            return nullptr;
        }

        int ModuleComponents(const Module& module)
        {
            switch (module.Kind)
            {
                case ModuleKind::Initialize:
                case ModuleKind::ColorOverLife:
                case ModuleKind::ConeVelocity:
                case ModuleKind::PointAttraction:
                case ModuleKind::VortexForce:
                case ModuleKind::RenderRadialWave:
                case ModuleKind::RenderSpeedColor:
                case ModuleKind::SurfaceSlide:
                case ModuleKind::SplineFlow:
                case ModuleKind::ImpactSplitBurst:
                case ModuleKind::SpriteRotation:
                case ModuleKind::WindForce:
                    return 4;
                case ModuleKind::SceneDepthCollision:
                    return 3;
                case ModuleKind::Velocity:
                case ModuleKind::Gravity:
                case ModuleKind::Noise:
                case ModuleKind::BoxLocation:
                case ModuleKind::PulseScale:
                case ModuleKind::VFXDistanceBudget:
                case ModuleKind::ShapeLocation:
                case ModuleKind::KillVolume:
                case ModuleKind::VelocityStretch:
                    return 3;
                default:
                    return 1;
            }
        }

        bool ValidOption(float value, int count)
        {
            return value >= 0.0f && value < static_cast<float>(count) && std::trunc(value) == value;
        }

        bool ValidStretch(const Vector& value)
        {
            return value[0] >= 0.0f && value[1] >= 1.0f && value[2] >= 0.0f;
        }

        constexpr const char* StretchError =
            "Velocity Stretch needs a nonnegative scale and speed and a maximum length of at least 1.";

        int AttributeComponents(Attribute attribute)
        {
            if (attribute == Attribute::Position || attribute == Attribute::Velocity)
            {
                return 3;
            }
            return attribute == Attribute::Color ? 4 : 1;
        }

        constexpr BuiltinInput Builtins[] = {
            {"Particles.Position", 3, "粒子の位置"},
            {"Particles.Velocity", 3, "粒子の速度 (m/s)"},
            {"Particles.Color", 4, "粒子の色"},
            {"Particles.Age", 1, "生まれてからの時間 (秒)"},
            {"Particles.NormalizedAge", 1, "寿命に対する割合 (0〜1)"},
            {"Particles.Size", 1, "粒子の大きさ (m)"},
            {"Particles.Lifetime", 1, "粒子の寿命 (秒)"},
            {"Particles.Rotation", 1, "スプライトの回転 (度)"},
            {"Particles.CustomX", 1, "自由に使える値 X"},
            {"Particles.CustomY", 1, "自由に使える値 Y"},
            {"System.Time", 1, "システムの時刻 (秒)"}};

        int ParticleInputComponents(const std::string& name)
        {
            for (const auto& input : Builtins)
            {
                if (name == input.Name)
                {
                    return input.Components;
                }
            }
            return 0;
        }

        bool ParameterNode(Kind kind)
        {
            return kind == Kind::ScalarParameter || kind == Kind::VectorParameter || kind == Kind::ColorParameter ||
                   kind == Kind::Vector2Parameter;
        }

        // Nodes that need every input at once instead of one component at a time.
        // niagaragpugraph.cpp emits the same formulas; tools/effects compares both.
        bool UtilityNode(Kind kind)
        {
            switch (kind)
            {
                case Kind::AppendVector:
                case Kind::ComponentMask:
                case Kind::Swizzle:
                case Kind::If:
                case Kind::StaticSwitch:
                case Kind::RemapValueRange:
                case Kind::ConstantBiasScale:
                case Kind::Posterize:
                case Kind::SphereMask:
                case Kind::RotateAboutAxis:
                case Kind::Noise:
                case Kind::PingPong:
                case Kind::LoopPhase:
                case Kind::SinePulse:
                case Kind::SteppedTime:
                case Kind::BlackBody:
                case Kind::HueShift:
                case Kind::Desaturation:
                case Kind::Luminance:
                    return true;
                default:
                    return false;
            }
        }

        bool SupportedNode(Kind kind)
        {
            if (UtilityNode(kind))
            {
                return true;
            }
            if (MaterialGraphMath::IsUnary(kind))
            {
                return kind != Kind::DDX && kind != Kind::DDY;
            }
            if (MaterialGraphMath::IsBinary(kind) || MaterialGraphMath::IsConstantNode(kind))
            {
                return true;
            }
            switch (kind)
            {
                case Kind::Add:
                case Kind::Subtract:
                case Kind::Multiply:
                case Kind::Divide:
                case Kind::Lerp:
                case Kind::Clamp:
                case Kind::Smoothstep:
                case Kind::Normalize:
                case Kind::Dot:
                case Kind::Length:
                case Kind::Distance:
                case Kind::CrossProduct:
                case Kind::ReflectVector:
                case Kind::InverseLerp:
                case Kind::Reroute:
                case Kind::BreakVector:
                case Kind::Time:
                case Kind::Pi:
                case Kind::Output:
                case Kind::Group:
                case Kind::WorldPosition:
                case Kind::PerInstanceRandom:
                    return true;
                default:
                    return false;
            }
        }

        Vector CurveValue(const Module& module, float time, Vector fallback)
        {
            if (module.Curve.empty())
            {
                return fallback;
            }
            if (time <= module.Curve.front().Time)
            {
                return module.Curve.front().Value;
            }
            for (size_t i = 1; i < module.Curve.size(); ++i)
            {
                const auto& a = module.Curve[i - 1];
                const auto& b = module.Curve[i];
                if (time <= b.Time)
                {
                    const float t = (time - a.Time) / (b.Time - a.Time);
                    for (size_t c = 0; c < 4; ++c)
                    {
                        fallback[c] = a.Value[c] + (b.Value[c] - a.Value[c]) * t;
                    }
                    return fallback;
                }
            }
            return module.Curve.back().Value;
        }

        enum class ParticleAttr : uint8_t
        {
            None = 0,
            Position,
            Velocity,
            Color,
            Age,
            NormalizedAge,
            Size,
            Lifetime,
            Rotation,
            CustomX,
            CustomY,
            SystemTime,
        };

        ParticleAttr ResolveParticleAttr(const std::string& name)
        {
            if (name == "Particles.Position")
            {
                return ParticleAttr::Position;
            }
            if (name == "Particles.Velocity")
            {
                return ParticleAttr::Velocity;
            }
            if (name == "Particles.Color")
            {
                return ParticleAttr::Color;
            }
            if (name == "Particles.Age")
            {
                return ParticleAttr::Age;
            }
            if (name == "Particles.NormalizedAge")
            {
                return ParticleAttr::NormalizedAge;
            }
            if (name == "Particles.Size")
            {
                return ParticleAttr::Size;
            }
            if (name == "Particles.Lifetime")
            {
                return ParticleAttr::Lifetime;
            }
            if (name == "Particles.Rotation")
            {
                return ParticleAttr::Rotation;
            }
            if (name == "Particles.CustomX")
            {
                return ParticleAttr::CustomX;
            }
            if (name == "Particles.CustomY")
            {
                return ParticleAttr::CustomY;
            }
            return ParticleAttr::SystemTime;
        }

        Vector ReadParticleAttr(ParticleAttr attr, const Particle& particle, float time)
        {
            switch (attr)
            {
                case ParticleAttr::Position:
                    return {particle.Position.x, particle.Position.y, particle.Position.z, 0.0f};
                case ParticleAttr::Velocity:
                    return {particle.Velocity.x, particle.Velocity.y, particle.Velocity.z, 0.0f};
                case ParticleAttr::Color:
                    return {particle.Color.x, particle.Color.y, particle.Color.z, particle.Color.w};
                case ParticleAttr::Age:
                    return {particle.Age, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::NormalizedAge:
                    return {particle.Age / particle.Lifetime, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::Size:
                    return {particle.Size, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::Lifetime:
                    return {particle.Lifetime, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::Rotation:
                    return {particle.Rotation, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::CustomX:
                    return {particle.Custom.x, 0.0f, 0.0f, 0.0f};
                case ParticleAttr::CustomY:
                    return {particle.Custom.y, 0.0f, 0.0f, 0.0f};
                default:
                    return {time, 0.0f, 0.0f, 0.0f};
            }
        }

        struct GraphValue
        {
            Vector Value{};
            int Count = 1;
        };

        struct CompiledInput
        {
            int16_t Reg = -1;
            int8_t Component = -1;
            // An unconnected Time or Position input reads the particle, as the material graph reads the pixel.
            MaterialGraphMath::SpecialInput Default = MaterialGraphMath::SpecialInput::None;
            GraphValue Constant{};
        };

        struct CompiledNode
        {
            Kind NodeKind = Kind::Constant;
            int Count = 1;
            Vector DefaultValue{};
            int32_t ParameterIndex = -1;
            bool EmitterScoped = false;
            ParticleAttr BuiltinInput = ParticleAttr::None;
            CompiledInput Inputs[5]{};
            uint8_t InputCount = 0;
        };

        float GraphComponent(const GraphValue& value, int index)
        {
            if (value.Count == 1)
            {
                return value.Value[0];
            }
            return value.Value[(std::min)(index, value.Count - 1)];
        }

        // Widen to three components: scalars repeat, Vector2 gets a zero Z.
        XMFLOAT3 GraphVector3(const GraphValue& value)
        {
            if (value.Count == 1)
            {
                return {value.Value[0], value.Value[0], value.Value[0]};
            }
            return {value.Value[0], value.Value[1], value.Count > 2 ? value.Value[2] : 0.0f};
        }

        template <class ReadInput> GraphValue EvaluateUtility(const CompiledNode& node, const ReadInput& read)
        {
            const auto scalar = [&](int index) { return read(node.Inputs[index]).Value[0]; };
            const auto color = [](const float* rgb) { return GraphValue{{rgb[0], rgb[1], rgb[2], 0.0f}, 3}; };
            const auto single = [](float value) { return GraphValue{{value, 0.0f, 0.0f, 0.0f}, 1}; };
            GraphValue result = read(node.Inputs[0]);
            const auto each = [&](const auto& operation) {
                for (int i = 0; i < result.Count; ++i)
                {
                    result.Value[i] = operation(result.Value[i]);
                }
                return result;
            };
            switch (node.NodeKind)
            {
                case Kind::AppendVector: {
                    const GraphValue second = read(node.Inputs[1]);
                    for (int i = 0; i < second.Count && result.Count < 4; ++i)
                    {
                        result.Value[result.Count++] = second.Value[i];
                    }
                    return result;
                }
                case Kind::ComponentMask: {
                    GraphValue masked{{}, 0};
                    for (int i = 0; i < 4; ++i)
                    {
                        if (node.DefaultValue[i] > 0.5f)
                        {
                            masked.Value[masked.Count++] = result.Value[(std::min)(i, result.Count - 1)];
                        }
                    }
                    return masked.Count ? masked : single(result.Value[0]);
                }
                case Kind::Swizzle: {
                    GraphValue swizzled{{}, 0};
                    while (swizzled.Count < 4 && node.DefaultValue[swizzled.Count] >= 0.0f)
                    {
                        const int source = static_cast<int>(node.DefaultValue[swizzled.Count]);
                        swizzled.Value[swizzled.Count++] = result.Value[std::clamp(source, 0, result.Count - 1)];
                    }
                    return swizzled.Count ? swizzled : single(result.Value[0]);
                }
                case Kind::If: {
                    const float a = result.Value[0], b = scalar(1);
                    const GraphValue branches[3] = {read(node.Inputs[2]), read(node.Inputs[3]), read(node.Inputs[4])};
                    const auto& chosen = branches[a > b ? 0 : (a == b ? 1 : 2)];
                    GraphValue output{{}, (std::max)({branches[0].Count, branches[1].Count, branches[2].Count})};
                    for (int i = 0; i < output.Count; ++i)
                    {
                        output.Value[i] = GraphComponent(chosen, i);
                    }
                    return output;
                }
                case Kind::StaticSwitch:
                    return node.DefaultValue[0] > 0.5f ? result : read(node.Inputs[1]);
                case Kind::RemapValueRange: {
                    const float low = scalar(1), range = scalar(2) - low, target = scalar(3), span = scalar(4) - target;
                    return each([=](float x) {
                        return target + span * (std::abs(range) > 1e-8f ? (x - low) / range : 0.0f);
                    });
                }
                case Kind::ConstantBiasScale: {
                    const float bias = scalar(1), scale = scalar(2);
                    return each([=](float x) { return (x + bias) * scale; });
                }
                case Kind::Posterize: {
                    const float steps = (std::max)(scalar(1), 1.0f);
                    return each([=](float x) { return std::floor(x * steps) / steps; });
                }
                case Kind::SphereMask: {
                    const auto a = GraphVector3(result), b = GraphVector3(read(node.Inputs[1]));
                    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
                    return single(MaterialGraphMath::SphereMask(std::sqrt(x * x + y * y + z * z), scalar(2), scalar(3)));
                }
                case Kind::RotateAboutAxis: {
                    // Returns the offset from Position, so add it to the position (same as the material node).
                    const auto axis3 = GraphVector3(result), pivot3 = GraphVector3(read(node.Inputs[2])),
                               position3 = GraphVector3(read(node.Inputs[3]));
                    auto axis = XMLoadFloat3(&axis3);
                    axis = XMVectorGetX(XMVector3LengthSq(axis)) > 1e-16f ? XMVector3Normalize(axis)
                                                                          : XMVectorSet(0, 0, 1, 0);
                    const auto offset = XMLoadFloat3(&position3) - XMLoadFloat3(&pivot3);
                    const auto across = offset - axis * XMVector3Dot(axis, offset);
                    const float angle = scalar(1) * XM_2PI;
                    XMFLOAT3 moved;
                    XMStoreFloat3(&moved, across * (std::cos(angle) - 1.0f) +
                                              XMVector3Cross(axis, across) * std::sin(angle));
                    return {{moved.x, moved.y, moved.z, 0.0f}, 3};
                }
                case Kind::Noise: {
                    const auto position = GraphVector3(result);
                    const float scale = scalar(1);
                    return single(MaterialGraphMath::Noise(position.x * scale, position.y * scale, position.z * scale));
                }
                case Kind::PingPong: {
                    const float cycles = result.Value[0];
                    return single(1.0f - std::abs(2.0f * (cycles - std::floor(cycles)) - 1.0f));
                }
                case Kind::LoopPhase:
                case Kind::SinePulse: {
                    const float phase =
                        MaterialGraphMath::Frac(result.Value[0] / (std::max)(scalar(1), 1e-5f) + scalar(2));
                    return single(node.NodeKind == Kind::LoopPhase ? phase
                                                                   : 0.5f * (1.0f - std::cos(XM_2PI * phase)));
                }
                case Kind::SteppedTime: {
                    const float interval = (std::max)(scalar(1), 1e-5f);
                    return single(std::floor(result.Value[0] / interval) * interval);
                }
                case Kind::BlackBody: {
                    float rgb[3];
                    MaterialGraphMath::BlackBody(result.Value[0], rgb);
                    return color(rgb);
                }
                case Kind::HueShift: {
                    const auto source = GraphVector3(result);
                    float hsv[3], rgb[3];
                    MaterialGraphMath::RgbToHsv(&source.x, hsv);
                    hsv[0] = MaterialGraphMath::Frac(hsv[0] + scalar(1));
                    MaterialGraphMath::HsvToRgb(hsv, rgb);
                    return color(rgb);
                }
                case Kind::Desaturation: {
                    const auto source = GraphVector3(result);
                    const float gray = source.x * 0.3f + source.y * 0.59f + source.z * 0.11f, fraction = scalar(1);
                    const float rgb[3] = {std::lerp(source.x, gray, fraction), std::lerp(source.y, gray, fraction),
                                          std::lerp(source.z, gray, fraction)};
                    return color(rgb);
                }
                default: { // Luminance
                    const auto source = GraphVector3(result);
                    const auto& weights = MaterialGraphMath::LuminanceWeights;
                    return single(source.x * weights[0] + source.y * weights[1] + source.z * weights[2]);
                }
            }
        }

        int32_t FindParameterIndex(const System& system, const std::string& name)
        {
            for (size_t i = 0; i < system.Parameters.size(); ++i)
            {
                if (system.Parameters[i].Name == name)
                {
                    return static_cast<int32_t>(i);
                }
            }
            return -1;
        }
    } // namespace

    // Flattened topologically-sorted custom graph bytecode evaluated with zero heap allocations per particle.
    struct Runtime::CompiledGraph
    {
        std::vector<CompiledNode> Nodes;
        int16_t OutputReg = -1;
        int8_t OutputComponent = -1;
    };

    namespace
    {
        // `everyNode`, when given, receives the register of all nodes, including those the output does not use.
        std::shared_ptr<Runtime::CompiledGraph> BuildCompiledGraph(const Module& module, const System& system,
                                                                   std::unordered_map<uint64_t, int16_t>* everyNode = nullptr)
        {
            auto compiled = std::make_shared<Runtime::CompiledGraph>();
            const auto& graph = module.Graph;
            std::unordered_map<uint64_t, int16_t> nodeToReg;

            std::function<int16_t(const MaterialGraphNode&, size_t)> visitNode =
                [&](const MaterialGraphNode& node, size_t depth) -> int16_t {
                if (depth > 128)
                {
                    return -1;
                }
                if (const auto found = nodeToReg.find(node.Id); found != nodeToReg.end())
                {
                    return found->second;
                }
                if (compiled->Nodes.size() >= 128)
                {
                    return -1;
                }

                CompiledNode instruction{};
                instruction.NodeKind = node.Kind;
                instruction.DefaultValue = node.Value;
                instruction.Count = (std::max)(1, static_cast<int>(graph.ResolveOutputType(node.Id)));

                auto resolveInput = [&](size_t inputIndex) -> CompiledInput {
                    CompiledInput input{};
                    if (inputIndex >= node.InputPins.size())
                    {
                        return input;
                    }
                    if (const auto* link = graph.InputLink(node.InputPins[inputIndex]))
                    {
                        if (const auto* sourceNode = graph.FindPinNode(link->SourcePin))
                        {
                            input.Reg = visitNode(*sourceNode, depth + 1);
                            input.Component = static_cast<int8_t>(graph.OutputComponent(link->SourcePin));
                            return input;
                        }
                    }
                    input.Default = MaterialGraphMath::DefaultInput(node.Kind, inputIndex);
                    const auto& definition = MaterialGraph::Definition(node.Kind);
                    if (inputIndex < definition.Inputs.size())
                    {
                        input.Constant.Value = MaterialGraph::UnconnectedInputValue(node, inputIndex);
                        input.Constant.Count = (std::max)(1, static_cast<int>(definition.Inputs[inputIndex].Type));
                    }
                    return input;
                };

                if (ParameterNode(node.Kind))
                {
                    instruction.ParameterIndex = FindParameterIndex(system, node.Name);
                    if (instruction.ParameterIndex >= 0)
                    {
                        instruction.EmitterScoped =
                            system.Parameters[static_cast<size_t>(instruction.ParameterIndex)].Scope ==
                            ParameterScope::Emitter;
                    }
                    else
                    {
                        instruction.BuiltinInput = ResolveParticleAttr(node.Name);
                    }
                }
                else if (MaterialGraphMath::IsConstantNode(node.Kind))
                {
                    const size_t pinCount = (std::min)(node.InputPins.size(), size_t(4));
                    instruction.InputCount = static_cast<uint8_t>(pinCount);
                    for (size_t i = 0; i < pinCount; ++i)
                    {
                        if (const auto* link = graph.InputLink(node.InputPins[i]))
                        {
                            if (const auto* sourceNode = graph.FindPinNode(link->SourcePin))
                            {
                                instruction.Inputs[i].Reg = visitNode(*sourceNode, depth + 1);
                                instruction.Inputs[i].Component =
                                    static_cast<int8_t>(graph.OutputComponent(link->SourcePin));
                            }
                        }
                    }
                }
                else if (UtilityNode(node.Kind))
                {
                    instruction.InputCount = static_cast<uint8_t>((std::min)(node.InputPins.size(), size_t(5)));
                    for (size_t i = 0; i < instruction.InputCount; ++i)
                    {
                        instruction.Inputs[i] = resolveInput(i);
                    }
                }
                else if (node.Kind == Kind::ReflectVector)
                {
                    instruction.InputCount = 2;
                    instruction.Inputs[0] = resolveInput(0);
                    instruction.Inputs[1] = resolveInput(1);
                }
                else if (node.Kind != Kind::Time && node.Kind != Kind::WorldPosition &&
                         node.Kind != Kind::PerInstanceRandom && node.Kind != Kind::Pi)
                {
                    instruction.InputCount = 3;
                    instruction.Inputs[0] = resolveInput(0);
                    instruction.Inputs[1] = resolveInput(1);
                    instruction.Inputs[2] = resolveInput(2);
                }

                const auto reg = static_cast<int16_t>(compiled->Nodes.size());
                compiled->Nodes.push_back(instruction);
                nodeToReg.emplace(node.Id, reg);
                return reg;
            };

            if (const auto* outputNode = graph.FindPinNode(module.OutputPin))
            {
                compiled->OutputReg = visitNode(*outputNode, 0);
                compiled->OutputComponent = static_cast<int8_t>(graph.OutputComponent(module.OutputPin));
            }
            if (everyNode)
            {
                for (const auto& node : graph.Nodes)
                {
                    if (node.Kind != Kind::Output && node.Kind != Kind::Group && SupportedNode(node.Kind))
                    {
                        visitNode(node, 0);
                    }
                }
                *everyNode = std::move(nodeToReg);
            }
            return compiled;
        }

        GraphValue EvaluateCompiledGraph(const Runtime::CompiledGraph& compiled, const System& system,
                                         const Particle& particle, float time,
                                         const std::vector<Parameter>* emitterParameters,
                                         std::vector<GraphValue>* inspected = nullptr)
        {
            if ((compiled.OutputReg < 0 && !inspected) || compiled.Nodes.empty())
            {
                return {};
            }

            GraphValue registers[128]{};
            const auto readInput = [&](const CompiledInput& input) -> GraphValue {
                if (input.Reg < 0)
                {
                    if (input.Default == MaterialGraphMath::SpecialInput::Time)
                    {
                        return {{time, 0.0f, 0.0f, 0.0f}, 1};
                    }
                    if (input.Default == MaterialGraphMath::SpecialInput::WorldPosition)
                    {
                        return {{particle.Position.x, particle.Position.y, particle.Position.z, 0.0f}, 3};
                    }
                    return input.Constant;
                }
                const GraphValue& source = registers[input.Reg];
                if (input.Component >= 0)
                {
                    return {{source.Value[input.Component], 0.0f, 0.0f, 0.0f}, 1};
                }
                return source;
            };

            for (size_t nodeIndex = 0; nodeIndex < compiled.Nodes.size(); ++nodeIndex)
            {
                const CompiledNode& node = compiled.Nodes[nodeIndex];
                GraphValue result{node.DefaultValue, node.Count};

                if (ParameterNode(node.NodeKind))
                {
                    if (node.ParameterIndex >= 0)
                    {
                        const auto idx = static_cast<size_t>(node.ParameterIndex);
                        if (node.EmitterScoped && emitterParameters && idx < emitterParameters->size())
                        {
                            result.Value = (*emitterParameters)[idx].Value;
                        }
                        else if (idx < system.Parameters.size())
                        {
                            result.Value = system.Parameters[idx].Value;
                        }
                    }
                    else
                    {
                        result.Value = ReadParticleAttr(node.BuiltinInput, particle, time);
                    }
                }
                else if (MaterialGraphMath::IsConstantNode(node.NodeKind))
                {
                    for (uint8_t i = 0; i < node.InputCount; ++i)
                    {
                        if (node.Inputs[i].Reg >= 0)
                        {
                            result.Value[i] = readInput(node.Inputs[i]).Value[0];
                        }
                    }
                }
                else if (node.NodeKind == Kind::Time)
                {
                    result.Value = {time, 0.0f, 0.0f, 0.0f};
                }
                else if (node.NodeKind == Kind::WorldPosition)
                {
                    result.Value = {particle.Position.x, particle.Position.y, particle.Position.z, 0.0f};
                }
                else if (node.NodeKind == Kind::PerInstanceRandom)
                {
                    uint32_t hash = static_cast<uint32_t>(particle.Id) ^ system.Seed;
                    hash ^= hash >> 16;
                    hash *= 0x7feb352du;
                    hash ^= hash >> 15;
                    hash *= 0x846ca68bu;
                    hash ^= hash >> 16;
                    result.Value = {float(hash >> 8) / 16777216.0f, 0.0f, 0.0f, 0.0f};
                }
                else if (node.NodeKind == Kind::Pi)
                {
                    result.Value = {3.14159265359f, 0.0f, 0.0f, 0.0f};
                }
                else if (UtilityNode(node.NodeKind))
                {
                    result = EvaluateUtility(node, readInput);
                }
                else if (node.NodeKind == Kind::ReflectVector)
                {
                    const GraphValue incident = readInput(node.Inputs[0]);
                    const GraphValue normal = readInput(node.Inputs[1]);
                    float dotProduct = 0.0f;
                    float normalSquared = 0.0f;
                    for (int component = 0; component < 3; ++component)
                    {
                        const float n = GraphComponent(normal, component);
                        dotProduct += GraphComponent(incident, component) * n;
                        normalSquared += n * n;
                    }
                    const float scale = normalSquared > 1e-8f ? 2.0f * dotProduct / normalSquared : 0.0f;
                    result.Count = 3;
                    for (int component = 0; component < 3; ++component)
                    {
                        result.Value[component] =
                            GraphComponent(incident, component) - scale * GraphComponent(normal, component);
                    }
                }
                else
                {
                    const GraphValue a = readInput(node.Inputs[0]);
                    const GraphValue b = readInput(node.Inputs[1]);
                    const GraphValue c = readInput(node.Inputs[2]);
                    result.Count = (std::max)({a.Count, b.Count, c.Count});
                    float sum = 0.0f;
                    for (int i = 0; i < result.Count; ++i)
                    {
                        const float x = GraphComponent(a, i);
                        const float y = GraphComponent(b, i);
                        const float z = GraphComponent(c, i);
                        float value = x;
                        if (MaterialGraphMath::IsUnary(node.NodeKind))
                        {
                            value = MaterialGraphMath::Unary(node.NodeKind, x);
                        }
                        else if (MaterialGraphMath::IsBinary(node.NodeKind))
                        {
                            value = MaterialGraphMath::Binary(node.NodeKind, x, y);
                        }
                        else
                        {
                            switch (node.NodeKind)
                            {
                                case Kind::Add:
                                    value = x + y;
                                    break;
                                case Kind::Subtract:
                                    value = x - y;
                                    break;
                                case Kind::Multiply:
                                    value = x * y;
                                    break;
                                case Kind::Divide:
                                    value = std::abs(y) > 1e-8f ? x / y : 0.0f;
                                    break;
                                case Kind::InverseLerp:
                                    value = std::abs(z - y) > 1e-8f ? (x - y) / (z - y) : 0.0f;
                                    break;
                                case Kind::Lerp:
                                    value = x + (y - x) * z;
                                    break;
                                case Kind::Clamp:
                                    value = (std::min)((std::max)(x, y), z);
                                    break;
                                case Kind::Smoothstep: {
                                    const float t = std::clamp((z - x) / (std::max)(y - x, 1e-8f), 0.0f, 1.0f);
                                    value = t * t * (3.0f - 2.0f * t);
                                    break;
                                }
                                default:
                                    break;
                            }
                        }
                        result.Value[i] = value;
                        if (node.NodeKind == Kind::Dot)
                        {
                            sum += x * y;
                        }
                        else if (node.NodeKind == Kind::Distance)
                        {
                            const float diff = x - y;
                            sum += diff * diff;
                        }
                        else
                        {
                            sum += x * x;
                        }
                    }
                    if (node.NodeKind == Kind::Dot || node.NodeKind == Kind::Length || node.NodeKind == Kind::Distance)
                    {
                        const float scalar = node.NodeKind == Kind::Dot ? sum : std::sqrt(sum);
                        result = {{scalar, 0.0f, 0.0f, 0.0f}, 1};
                    }
                    else if (node.NodeKind == Kind::Normalize)
                    {
                        const float invLength = sum > 1e-16f ? 1.0f / std::sqrt(sum) : 0.0f;
                        for (int i = 0; i < result.Count; ++i)
                        {
                            result.Value[i] = a.Value[i] * invLength;
                        }
                    }
                    else if (node.NodeKind == Kind::CrossProduct)
                    {
                        result = {{a.Value[1] * b.Value[2] - a.Value[2] * b.Value[1],
                                   a.Value[2] * b.Value[0] - a.Value[0] * b.Value[2],
                                   a.Value[0] * b.Value[1] - a.Value[1] * b.Value[0], 0.0f},
                                  3};
                    }
                }
                registers[nodeIndex] = result;
            }

            if (inspected)
            {
                inspected->assign(registers, registers + compiled.Nodes.size());
                return {};
            }
            const GraphValue& output = registers[compiled.OutputReg];
            if (compiled.OutputComponent >= 0)
            {
                return {{output.Value[compiled.OutputComponent], 0.0f, 0.0f, 0.0f}, 1};
            }
            return output;
        }

        // Validate only modules bound to the updated parameter instead of cloning and re-validating the entire System.
        bool ValidateParameterUpdate(const System& system, const std::string& parameterName, const Vector& value,
                                     std::string& diagnostic)
        {
            const auto fail = [&](const std::string& message) {
                diagnostic = message;
                return false;
            };
            const auto checkModule = [&](const Module& module, const Emitter* owner) -> bool {
                if (module.ParameterName != parameterName)
                {
                    return true;
                }
                const std::string ownerName = owner ? owner->Name : system.Name;
                if ((module.Kind == ModuleKind::SpawnRate || module.Kind == ModuleKind::Burst ||
                     module.Kind == ModuleKind::Drag || module.Kind == ModuleKind::ScaleOverLife ||
                     module.Kind == ModuleKind::DeathEventSpawn) &&
                    value[0] < 0.0f)
                {
                    return fail("Negative count, rate, drag or scale in " + ownerName);
                }
                if ((module.Kind == ModuleKind::Burst || module.Kind == ModuleKind::DeathEventSpawn) &&
                    (value[0] > MaxParticleCount || std::trunc(value[0]) != value[0]))
                {
                    return fail("Spawn count must be an integer within capacity.");
                }
                if (module.Kind == ModuleKind::ImpactSplitBurst)
                {
                    for (size_t i = 0; i < 2; ++i)
                    {
                        if (value[i] < 0.0f || value[i] > MaxParticleCount || std::trunc(value[i]) != value[i])
                        {
                            return fail("Impact Split Burst needs valid emitter indices and integral spawn counts.");
                        }
                    }
                    if (value[2] <= 0.0f || value[3] < 0.0f)
                    {
                        return fail("Impact Split Burst needs a positive impact threshold and nonnegative speed gain.");
                    }
                }
                if (module.Kind == ModuleKind::SplineFlow && value[3] <= 0.0f)
                {
                    return fail("Spline Flow needs a positive travel time.");
                }
                if (module.Kind == ModuleKind::SurfaceSlide &&
                    std::hypot(value[0], value[1], value[2]) < 1e-5f)
                {
                    return fail("Surface Slide needs a nonzero plane normal and nonnegative friction.");
                }
                if (module.Kind == ModuleKind::ShapeLocation &&
                    (value[0] < 0.0f || value[1] < 0.0f || value[2] < 0.0f || value[2] > 360.0f))
                {
                    return fail("Shape Location needs nonnegative sizes and an arc within 0..360 degrees.");
                }
                if (module.Kind == ModuleKind::WindForce && value[3] < 0.0f)
                {
                    return fail("Wind Force needs a nonnegative response.");
                }
                if (module.Kind == ModuleKind::VelocityStretch && !ValidStretch(value))
                {
                    return fail(StretchError);
                }
                if (module.Kind == ModuleKind::VFXDistanceBudget &&
                    (value[0] < 0.0f || value[1] <= value[0] || value[2] < 0.0f || value[2] > 1.0f))
                {
                    return fail("VFX Distance Budget needs increasing distances and a far multiplier from 0 to 1.");
                }
                if (module.Kind == ModuleKind::SpawnPerUnit && (value[0] < 0.0f || value[0] > 10000.0f))
                {
                    return fail("Spawn Per Unit needs a rate from 0 to 10000 and a positive teleport distance.");
                }
                if (module.Kind == ModuleKind::MatterSpawnRate && !MatterSpawn::Valid(value[0], module.Secondary))
                {
                    return fail("Matter Spawn Rate needs a valid channel, increasing range and rate from 0 to 1000000.");
                }
                if (module.Kind == ModuleKind::SpawnRate && value[0] > 1000000.0f)
                {
                    return fail("Spawn rate exceeds 1000000 per second.");
                }
                if (module.Kind == ModuleKind::GroundCollision && (value[1] < 0.0f || value[1] > 1.0f))
                {
                    return fail("Ground restitution must be between 0 and 1.");
                }
                if (module.Kind == ModuleKind::Burst && owner &&
                    (value[1] < 0.0f || value[1] > owner->End - owner->Start))
                {
                    return fail("Burst time is outside emitter interval.");
                }
                const float axisSquared = value[0] * value[0] + value[1] * value[1] + value[2] * value[2];
                if ((module.Kind == ModuleKind::ConeVelocity || module.Kind == ModuleKind::VortexForce) &&
                    axisSquared < 1e-8f)
                {
                    return fail("Cone and vortex axes must be nonzero in " + ownerName);
                }
                if (module.Kind == ModuleKind::ConeVelocity && value[3] < 0.0f)
                {
                    return fail("Cone needs nonnegative speed/spread and an angle within 0..180 degrees.");
                }
                if (module.Kind == ModuleKind::LimitVelocity && value[0] < 0.0f)
                {
                    return fail("Velocity limit must be nonnegative.");
                }
                if (module.Kind == ModuleKind::RenderSpeedColor &&
                    (value[3] < 0.0f || module.Secondary[3] <= value[3]))
                {
                    return fail("Speed Color needs 0 <= minimum speed < maximum speed.");
                }
                return true;
            };

            for (const auto& module : system.Modules)
            {
                if (!checkModule(module, nullptr))
                {
                    return false;
                }
            }
            for (const auto& emitter : system.Emitters)
            {
                for (const auto& module : emitter.Modules)
                {
                    if (!checkModule(module, &emitter))
                    {
                        return false;
                    }
                }
            }
            return true;
        }
    } // namespace

    bool SupportsGraphNode(MaterialNodeKind kind)
    {
        return SupportedNode(kind);
    }

    std::span<const BuiltinInput> BuiltinInputs()
    {
        return Builtins;
    }

    std::unordered_map<uint64_t, GraphNodeValue> InspectGraph(const Module& module, const System& system,
                                                              const Particle& particle, float time)
    {
        std::unordered_map<uint64_t, int16_t> registers;
        const auto compiled = BuildCompiledGraph(module, system, &registers);
        std::vector<GraphValue> values;
        EvaluateCompiledGraph(*compiled, system, particle, time, nullptr, &values);
        std::unordered_map<uint64_t, GraphNodeValue> result;
        for (const auto& [node, index] : registers)
        {
            if (index >= 0 && static_cast<size_t>(index) < values.size())
            {
                result[node] = {values[index].Value, values[index].Count};
            }
        }
        return result;
    }

    std::vector<MaterialGraphDiagnostic> DiagnoseGraph(const Module& module, const System& system)
    {
        std::vector<MaterialGraphDiagnostic> result;
        const auto& graph = module.Graph;
        std::unordered_set<uint64_t> used;
        const auto* output = graph.FindPinNode(module.OutputPin);
        std::vector<const MaterialGraphNode*> pending;
        if (output && output->OwnsOutput(module.OutputPin))
        {
            pending.push_back(output);
        }
        while (!pending.empty())
        {
            const auto* node = pending.back();
            pending.pop_back();
            if (!used.insert(node->Id).second)
            {
                continue;
            }
            for (const auto pin : node->InputPins)
            {
                const auto* link = graph.InputLink(pin);
                if (const auto* source = link ? graph.FindPinNode(link->SourcePin) : nullptr)
                {
                    pending.push_back(source);
                }
            }
        }
        const bool lifecycle = module.ExecutionStage >= Stage::SystemSpawn;
        const bool systemStage = module.ExecutionStage == Stage::SystemSpawn || module.ExecutionStage == Stage::SystemUpdate;
        if (output)
        {
            const auto* target = lifecycle ? FindParameter(system, module.WriteParameter) : nullptr;
            const int expected = !lifecycle ? AttributeComponents(module.Target) : target ? Components(target->Type) : 0;
            const int actual = static_cast<int>(graph.PinOutputType(module.OutputPin));
            if (expected && actual != expected)
            {
                result.push_back({output->Id, true,
                                  "書き込み先は " + std::to_string(expected) + " 成分ですが、この出力は " +
                                      std::to_string(actual) + " 成分です"});
            }
        }
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == Kind::Output || node.Kind == Kind::Group)
            {
                continue;
            }
            if (!SupportedNode(node.Kind))
            {
                result.push_back({node.Id, true, "Niagara では使えないノードです"});
                continue;
            }
            if (ParameterNode(node.Kind))
            {
                const auto* parameter = FindParameter(system, node.Name);
                const int components = parameter ? Components(parameter->Type) : ParticleInputComponents(node.Name);
                if (!components)
                {
                    result.push_back({node.Id, true, "パラメーター「" + node.Name + "」がありません"});
                    continue;
                }
                if (components != static_cast<int>(graph.ResolveOutputType(node.Id)))
                {
                    result.push_back({node.Id, true, "「" + node.Name + "」は " + std::to_string(components) +
                                                         " 成分です。成分数の合うパラメーターノードを使ってください"});
                    continue;
                }
                if (systemStage && parameter && parameter->Scope == ParameterScope::Emitter)
                {
                    result.push_back({node.Id, true, "システムの段階では、エミッターのパラメーターを読めません"});
                    continue;
                }
            }
            if (lifecycle && (node.Kind == Kind::WorldPosition || node.Kind == Kind::PerInstanceRandom ||
                              (ParameterNode(node.Kind) && node.Name.starts_with("Particles."))))
            {
                result.push_back({node.Id, true, "この段階には粒子が無いため、粒子の値は読めません"});
                continue;
            }
            if (output && !used.contains(node.Id))
            {
                result.push_back({node.Id, false, "出力につながっていないため、結果に影響しません"});
            }
        }
        return result;
    }

    const char* ModuleName(ModuleKind kind)
    {
        static const char* names[] = {"Spawn Rate",
                                      "Burst",
                                      "Initialize",
                                      "Velocity",
                                      "Gravity",
                                      "Drag",
                                      "Color Over Life",
                                      "Scale Over Life",
                                      "Noise",
                                      "Ground Collision",
                                      "Death Event Spawn",
                                      "Custom Graph",
                                      "Add Velocity in Cone",
                                      "Point Attraction Force",
                                      "Vortex Force",
                                      "Limit Velocity",
                                      "Render Radial Wave",
                                      "Render Speed Color",
                                      "Curl Noise Force",
                                      "Box Location",
                                      "Spawn Per Unit",
                                      "Beat Burst",
                                      "Pulse Scale",
                                      "VFX Distance Budget",
                                      "Surface Slide",
                                      "Spline Flow",
                                      "Static Mesh Location",
                                      "Skeletal Mesh Location",
                                      "Impact Split Burst",
                                      "Scene Depth Collision",
                                      "Matter Spawn Rate",
                                      "Shape Location",
                                      "Sprite Rotation",
                                      "Wind Force",
                                      "Kill Volume",
                                      "Velocity Stretch"};
        static_assert(std::size(names) == static_cast<size_t>(ModuleKind::Count));
        const auto index = static_cast<size_t>(kind);
        return index < std::size(names) ? names[index] : "Unknown";
    }

    Module MakeModule(ModuleKind kind)
    {
        Module module;
        module.Kind = kind;
        switch (kind)
        {
            case ModuleKind::SpawnRate:
                module.Value[0] = 30;
                break;
            case ModuleKind::MatterSpawnRate:
                module.Value[0] = 60;
                module.Secondary = MatterSpawn::Defaults[0];
                module.ExecutionStage = Stage::EmitterUpdate;
                break;
            case ModuleKind::BeatBurst:
                module.Value[0] = 0;
                module.Secondary = {24, 0.5f, 0, 0};
                break;
            case ModuleKind::SplineFlow:
                module.Value = {3, 0, 0, 2};
                module.Secondary = {0, 0, 0, 2};
                break;
            case ModuleKind::SceneDepthCollision:
                module.Value = {0.45f, 0.015f, 0.3f, 0};
                break;
            case ModuleKind::ImpactSplitBurst:
                module.Value = {8, 4, 0.5f, 0.75f};
                module.Secondary = {0, 0, 0, 0};
                break;
            case ModuleKind::SkeletalMeshLocation:
                module.Value[0] = -1;
                break;
            case ModuleKind::SurfaceSlide:
                module.Value = {0, 1, 0, 0};
                module.Secondary[0] = 1;
                break;
            case ModuleKind::VFXDistanceBudget:
                module.Value = {10, 40, 0.2f, 0};
                break;
            case ModuleKind::PulseScale:
                module.Value = {0.5f, 1.5f, 2, 0};
                break;
            case ModuleKind::ShapeLocation:
                module.Value = {1, 1, 360, 0};     // radius, height or tube radius, arc in degrees
                module.Secondary = {0, 0, 0, 0};   // SpawnShape, surface only, outward speed
                break;
            case ModuleKind::SpriteRotation:
                module.Value = {0, 360, -90, 90};  // initial angle range, spin range (degrees, degrees/s)
                break;
            case ModuleKind::WindForce:
                module.Value = {3, 0, 0, 1};       // wind velocity, how quickly particles follow it (1/s)
                module.Secondary = {0.3f, 0.5f, 0, 0}; // gust ratio, gust frequency
                break;
            case ModuleKind::KillVolume:
                module.Value = {0, 0, 0, 0};       // center
                module.Secondary = {5, 5, 5, static_cast<float>(KillMode::OutsideBox)};
                break;
            case ModuleKind::VelocityStretch:
                module.Value = {0.2f, 4, 0, 0};    // extra length per m/s, maximum length, minimum speed
                break;
            case ModuleKind::SpawnPerUnit:
                module.Value[0] = 10;
                module.Secondary[0] = 10;
                break;
            case ModuleKind::Burst:
                module.Value = {20, 0, 0, 0};
                break; // count, emitter-relative time
            case ModuleKind::Initialize:
                module.Value = {1, 0.5f, 0.1f, 1};
                module.Secondary = {2, 0.1f, 0.2f, 0};
                break; // lifetime, size, spawn sphere radius
            case ModuleKind::Velocity:
                module.Value = {0, 2, 0, 0};
                module.Secondary = {1, 1, 1, 0};
                break;
            case ModuleKind::Gravity:
                module.Value = {0, -9.81f, 0, 0};
                break;
            case ModuleKind::Drag:
                module.Value[0] = 0.2f;
                break;
            case ModuleKind::ColorOverLife:
                module.Value = {1, 1, 1, 1};
                module.Secondary = {1, 0.1f, 0, 0};
                break;
            case ModuleKind::ScaleOverLife:
                module.Value[0] = 1;
                module.Secondary[0] = 0;
                break;
            case ModuleKind::Noise:
                module.Value = {1, 1, 1, 0};
                module.Secondary[0] = 2;
                break;
            case ModuleKind::CurlNoiseForce:
                module.Value[0] = 3;
                module.Secondary = {2, 1, 0, 0};
                break;
            case ModuleKind::BoxLocation:
                module.Value = {1, 1, 1, 0};
                break;
            case ModuleKind::GroundCollision:
                module.Value = {0, 0.5f, 0, 0};
                break; // ground height, restitution
            case ModuleKind::DeathEventSpawn:
                module.Value[0] = 1;
                break; // count; Secondary[0] target emitter index
            case ModuleKind::ConeVelocity:
                module.Value = {0, 1, 0, 3};
                module.Secondary = {25, 0.5f, 0, 0};
                break;
            case ModuleKind::PointAttraction:
                module.Value = {0, 1, 0, 5};
                module.Secondary = {5, 1, 0, 0};
                break;
            case ModuleKind::VortexForce:
                module.Value = {0, 1, 0, 5};
                module.Secondary = {0, 0, 0, 5};
                break;
            case ModuleKind::LimitVelocity:
                module.Value[0] = 5;
                break;
            case ModuleKind::RenderRadialWave:
                module.Value = {0, 0, 0, 4};
                module.Secondary = {1, 0.5f, 0, 5};
                break;
            case ModuleKind::RenderSpeedColor:
                module.Value = {0.1f, 0.4f, 1, 0};
                module.Secondary = {1, 0.2f, 0.05f, 5};
                break;
            case ModuleKind::CustomGraph: {
                module.Graph.AddNode(Kind::Output, 300, 0);
                const auto id = module.Graph.AddNode(Kind::Constant3Vector, 0, 0);
                module.OutputPin = module.Graph.FindNode(id)->OutputPin;
                break;
            }
            default:
                break;
        }
        return module;
    }

    uint64_t NextId(const System& system)
    {
        uint64_t next = 1;
        const auto include = [&](uint64_t id) {
            if (id >= MaxIdentity)
            {
                return false;
            }
            next = (std::max)(next, id + 1);
            return true;
        };
        for (const auto& module : system.Modules)
        {
            if (!include(module.Id))
            {
                return 0;
            }
        }
        for (const auto& emitter : system.Emitters)
        {
            if (!include(emitter.Id))
            {
                return 0;
            }
            for (const auto& module : emitter.Modules)
            {
                if (!include(module.Id))
                {
                    return 0;
                }
            }
        }
        return next;
    }

    System MakeDefaultSystem()
    {
        System system;
        Emitter emitter;
        emitter.Id = 1;
        for (auto kind : {ModuleKind::SpawnRate, ModuleKind::Initialize, ModuleKind::Velocity, ModuleKind::Gravity,
                          ModuleKind::ColorOverLife, ModuleKind::ScaleOverLife})
        {
            auto module = MakeModule(kind);
            module.Id = emitter.Modules.size() + 2;
            emitter.Modules.push_back(std::move(module));
        }
        system.Emitters.push_back(std::move(emitter));
        return system;
    }

    bool RenameParameter(System& system, size_t index, const std::string& name)
    {
        // 入力途中の空欄は未接続を表す。重複名・組み込み名も他の参照と区別できないので反映しない。
        if (index >= system.Parameters.size() || name.empty() || name.size() > 256 ||
            ParticleInputComponents(name) || FindParameter(system, name))
        {
            return false;
        }
        auto& oldName = system.Parameters[index].Name;
        // すべての参照で使える名前か確認してから、一括で置き換える。
        std::vector<std::string*> references;
        const auto collect = [&](std::vector<Module>& modules) {
            for (auto& module : modules)
            {
                if (module.ParameterName == oldName)
                {
                    references.push_back(&module.ParameterName);
                }
                if (module.WriteParameter == oldName)
                {
                    references.push_back(&module.WriteParameter);
                }
                for (auto& node : module.Graph.Nodes)
                {
                    if (ParameterNode(node.Kind) && node.Name == oldName)
                    {
                        if (module.Kind == ModuleKind::CustomGraph && module.ExecutionStage >= Stage::SystemSpawn &&
                            name.starts_with("Particles."))
                        {
                            return false;
                        }
                        references.push_back(&node.Name);
                    }
                }
            }
            return true;
        };
        if (!oldName.empty())
        {
            if (!collect(system.Modules))
            {
                return false;
            }
            for (auto& emitter : system.Emitters)
            {
                if (!collect(emitter.Modules))
                {
                    return false;
                }
            }
        }
        for (auto* reference : references)
        {
            *reference = name;
        }
        oldName = name;
        return true;
    }

    bool Validate(const System& system, std::string& diagnostic)
    {
        diagnostic.clear();
        const auto fail = [&](const std::string& message) {
            diagnostic = message;
            return false;
        };
        if (system.Name.size() > 1024 || !std::isfinite(system.Duration) || system.Duration < StepSeconds ||
            system.Duration > 86400 || system.Emitters.size() > MaxEmitters ||
            system.Parameters.size() > MaxParameters || system.Modules.size() > MaxModules)
        {
            return fail("Invalid system duration, name or collection limit.");
        }
        std::unordered_set<std::string> names;
        for (const auto& parameter : system.Parameters)
        {
            if (parameter.Name.empty() || parameter.Name.size() > 256 || !names.insert(parameter.Name).second ||
                static_cast<int>(parameter.Type) < 0 ||
                static_cast<int>(parameter.Type) > static_cast<int>(ParameterType::Color) ||
                static_cast<int>(parameter.Scope) < 0 ||
                static_cast<int>(parameter.Scope) > static_cast<int>(ParameterScope::Particles) ||
                !Finite(parameter.Value))
            {
                return fail("Invalid or duplicate parameter: " + parameter.Name);
            }
            if (ParticleInputComponents(parameter.Name))
            {
                return fail("Reserved runtime parameter name: " + parameter.Name);
            }
            if (parameter.Type == ParameterType::Bool && parameter.Value[0] != 0 && parameter.Value[0] != 1)
            {
                return fail("Bool parameter must be 0 or 1: " + parameter.Name);
            }
            if (parameter.Type == ParameterType::Int && !Int32Value(parameter.Value[0]))
            {
                return fail("Int parameter must be an integer within int32 range: " + parameter.Name);
            }
        }
        std::unordered_set<uint64_t> ids;
        const auto validateModule = [&](const Module& module, const Emitter* owner) {
            const std::string ownerName = owner ? owner->Name : system.Name;
            const bool lifecycle = module.ExecutionStage >= Stage::SystemSpawn;
            const bool systemStage =
                module.ExecutionStage == Stage::SystemSpawn || module.ExecutionStage == Stage::SystemUpdate;
            if (!owner && (module.Kind != ModuleKind::CustomGraph || !systemStage))
            {
                return fail("System stack accepts Custom Graph modules in System Spawn/Update stages.");
            }
            if (owner && module.Kind == ModuleKind::CustomGraph && systemStage)
            {
                return fail("System lifecycle graphs must be placed in the system stack.");
            }

            if (!module.Id || module.Id > MaxIdentity || !ids.insert(module.Id).second ||
                static_cast<int>(module.Kind) < 0 || module.Kind >= ModuleKind::Count || !Finite(module.Value) ||
                !Finite(module.Secondary) || module.ParameterName.size() > 256 || module.Curve.size() > 1024 ||
                static_cast<int>(module.Target) < 0 || static_cast<int>(module.Target) > static_cast<int>(Attribute::Rotation) ||
                module.WriteParameter.size() > 256 || static_cast<int>(module.ExecutionStage) < 0 ||
                static_cast<int>(module.ExecutionStage) > static_cast<int>(Stage::EmitterUpdate))
            {
                return fail("Invalid module in " + ownerName);
            }
            Vector value = module.Value;
            if (!module.ParameterName.empty())
            {
                const auto* parameter = FindParameter(system, module.ParameterName);
                if (!parameter || Components(parameter->Type) != ModuleComponents(module) ||
                    parameter->Type == ParameterType::Bool)
                {
                    return fail("Missing or incompatible module parameter: " + module.ParameterName);
                }
                value = parameter->Value;
            }
            if ((module.Kind == ModuleKind::SpawnRate || module.Kind == ModuleKind::Burst ||
                 module.Kind == ModuleKind::Drag || module.Kind == ModuleKind::ScaleOverLife ||
                 module.Kind == ModuleKind::DeathEventSpawn) &&
                value[0] < 0)
            {
                return fail("Negative count, rate, drag or scale in " + ownerName);
            }
            if ((module.Kind == ModuleKind::Burst || module.Kind == ModuleKind::DeathEventSpawn) &&
                (value[0] > MaxParticleCount || std::trunc(value[0]) != value[0]))
            {
                return fail("Spawn count must be an integer within capacity.");
            }
            if (module.Kind == ModuleKind::ImpactSplitBurst)
            {
                for (size_t i = 0; i < 2; ++i)
                {
                    const float target = module.Secondary[i];
                    if (target < 0 || target >= system.Emitters.size() || std::trunc(target) != target ||
                        value[i] < 0 || value[i] > MaxParticleCount || std::trunc(value[i]) != value[i])
                    {
                        return fail("Impact Split Burst needs valid emitter indices and integral spawn counts.");
                    }
                }
                if (value[2] <= 0 || value[3] < 0)
                {
                    return fail("Impact Split Burst needs a positive impact threshold and nonnegative speed gain.");
                }
            }
            if (module.Kind == ModuleKind::SplineFlow && value[3] <= 0)
            {
                return fail("Spline Flow needs a positive travel time.");
            }
            if (module.Kind == ModuleKind::SurfaceSlide &&
                (std::hypot(value[0], value[1], value[2]) < 1e-5f || module.Secondary[0] < 0))
            {
                return fail("Surface Slide needs a nonzero plane normal and nonnegative friction.");
            }
            if (module.Kind == ModuleKind::ShapeLocation &&
                (value[0] < 0 || value[1] < 0 || value[2] < 0 || value[2] > 360 ||
                 !ValidOption(module.Secondary[0], static_cast<int>(SpawnShape::Count))))
            {
                return fail("Shape Location needs a known shape, nonnegative sizes and an arc within 0..360 degrees.");
            }
            if (module.Kind == ModuleKind::WindForce && (value[3] < 0 || module.Secondary[1] < 0))
            {
                return fail("Wind Force needs a nonnegative response and gust frequency.");
            }
            if (module.Kind == ModuleKind::KillVolume)
            {
                const auto& size = module.Secondary;
                if (!ValidOption(size[3], static_cast<int>(KillMode::Count)))
                {
                    return fail("Kill Volume has an unknown mode.");
                }
                if (static_cast<KillMode>(static_cast<int>(size[3])) == KillMode::BehindPlane
                        ? std::hypot(size[0], size[1], size[2]) < 1e-5f
                        : size[0] < 0 || size[1] < 0 || size[2] < 0)
                {
                    return fail("Kill Volume needs a nonnegative size, or a nonzero normal for a plane.");
                }
            }
            if (module.Kind == ModuleKind::VelocityStretch && !ValidStretch(value))
            {
                return fail(StretchError);
            }
            if (module.Kind == ModuleKind::VFXDistanceBudget &&
                (value[0] < 0 || value[1] <= value[0] || value[2] < 0 || value[2] > 1))
            {
                return fail("VFX Distance Budget needs increasing distances and a far multiplier from 0 to 1.");
            }
            if (module.Kind == ModuleKind::BeatBurst &&
                (module.Secondary[0] < 0 || module.Secondary[0] > MaxParticleCount ||
                 module.Secondary[1] <= 0 || module.Secondary[1] > 1))
            {
                return fail("Beat Burst needs a valid count and a trigger threshold in (0, 1].");
            }
            if (module.Kind == ModuleKind::SpawnPerUnit &&
                (value[0] < 0 || value[0] > 10000 || module.Secondary[0] <= 0))
            {
                return fail("Spawn Per Unit needs a rate from 0 to 10000 and a positive teleport distance.");
            }
            if (module.Kind == ModuleKind::MatterSpawnRate && !MatterSpawn::Valid(value[0], module.Secondary))
            {
                return fail("Matter Spawn Rate needs a valid channel, increasing range and rate from 0 to 1000000.");
            }
            if (module.Kind == ModuleKind::SpawnRate && value[0] > 1000000)
            {
                return fail("Spawn rate exceeds 1000000 per second.");
            }
            if (module.Kind == ModuleKind::Initialize &&
                (module.Secondary[0] <= 0 || module.Secondary[1] < 0 || module.Secondary[2] < 0))
            {
                return fail("Initialize needs positive lifetime and nonnegative size and radius.");
            }
            if (module.Kind == ModuleKind::GroundCollision && (value[1] < 0 || value[1] > 1))
            {
                return fail("Ground restitution must be between 0 and 1.");
            }
            if (module.Kind == ModuleKind::Burst && (value[1] < 0 || value[1] > owner->End - owner->Start))
            {
                return fail("Burst time is outside emitter interval.");
            }
            if (module.Kind == ModuleKind::DeathEventSpawn &&
                (module.Secondary[0] < 0 || module.Secondary[0] >= system.Emitters.size() ||
                 std::trunc(module.Secondary[0]) != module.Secondary[0]))
            {
                return fail("Death event target emitter index is invalid.");
            }
            const float axisSquared = value[0] * value[0] + value[1] * value[1] + value[2] * value[2];
            if ((module.Kind == ModuleKind::ConeVelocity || module.Kind == ModuleKind::VortexForce) &&
                axisSquared < 1e-8f)
            {
                return fail("Cone and vortex axes must be nonzero in " + ownerName);
            }
            if (module.Kind == ModuleKind::ConeVelocity &&
                (value[3] < 0 || module.Secondary[0] < 0 || module.Secondary[0] > 180 || module.Secondary[1] < 0))
            {
                return fail("Cone needs nonnegative speed/spread and an angle within 0..180 degrees.");
            }
            if ((module.Kind == ModuleKind::PointAttraction && (module.Secondary[0] <= 0 || module.Secondary[1] < 0)) ||
                (module.Kind == ModuleKind::VortexForce && module.Secondary[3] <= 0) ||
                (module.Kind == ModuleKind::RenderRadialWave && (module.Secondary[3] <= 0 || module.Secondary[1] < 0)))
            {
                return fail("Force modules need a positive radius and nonnegative falloff/frequency.");
            }
            if (module.Kind == ModuleKind::LimitVelocity && value[0] < 0)
            {
                return fail("Velocity limit must be nonnegative.");
            }
            if (module.Kind == ModuleKind::RenderSpeedColor && (value[3] < 0 || module.Secondary[3] <= value[3]))
            {
                return fail("Speed Color needs 0 <= minimum speed < maximum speed.");
            }
            float lastTime = -1;
            for (const auto& key : module.Curve)
            {
                if (!std::isfinite(key.Time) || key.Time < 0 || key.Time > 1 || key.Time <= lastTime ||
                    !Finite(key.Value))
                {
                    return fail("Curve keys must be finite, ordered and within normalized lifetime 0..1.");
                }
                lastTime = key.Time;
            }
            if (!module.Curve.empty() && module.Kind != ModuleKind::ColorOverLife &&
                module.Kind != ModuleKind::ScaleOverLife)
            {
                return fail("Curves currently apply to color and scale over life only.");
            }
            if (module.Kind != ModuleKind::CustomGraph)
            {
                return true;
            }
            std::string graphError;
            if (module.Graph.Nodes.size() > 128 || module.Graph.Links.size() > 512 ||
                !module.Graph.Validate(graphError))
            {
                return fail("Custom graph: " + graphError);
            }
            const auto* output = module.Graph.FindPinNode(module.OutputPin);
            const Parameter* target = lifecycle ? FindParameter(system, module.WriteParameter) : nullptr;
            if (lifecycle && (!target || target->Type == ParameterType::Bool ||
                              target->Scope != (systemStage ? ParameterScope::System : ParameterScope::Emitter)))
            {
                return fail("Lifecycle graph requires an existing writable parameter in its System or Emitter scope.");
            }
            if (!output || !output->OwnsOutput(module.OutputPin) ||
                static_cast<int>(module.Graph.PinOutputType(module.OutputPin)) !=
                    (lifecycle ? Components(target->Type) : AttributeComponents(module.Target)))
            {
                return fail("Custom graph output type does not match target attribute.");
            }
            if (!lifecycle && module.Target == Attribute::Lifetime && module.ExecutionStage != Stage::ParticleSpawn)
            {
                return fail("Lifetime may only be written during Particle Spawn.");
            }
            for (const auto& node : module.Graph.Nodes)
            {
                if (lifecycle && (node.Kind == Kind::WorldPosition || node.Kind == Kind::PerInstanceRandom ||
                                  (ParameterNode(node.Kind) && node.Name.starts_with("Particles."))))
                {
                    return fail("Particle attributes are unavailable in System/Emitter lifecycle graphs.");
                }
                if (!SupportedNode(node.Kind))
                {
                    return fail("Unsupported particle graph node: " +
                                std::string(MaterialGraph::Definition(node.Kind).Name));
                }
                if (node.Kind == Kind::Output)
                {
                    for (const auto pin : node.InputPins)
                    {
                        if (module.Graph.RawInputLink(pin))
                        {
                            return fail(
                                "Material surface output inputs are unavailable in particle graphs; select a numeric output pin.");
                        }
                    }
                }
                if (ParameterNode(node.Kind))
                {
                    const auto* parameter = FindParameter(system, node.Name);
                    if (systemStage && parameter && parameter->Scope == ParameterScope::Emitter)
                    {
                        return fail("System graphs cannot read per-emitter scoped parameters.");
                    }
                    const int components = parameter ? Components(parameter->Type) : ParticleInputComponents(node.Name);
                    if (!components || components != static_cast<int>(module.Graph.ResolveOutputType(node.Id)))
                    {
                        return fail("Missing or incompatible graph parameter at node " + std::to_string(node.Id) +
                                    ": " + node.Name);
                    }
                }
            }

            return true;
        };
        for (const auto& module : system.Modules)
        {
            if (!validateModule(module, nullptr))
            {
                return false;
            }
        }
        uint64_t capacity = 0;
        for (const auto& emitter : system.Emitters)
        {
            if (!emitter.Id || emitter.Id > MaxIdentity || !ids.insert(emitter.Id).second ||
                emitter.Name.size() > 1024 || !std::isfinite(emitter.Position[0]) ||
                !std::isfinite(emitter.Position[1]) || !std::isfinite(emitter.Start) || !std::isfinite(emitter.End) ||
                emitter.Start < 0 || emitter.End < emitter.Start || emitter.End > system.Duration ||
                !emitter.MaxParticles || emitter.MaxParticles > MaxParticleCount || emitter.Modules.size() > MaxModules)
            {
                return fail("Invalid emitter: " + emitter.Name);
            }
            capacity += emitter.MaxParticles;
            if (capacity > MaxParticleCount)
            {
                return fail("Total emitter capacity exceeds 200000 particles.");
            }
            if (emitter.Simulation != Backend::CPU && emitter.Simulation != Backend::GPU)
            {
                return fail("Unknown simulation backend.");
            }
            if (emitter.Simulation == Backend::GPU && !SupportsGPU(emitter, diagnostic))
            {
                return false;
            }
            if (static_cast<int>(emitter.Renderer) < 0 || static_cast<int>(emitter.Renderer) > 2)
            {
                return fail("Unknown particle renderer.");
            }
            for (const auto& module : emitter.Modules)
            {
                if (!validateModule(module, &emitter))
                {
                    return false;
                }
            }
        }
        return true;
    }

    const Parameter* Runtime::RuntimeParameter(const std::string& name, size_t emitter) const
    {
        const auto* parameter = FindParameter(m_System, name);
        if (parameter && parameter->Scope == ParameterScope::Emitter && emitter < m_EmitterParameters.size())
        {
            for (const auto& scoped : m_EmitterParameters[emitter])
            {
                if (scoped.Name == name)
                {
                    return &scoped;
                }
            }
        }
        return parameter;
    }

    bool Runtime::SetUserFloat(const std::string& name, float value)
    {
        if (!std::isfinite(value) || std::abs(value) > 1e7f)
        {
            return false;
        }
        for (auto& parameter : m_System.Parameters)
        {
            if (parameter.Name == name && parameter.Scope == ParameterScope::User &&
                parameter.Type == ParameterType::Float)
            {
                parameter.Value[0] = value;
                return true;
            }
        }
        return false;
    }

    Vector Runtime::Values(const Module& module, size_t emitter) const
    {
        if (!module.ParameterName.empty())
        {
            if (const auto* parameter = RuntimeParameter(module.ParameterName, emitter))
            {
                return parameter->Value;
            }
        }
        return module.Value;
    }

    void Runtime::CompileCustomGraphs()
    {
        m_CompiledGraphs.clear();
        for (const auto& module : m_System.Modules)
        {
            if (module.Kind == ModuleKind::CustomGraph)
            {
                m_CompiledGraphs.emplace(module.Id, BuildCompiledGraph(module, m_System));
            }
        }
        for (const auto& emitter : m_System.Emitters)
        {
            for (const auto& module : emitter.Modules)
            {
                if (module.Kind == ModuleKind::CustomGraph)
                {
                    m_CompiledGraphs.emplace(module.Id, BuildCompiledGraph(module, m_System));
                }
            }
        }
    }

    void Runtime::ApplyGraph(const Module& module, Particle& particle, size_t emitter)
    {
        const auto found = m_CompiledGraphs.find(module.Id);
        if (found == m_CompiledGraphs.end() || !found->second)
        {
            return;
        }
        const auto value = EvaluateCompiledGraph(*found->second, m_System, particle, Time(),
                                                 &m_EmitterParameters[emitter]).Value;
        if (!Finite(value))
        {
            m_Diagnostic = "Non-finite custom graph output; particle removed.";
            particle.Lifetime = 0;
            return;
        }
        switch (module.Target)
        {
            case Attribute::Position:
                particle.Position = {value[0], value[1], value[2]};
                break;
            case Attribute::Velocity:
                particle.Velocity = {value[0], value[1], value[2]};
                break;
            case Attribute::Color:
                particle.Color = {value[0], value[1], value[2], value[3]};
                break;
            case Attribute::Size:
                particle.Size = (std::max)(0.0f, value[0]);
                break;
            case Attribute::CustomX:
                particle.Custom.x = value[0];
                break;
            case Attribute::CustomY:
                particle.Custom.y = value[0];
                break;
            case Attribute::Rotation:
                particle.Rotation = value[0];
                break;
            case Attribute::Lifetime:
                particle.Lifetime = (std::max)(StepSeconds, value[0]);
                break;
        }
    }

    void Runtime::ExecuteParameterModule(const Module& module, size_t emitter)
    {
        if (m_Failed || !module.Enabled || module.Kind != ModuleKind::CustomGraph)
        {
            return;
        }
        const auto found = m_CompiledGraphs.find(module.Id);
        if (found == m_CompiledGraphs.end() || !found->second)
        {
            return;
        }
        const Particle context;
        const auto* emitterParams = emitter < m_EmitterParameters.size() ? &m_EmitterParameters[emitter] : nullptr;
        const auto value = EvaluateCompiledGraph(*found->second, m_System, context, Time(), emitterParams).Value;
        const auto* definition = RuntimeParameter(module.WriteParameter, emitter);
        if (!definition || !Finite(value) || (definition->Type == ParameterType::Int && !Int32Value(value[0])) ||
            (definition->Type == ParameterType::Bool && value[0] != 0.0f && value[0] != 1.0f))
        {
            m_Diagnostic = "Lifecycle graph produced an invalid typed value for " + module.WriteParameter;
            m_Failed = true;
            return;
        }
        if (!ValidateParameterUpdate(m_System, module.WriteParameter, value, m_Diagnostic))
        {
            m_Failed = true;
            return;
        }
        auto& parameters = emitter < m_EmitterParameters.size() ? m_EmitterParameters[emitter] : m_System.Parameters;
        for (auto& parameter : parameters)
        {
            if (parameter.Name == module.WriteParameter)
            {
                parameter.Value = value;
                break;
            }
        }
    }

    void Runtime::Reset(const System& system)
    {
        m_HasPreviousSpawnOrigin = false;
        m_Step = m_TargetStep = m_Dropped = 0;
        m_NextParticle = 1;
        m_Accumulator = 0;
        m_Failed = false;
        m_Particles.clear();
        m_CompiledGraphs.clear();
        if (!Validate(system, m_Diagnostic))
        {
            m_Failed = true;
            m_System = {};
            m_System.Emitters.clear();
            m_SpawnRemainders.clear();
            m_LiveCounts.clear();
            return;
        }
        m_System = system;
        m_Definition = system;
        m_Random = system.Seed ? system.Seed : 0x9e3779b9u;
        m_SpawnRemainders.assign(system.Emitters.size() * MaxModules, 0);
        m_LiveCounts.assign(system.Emitters.size(), 0);
        m_EmitterParameters.assign(system.Emitters.size(), system.Parameters);
        m_EmitterSpawned.assign(system.Emitters.size(), false);
        CompileCustomGraphs();
        for (const auto& module : m_System.Modules)
        {
            if (module.ExecutionStage == Stage::SystemSpawn)
            {
                ExecuteParameterModule(module, m_System.Emitters.size());
            }
        }
    }

    void Runtime::Seek(float time)
    {
        if (!std::isfinite(time))
        {
            return;
        }
        const auto target = static_cast<uint64_t>(std::clamp(double(time) * 60.0 + 0.00001, 0.0, double(MaxSteps)));
        if (target < m_Step)
        {
            const System copy = m_Definition;
            Reset(copy);
        }
        m_TargetStep = target;
        m_Accumulator = 0;
    }

    bool Runtime::UpdateSeek(size_t maxSteps)
    {
        maxSteps = (std::min)(maxSteps, size_t(2400));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8);
        while (Seeking() && maxSteps--)
        {
            Step();
            if (std::chrono::steady_clock::now() >= deadline)
            {
                break;
            }
        }
        return !m_Failed && m_Step >= m_TargetStep;
    }

    void Runtime::Advance(float seconds)
    {
        if (!std::isfinite(seconds) || seconds <= 0 || Seeking() || m_Failed)
        {
            return;
        }
        m_Accumulator += double(seconds);
        size_t budget = 240;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8);
        while (m_Accumulator + 1e-8 >= 1.0 / 60 && budget-- && m_Step < MaxSteps && !m_Failed)
        {
            Step();
            m_Accumulator -= 1.0 / 60;
            if (std::chrono::steady_clock::now() >= deadline)
            {
                break;
            }
        }
        m_TargetStep = m_Step;
    }

    namespace
    {
        // Uniform over the volume, or over the outer surface. Every shape stands on the local Y axis.
        template <class Random>
        void SpawnInShape(const Module& module, const Vector& value, const Random& random, Particle& particle)
        {
            const float radius = (std::max)(value[0], 0.0f), size = (std::max)(value[1], 0.0f);
            const float angle = XMConvertToRadians(std::clamp(value[2], 0.0f, 360.0f)) * random();
            const bool surface = module.Secondary[1] > 0.5f;
            const float along = random();
            const float depth = surface ? 1.0f : random();
            const float x = std::cos(angle), z = std::sin(angle);
            XMFLOAT3 position{}, outward{x, 0.0f, z};
            switch (static_cast<SpawnShape>(static_cast<int>(module.Secondary[0])))
            {
                case SpawnShape::Sphere:
                case SpawnShape::Hemisphere: {
                    const bool half = static_cast<int>(module.Secondary[0]) == static_cast<int>(SpawnShape::Hemisphere);
                    const float y = half ? along : along * 2.0f - 1.0f;
                    const float ring = std::sqrt((std::max)(0.0f, 1.0f - y * y));
                    const float r = radius * std::cbrt(depth);
                    outward = {ring * x, y, ring * z};
                    position = {outward.x * r, outward.y * r, outward.z * r};
                    break;
                }
                case SpawnShape::Cylinder: {
                    const float r = radius * std::sqrt(depth);
                    position = {x * r, (along - 0.5f) * size, z * r};
                    break;
                }
                case SpawnShape::Cone: {
                    // The tip is at the origin and the open end is at the top.
                    const float height = surface ? std::sqrt(along) : std::cbrt(along);
                    const float r = radius * height * std::sqrt(depth);
                    position = {x * r, height * size, z * r};
                    const float slope = std::hypot(radius, size);
                    outward = slope > 1e-6f ? XMFLOAT3{x * size / slope, -radius / slope, z * size / slope} : outward;
                    break;
                }
                case SpawnShape::Torus: {
                    // The outside of the tube has more room than the inside, so weight it by its radius.
                    float around = along * XM_2PI, tube = size * std::sqrt(depth);
                    for (int attempt = 0; attempt < 16; ++attempt)
                    {
                        if (random() * (radius + size) <= std::abs(radius + tube * std::cos(around)))
                        {
                            break;
                        }
                        around = random() * XM_2PI;
                        tube = surface ? size : size * std::sqrt(random());
                    }
                    const float r = radius + tube * std::cos(around);
                    outward = {x * std::cos(around), std::sin(around), z * std::cos(around)};
                    position = {x * r, tube * std::sin(around), z * r};
                    break;
                }
                default: {
                    // Disc: the second size is the width of the ring measured inward from the edge.
                    const float inner = (std::max)(0.0f, radius - size);
                    const float r = std::sqrt(std::lerp(inner * inner, radius * radius, depth));
                    position = {x * r, 0.0f, z * r};
                    break;
                }
            }
            particle.Position.x += position.x;
            particle.Position.y += position.y;
            particle.Position.z += position.z;
            particle.Velocity.x += outward.x * module.Secondary[2];
            particle.Velocity.y += outward.y * module.Secondary[2];
            particle.Velocity.z += outward.z * module.Secondary[2];
        }

        bool InsideKillVolume(const Module& module, const Vector& center, const XMFLOAT3& position)
        {
            const auto& size = module.Secondary;
            const float x = position.x - center[0], y = position.y - center[1], z = position.z - center[2];
            const bool box = std::abs(x) <= size[0] && std::abs(y) <= size[1] && std::abs(z) <= size[2];
            const bool sphere = x * x + y * y + z * z <= size[0] * size[0];
            switch (static_cast<KillMode>(static_cast<int>(size[3])))
            {
                case KillMode::InsideBox:
                    return box;
                case KillMode::OutsideBox:
                    return !box;
                case KillMode::InsideSphere:
                    return sphere;
                case KillMode::OutsideSphere:
                    return !sphere;
                default:
                    return x * size[0] + y * size[1] + z * size[2] < 0.0f;
            }
        }
    }

    void Runtime::Spawn(size_t emitterIndex, uint32_t count, const DirectX::XMFLOAT3* eventPosition,
                        const DirectX::XMFLOAT3* worldOffset, const DirectX::XMFLOAT3* eventVelocity)
    {
        const auto& emitter = m_System.Emitters[emitterIndex];
        const uint32_t available = emitter.MaxParticles - m_LiveCounts[emitterIndex];
        const auto accepted = (std::min)(count, available);
        m_LiveCounts[emitterIndex] += accepted;
        m_Dropped += count - accepted;
        const auto random = [&]() {
            m_Random ^= m_Random << 13;
            m_Random ^= m_Random >> 17;
            m_Random ^= m_Random << 5;
            return float(m_Random >> 8) / 16777216.0f;
        };
        for (uint32_t i = 0; i < accepted; ++i)
        {
            Particle particle;
            particle.Id = m_NextParticle++;
            particle.EmitterId = emitter.Id;
            for (const auto& module : emitter.Modules)
            {
                if (!module.Enabled)
                {
                    continue;
                }
                const auto value = Values(module, emitterIndex);
                if (module.Kind == ModuleKind::Initialize)
                {
                    particle.Lifetime = module.Secondary[0];
                    particle.Size = module.Secondary[1];
                    particle.Color = {value[0], value[1], value[2], value[3]};
                    // Uniform sphere direction with a cubic radial distribution.
                    const float z = random() * 2 - 1, angle = random() * DirectX::XM_2PI;
                    const float radius = module.Secondary[2] * std::cbrt(random());
                    const float xy = std::sqrt((std::max)(0.0f, 1 - z * z));
                    particle.Position = {radius * xy * std::cos(angle), radius * z, radius * xy * std::sin(angle)};
                }
                else if (module.Kind == ModuleKind::Velocity)
                {
                    particle.Velocity = {value[0] + (random() * 2 - 1) * module.Secondary[0],
                                         value[1] + (random() * 2 - 1) * module.Secondary[1],
                                         value[2] + (random() * 2 - 1) * module.Secondary[2]};
                }
                else if (module.Kind == ModuleKind::StaticMeshLocation && m_StaticSpawnSurface &&
                         !m_StaticSpawnSurface->empty())
                {
                    const auto& surface = *m_StaticSpawnSurface;
                    const float target = random() * surface.back().CumulativeArea;
                    const auto found = std::lower_bound(surface.begin(), surface.end(), target,
                        [](const SpawnTriangle& triangle, float area) { return triangle.CumulativeArea < area; });
                    const float radius = std::sqrt(random());
                    const float along = random();
                    const auto a = XMLoadFloat3(&found->A);
                    const auto b = XMLoadFloat3(&found->B);
                    const auto c = XMLoadFloat3(&found->C);
                    XMStoreFloat3(&particle.Position, a * (1 - radius) + b * (radius * (1 - along)) + c * (radius * along));
                    const auto normal = XMVector3Normalize(XMVector3Cross(b - a, c - a));
                    XMStoreFloat3(&particle.Velocity, XMLoadFloat3(&particle.Velocity) + normal * value[0]);
                }
                else if (module.Kind == ModuleKind::SkeletalMeshLocation && m_SkeletalSpawnPoints &&
                         !m_SkeletalSpawnPoints->empty())
                {
                    const auto& points = *m_SkeletalSpawnPoints;
                    const auto index = value[0] < 0 ? static_cast<size_t>(random() * points.size())
                                                   : static_cast<size_t>(value[0]);
                    if (index < points.size())
                    {
                        particle.Position = points[index];
                    }
                }
                else if (module.Kind == ModuleKind::BoxLocation)
                {
                    particle.Position.x += (random() * 2 - 1) * std::abs(value[0]);
                    particle.Position.y += (random() * 2 - 1) * std::abs(value[1]);
                    particle.Position.z += (random() * 2 - 1) * std::abs(value[2]);
                }
                else if (module.Kind == ModuleKind::ShapeLocation)
                {
                    SpawnInShape(module, value, random, particle);
                }
                else if (module.Kind == ModuleKind::SpriteRotation)
                {
                    particle.Rotation = std::lerp(value[0], value[1], random());
                    particle.RotationRate = std::lerp(value[2], value[3], random());
                }
                else if (module.Kind == ModuleKind::ConeVelocity)
                {
                    const auto axis = XMVector3Normalize(XMVectorSet(value[0], value[1], value[2], 0));
                    const auto reference =
                        std::abs(XMVectorGetY(axis)) < 0.99f ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
                    const auto tangent = XMVector3Normalize(XMVector3Cross(reference, axis));
                    const auto bitangent = XMVector3Cross(axis, tangent);
                    const float cosine = std::lerp(std::cos(module.Secondary[0] * XM_PI / 180.0f), 1.0f, random());
                    const float sine = std::sqrt((std::max)(0.0f, 1.0f - cosine * cosine));
                    const float angle = random() * XM_2PI;
                    const float speed = (std::max)(0.0f, value[3] + (random() * 2.0f - 1.0f) * module.Secondary[1]);
                    auto direction = XMVectorAdd(XMVectorScale(axis, cosine),
                                                 XMVectorAdd(XMVectorScale(tangent, sine * std::cos(angle)),
                                                             XMVectorScale(bitangent, sine * std::sin(angle))));
                    // NiagaraのAdd Velocityと同じく、既存の初速度へ加算する。
                    XMStoreFloat3(&particle.Velocity,
                                  XMVectorAdd(XMLoadFloat3(&particle.Velocity), XMVectorScale(direction, speed)));
                }
                else if (module.Kind == ModuleKind::CustomGraph && module.ExecutionStage == Stage::ParticleSpawn)
                {
                    ApplyGraph(module, particle, emitterIndex);
                }
            }
            if (!emitter.LocalSpace)
            {
                const auto transform = DirectX::XMLoadFloat4x4(&m_Transform);
                DirectX::XMStoreFloat3(&particle.Position, DirectX::XMVector3TransformCoord(
                                                               DirectX::XMLoadFloat3(&particle.Position), transform));
                DirectX::XMStoreFloat3(&particle.Velocity, DirectX::XMVector3TransformNormal(
                                                               DirectX::XMLoadFloat3(&particle.Velocity), transform));
            }
            if (worldOffset && !emitter.LocalSpace)
            {
                particle.Position.x += worldOffset->x;
                particle.Position.y += worldOffset->y;
                particle.Position.z += worldOffset->z;
            }
            if (eventPosition)
            {
                particle.Position = *eventPosition;
            }
            if (eventVelocity)
            {
                XMStoreFloat3(&particle.Velocity, XMLoadFloat3(&particle.Velocity) + XMLoadFloat3(eventVelocity));
            }
            particle.InitialColor = particle.Color;
            particle.InitialSize = particle.Size;
            m_Particles.push_back(particle);
        }
    }

    namespace
    {
        void CollideSceneDepth(Particle& particle, const SceneDepthSnapshot& depth, FXMMATRIX world, FXMMATRIX inverseWorld,
                               const std::array<float, 4>& settings)
        {
            const auto viewProjection = XMLoadFloat4x4(&depth.ViewProjection);
            const auto inverseViewProjection = XMLoadFloat4x4(&depth.InverseViewProjection);
            const auto position = XMVector3TransformCoord(XMLoadFloat3(&particle.Position), world);
            const auto velocity = XMVector3TransformNormal(XMLoadFloat3(&particle.Velocity), world);
            const auto clip = XMVector4Transform(XMVectorSetW(position, 1), viewProjection);
            const float w = XMVectorGetW(clip);
            if (!(w > 1e-5f))
            {
                return;
            }
            const float u = XMVectorGetX(clip) / w * 0.5f + 0.5f;
            const float v = 0.5f - XMVectorGetY(clip) / w * 0.5f;
            if (!(u > 0 && u < 1 && v > 0 && v < 1))
            {
                return;
            }
            const auto x = static_cast<uint32_t>(u * depth.Width);
            const auto y = static_cast<uint32_t>(v * depth.Height);
            if (x == 0 || y == 0 || x + 1 >= depth.Width || y + 1 >= depth.Height)
            {
                return;
            }
            const float center = depth.Pixels[y * depth.RowStride + x];
            const float right = depth.Pixels[y * depth.RowStride + x + 1];
            const float below = depth.Pixels[(y + 1) * depth.RowStride + x];
            if (!(center > 0 && right > 0 && below > 0))
            {
                return;
            }
            const auto worldPoint = [&](float sampleU, float sampleV, float sampleDepth) {
                return XMVector3TransformCoord(XMVectorSet(2 * sampleU - 1, 1 - 2 * sampleV, sampleDepth, 1),
                                               inverseViewProjection);
            };
            const float dx = 1.0f / depth.Width, dy = 1.0f / depth.Height;
            const auto surface = worldPoint(u, v, center);
            const auto edgeX = worldPoint(u + dx, v, right) - surface;
            const auto edgeY = worldPoint(u, v + dy, below) - surface;
            const auto cross = XMVector3Cross(edgeX, edgeY);
            const float length = XMVectorGetX(XMVector3Length(cross));
            if (!(length > 1e-7f))
            {
                return;
            }
            auto normal = cross / length;
            if (XMVectorGetX(XMVector3Dot(normal, worldPoint(u, v, 1) - surface)) < 0)
            {
                normal = -normal;
            }
            const float normalSpeed = XMVectorGetX(XMVector3Dot(velocity, normal));
            const float distance = XMVectorGetX(XMVector3Dot(position - surface, normal));
            const float radius = (std::max)(0.0f, settings[1]);
            const float tolerance = (std::max)(0.0f, settings[2]);
            if (!(normalSpeed < 0 && distance <= radius && distance >= -tolerance))
            {
                return;
            }
            const float restitution = std::clamp(settings[0], 0.0f, 1.0f);
            if (-normalSpeed > particle.ImpactSpeed)
            {
                particle.ImpactSpeed = -normalSpeed;
                particle.ImpactVelocity = particle.Velocity;
                XMStoreFloat3(&particle.ImpactNormal, XMVector3Normalize(
                    XMVector3TransformNormal(normal, XMMatrixTranspose(world))));
            }
            XMStoreFloat3(&particle.Position, XMVector3TransformCoord(position + normal * (radius - distance), inverseWorld));
            XMStoreFloat3(&particle.Velocity, XMVector3TransformNormal(
                velocity - normal * (normalSpeed * (1 + restitution)), inverseWorld));
        }
    }

    void Runtime::Step()
    {
        for (const auto& module : m_System.Modules)
        {
            if (module.ExecutionStage == Stage::SystemUpdate)
            {
                ExecuteParameterModule(module, m_System.Emitters.size());
            }
        }
        if (m_Failed)
        {
            return;
        }
        const DirectX::XMFLOAT3 origin{m_Transform._41, m_Transform._42, m_Transform._43};
        const DirectX::XMFLOAT3 previous = m_HasPreviousSpawnOrigin ? m_PreviousSpawnOrigin : origin;
        const DirectX::XMFLOAT3 movement{origin.x - previous.x, origin.y - previous.y, origin.z - previous.z};
        const float distance = std::hypot(movement.x, movement.y, movement.z);
        const float cameraDistance = std::hypot(origin.x - m_CameraPosition.x, origin.y - m_CameraPosition.y,
                                                origin.z - m_CameraPosition.z);
        m_PreviousSpawnOrigin = origin;
        m_HasPreviousSpawnOrigin = true;

        const bool solo = std::any_of(m_System.Emitters.begin(), m_System.Emitters.end(), [](const Emitter& e) {
            return e.Enabled && e.Solo;
        });
        const uint64_t cycleSteps =
            (std::max)(uint64_t(1), static_cast<uint64_t>(std::llround(m_System.Duration * 60.0)));
        const uint64_t phaseStep = m_System.Loop ? m_Step % cycleSteps : m_Step;
        const double phase = double(phaseStep) / 60;
        const auto active = [&](const Emitter& e) {
            return e.Enabled && (!solo || e.Solo);
        };
        for (size_t ei = 0; ei < m_System.Emitters.size(); ++ei)
        {
            const auto& emitter = m_System.Emitters[ei];
            if (!active(emitter) || (!m_System.Loop && m_Step >= cycleSteps))
            {
                continue;
            }
            const double overlap = (std::max)(0.0, (std::min)(phase + 1.0 / 60, double(emitter.End)) -
                                                       (std::max)(phase, double(emitter.Start)));
            const auto activationStep = static_cast<uint64_t>(std::ceil(emitter.Start * 60.0 - 1e-5));
            if (overlap > 0 || phaseStep == activationStep)
            {
                for (const auto& module : emitter.Modules)
                {
                    if ((!m_EmitterSpawned[ei] && module.ExecutionStage == Stage::EmitterSpawn) ||
                        (overlap > 0 && module.ExecutionStage == Stage::EmitterUpdate))
                    {
                        ExecuteParameterModule(module, ei);
                    }
                }
                m_EmitterSpawned[ei] = true;
                if (m_Failed)
                {
                    return;
                }
            }
            float spawnDensity = 1;
            if (m_HasCameraPosition && std::isfinite(cameraDistance))
            {
                for (const auto& module : emitter.Modules)
                {
                    if (module.Enabled && module.Kind == ModuleKind::VFXDistanceBudget)
                    {
                        const auto value = Values(module, ei);
                        const float range = (std::max)(value[1] - value[0], 1e-5f);
                        const float t = std::clamp((cameraDistance - value[0]) / range, 0.0f, 1.0f);
                        spawnDensity *= std::lerp(1.0f, std::clamp(value[2], 0.0f, 1.0f), t);
                    }
                }
            }

            for (size_t mi = 0; mi < emitter.Modules.size(); ++mi)
            {
                const auto& module = emitter.Modules[mi];
                if (!module.Enabled)
                {
                    continue;
                }
                const auto value = Values(module, ei);
                uint32_t count = 0;
                if ((module.Kind == ModuleKind::SpawnRate || module.Kind == ModuleKind::MatterSpawnRate) && overlap > 0)
                {
                    const double rate = module.Kind == ModuleKind::MatterSpawnRate
                                            ? MatterSpawn::Rate(value[0], module.Secondary, m_MatterInput)
                                            : value[0];
                    auto& remainder = m_SpawnRemainders[ei * MaxModules + mi];
                    remainder += rate * overlap * spawnDensity;
                    count = static_cast<uint32_t>(std::floor(remainder + 1e-8));
                    remainder -= count;
                }
                else if (module.Kind == ModuleKind::BeatBurst)
                {
                    auto& previous = m_SpawnRemainders[ei * MaxModules + mi];
                    const float signal = std::clamp(value[0], 0.0f, 1.0f);
                    const float threshold = module.Secondary[1];
                    if (overlap > 0 && previous < threshold && signal >= threshold)
                    {
                        count = static_cast<uint32_t>(std::round(signal * module.Secondary[0] * spawnDensity));
                    }
                    previous = signal;
                }
                else if (module.Kind == ModuleKind::SpawnPerUnit)
                {
                    auto& remainder = m_SpawnRemainders[ei * MaxModules + mi];
                    if (overlap <= 0 || !std::isfinite(distance) || distance > module.Secondary[0])
                    {
                        remainder = 0;
                        continue;
                    }
                    const double alongSegment = double(distance) * std::clamp(value[0], 0.0f, 10000.0f) * spawnDensity;
                    if (alongSegment <= 0)
                    {
                        continue;
                    }

                    const double units = remainder + alongSegment;
                    const auto requested = static_cast<uint64_t>(std::floor(units));
                    const uint32_t available = emitter.MaxParticles - m_LiveCounts[ei];
                    const auto accepted = static_cast<uint32_t>((std::min)(requested, uint64_t(available)));
                    for (uint32_t i = 0; i < accepted; ++i)
                    {
                        const float offset = static_cast<float>((double(i) + 1 - remainder) / alongSegment - 1);
                        const DirectX::XMFLOAT3 worldOffset{
                            movement.x * offset, movement.y * offset, movement.z * offset};
                        Spawn(ei, 1, nullptr, &worldOffset);
                    }
                    m_Dropped += requested - accepted;
                    remainder = units - static_cast<double>(requested);
                }
                else if (module.Kind == ModuleKind::Burst)
                {
                    const auto burstStep = static_cast<uint64_t>(std::ceil((emitter.Start + value[1]) * 60.0 - 1e-5));
                    if (phaseStep == burstStep && phase <= emitter.End)
                    {
                        count = static_cast<uint32_t>(std::round(value[0] * spawnDensity));
                    }
                }
                if (count)
                {
                    Spawn(ei, count);
                }
            }
        }
        // Keep lifecycle graphs and spawning active, but skip simulation setup when there's nothing to update.
        if (m_Particles.empty())
        {
            ++m_Step;
            return;
        }

        for (auto& particle : m_Particles)
        {
            particle.ImpactSpeed = 0;
        }
        std::vector<GPUEmitterUpdate> gpuUpdates;
        for (size_t ei = 0; ei < m_System.Emitters.size(); ++ei)
        {
            const auto& emitter = m_System.Emitters[ei];
            if (!active(emitter) || emitter.Simulation != Backend::GPU || m_LiveCounts[ei] == 0)
            {
                continue;
            }
            auto& update = gpuUpdates.emplace_back(GPUEmitterUpdate{&emitter, m_System.Parameters});
            for (auto& parameter : update.Parameters)
            {
                if (const auto* current = RuntimeParameter(parameter.Name, ei))
                {
                    parameter.Value = current->Value;
                }
            }
        }
        if (!gpuUpdates.empty() && !UpdateGPU(gpuUpdates, m_Particles, Time(), StepSeconds, m_Diagnostic))
        {
            m_Failed = true;
            return;
        }

        struct Event
        {
            size_t Emitter;
            uint32_t Count;
            DirectX::XMFLOAT3 Position;
            DirectX::XMFLOAT3 Velocity{};
        };

        struct DepthCollision
        {
            XMFLOAT4X4 World, Inverse;
            std::array<float, 4> Settings{};
            bool Enabled = false;
        };
        std::vector<DepthCollision> depthCollisions;
        if (m_SceneDepth && m_SceneDepth->Pixels)
        {
            depthCollisions.resize(m_System.Emitters.size());
            for (size_t i = 0; i < m_System.Emitters.size(); ++i)
            {
                const auto& emitter = m_System.Emitters[i];
                const auto module = std::find_if(emitter.Modules.begin(), emitter.Modules.end(), [](const Module& entry) {
                    return entry.Enabled && entry.Kind == ModuleKind::SceneDepthCollision;
                });
                if (module == emitter.Modules.end())
                {
                    continue;
                }
                const auto world = emitter.LocalSpace ? XMLoadFloat4x4(&m_Transform) : XMMatrixIdentity();
                XMVECTOR determinant;
                const auto inverse = XMMatrixInverse(&determinant, world);
                if (std::abs(XMVectorGetX(determinant)) > 1e-8f)
                {
                    auto& collision = depthCollisions[i];
                    XMStoreFloat4x4(&collision.World, world);
                    XMStoreFloat4x4(&collision.Inverse, inverse);
                    collision.Settings = Values(*module, i);
                    collision.Enabled = true;
                }
            }
        }
        // Pre-resolve emitter module values and step-invariant math once outside the particle loop.
        struct PreparedModule
        {
            Vector Value{};
            float DragDamping = 1.0f;
            float SurfaceFriction = 1.0f;
            XMFLOAT3 NormalizedAxis{};
            bool ValidAxis = false;
            uint16_t ModuleIndex = 0;
        };

        static_assert(MaxModules <= (std::numeric_limits<uint16_t>::max)());

        struct PreparedEmitter
        {
            std::vector<PreparedModule> Modules;
            bool Active = false;
            bool HasPostIntegrateCollision = false;
            // Kill volumes and stretch run after either backend has moved the particle.
            std::vector<PreparedModule> Final;
        };

        std::vector<PreparedEmitter> preparedEmitters(m_System.Emitters.size());
        for (size_t ei = 0; ei < m_System.Emitters.size(); ++ei)
        {
            const auto& emitter = m_System.Emitters[ei];
            auto& prepared = preparedEmitters[ei];
            prepared.Active = active(emitter);
            if (prepared.Active && m_LiveCounts[ei] != 0)
            {
                for (size_t mi = 0; mi < emitter.Modules.size(); ++mi)
                {
                    const auto& module = emitter.Modules[mi];
                    if (module.Enabled &&
                        (module.Kind == ModuleKind::KillVolume || module.Kind == ModuleKind::VelocityStretch))
                    {
                        auto& entry = prepared.Final.emplace_back();
                        entry.ModuleIndex = static_cast<uint16_t>(mi);
                        entry.Value = Values(module, ei);
                    }
                }
            }
            // Regular spawns have already updated the live counts for this step.
            if (!prepared.Active || emitter.Simulation != Backend::CPU || m_LiveCounts[ei] == 0)
            {
                continue;
            }
            prepared.Modules.reserve(emitter.Modules.size());
            for (size_t mi = 0; mi < emitter.Modules.size(); ++mi)
            {
                const auto& module = emitter.Modules[mi];
                if (!module.Enabled)
                {
                    continue;
                }
                // Skip work handled by spawning, events or scene depth. Keep update and collision modules
                // in authored order, including any new kinds not explicitly excluded here.
                switch (module.Kind)
                {
                    case ModuleKind::SpawnRate:
                    case ModuleKind::MatterSpawnRate:
                    case ModuleKind::Burst:
                    case ModuleKind::BeatBurst:
                    case ModuleKind::SpawnPerUnit:
                    case ModuleKind::VFXDistanceBudget:
                    case ModuleKind::Initialize:
                    case ModuleKind::Velocity:
                    case ModuleKind::ConeVelocity:
                    case ModuleKind::BoxLocation:
                    case ModuleKind::StaticMeshLocation:
                    case ModuleKind::SkeletalMeshLocation:
                    case ModuleKind::DeathEventSpawn:
                    case ModuleKind::ImpactSplitBurst:
                    case ModuleKind::SceneDepthCollision:
                    case ModuleKind::ShapeLocation:
                    case ModuleKind::SpriteRotation:
                    case ModuleKind::KillVolume:
                    case ModuleKind::VelocityStretch:
                        continue;
                    default:
                        break;
                }
                auto& entry = prepared.Modules.emplace_back();
                entry.ModuleIndex = static_cast<uint16_t>(mi);
                entry.Value = Values(module, ei);
                if (module.Kind == ModuleKind::Drag)
                {
                    entry.DragDamping = std::exp(-entry.Value[0] * StepSeconds);
                }
                else if (module.Kind == ModuleKind::WindForce)
                {
                    entry.DragDamping = std::exp(-entry.Value[3] * StepSeconds);
                }
                else if (module.Kind == ModuleKind::VortexForce)
                {
                    const auto axis = XMVector3Normalize(XMVectorSet(entry.Value[0], entry.Value[1], entry.Value[2], 0.0f));
                    XMStoreFloat3(&entry.NormalizedAxis, axis);
                    entry.ValidAxis = true;
                }
                else if (module.Kind == ModuleKind::SurfaceSlide)
                {
                    prepared.HasPostIntegrateCollision = true;
                    const auto planeNormal = XMVectorSet(entry.Value[0], entry.Value[1], entry.Value[2], 0.0f);
                    const float length = XMVectorGetX(XMVector3Length(planeNormal));
                    if (length >= 1e-5f)
                    {
                        XMStoreFloat3(&entry.NormalizedAxis, XMVectorScale(planeNormal, 1.0f / length));
                        entry.ValidAxis = true;
                    }
                    entry.SurfaceFriction = std::exp(-module.Secondary[0] * StepSeconds);
                }
                else if (module.Kind == ModuleKind::GroundCollision)
                {
                    prepared.HasPostIntegrateCollision = true;
                }
            }
        }

        const float currentTime = Time();
        uint64_t cachedEmitterId = 0;
        size_t cachedEmitterIndex = m_System.Emitters.size();
        std::vector<Event> events;

        // Every event in a step shares the same transform. Resolve its inverse only if a
        // world-space source targets a local emitter; cache singular results as well.
        std::optional<XMMATRIX> eventInverse;
        bool inverseChecked = false;
        const auto eventTransform = [&](bool toLocal, XMMATRIX& transform) {
            if (!toLocal)
            {
                transform = XMLoadFloat4x4(&m_Transform);
                return true;
            }
            if (!inverseChecked)
            {
                const auto world = XMLoadFloat4x4(&m_Transform);
                const float determinant = XMVectorGetX(XMMatrixDeterminant(world));
                if (std::isfinite(determinant) && std::abs(determinant) >= 1e-8f)
                {
                    eventInverse = XMMatrixInverse(nullptr, world);
                }
                inverseChecked = true;
            }
            if (!eventInverse)
            {
                return false;
            }
            transform = *eventInverse;
            return true;
        };

        // Reuse the resolved emitter index to count survivors before deferred events consume capacity.
        std::fill(m_LiveCounts.begin(), m_LiveCounts.end(), 0);
        // Spawning from events is deferred so vector reallocation cannot invalidate an updating particle.
        for (auto& particle : m_Particles)
        {
            size_t emitterIndex = m_System.Emitters.size();
            if (cachedEmitterIndex < m_System.Emitters.size() && cachedEmitterId == particle.EmitterId)
            {
                emitterIndex = cachedEmitterIndex;
            }
            else
            {
                for (size_t i = 0; i < m_System.Emitters.size(); ++i)
                {
                    if (m_System.Emitters[i].Id == particle.EmitterId)
                    {
                        emitterIndex = i;
                        cachedEmitterId = particle.EmitterId;
                        cachedEmitterIndex = i;
                        break;
                    }
                }
            }
            if (emitterIndex >= m_System.Emitters.size())
            {
                particle.Lifetime = 0;
                continue;
            }
            const auto& emitter = m_System.Emitters[emitterIndex];
            const auto& prepared = preparedEmitters[emitterIndex];
            if (!prepared.Active)
            {
                particle.Lifetime = 0;
                continue;
            }
            if (emitter.Simulation == Backend::CPU)
            {
                particle.Age += StepSeconds;
                const float normalizedAge =
                    std::clamp(particle.Age / (std::max)(particle.Lifetime, StepSeconds), 0.0f, 1.0f);
                for (const auto& pre : prepared.Modules)
                {
                    const auto& module = emitter.Modules[pre.ModuleIndex];
                    const auto& value = pre.Value;
                    const float t = normalizedAge;
                    switch (module.Kind)
                    {
                        case ModuleKind::PointAttraction: {
                            const auto offset = XMVectorSubtract(XMVectorSet(value[0], value[1], value[2], 0.0f),
                                                                 XMLoadFloat3(&particle.Position));
                            const float distanceSq = XMVectorGetX(XMVector3LengthSq(offset));
                            const float maxRadius = module.Secondary[0];
                            if (distanceSq > 1e-10f && distanceSq < maxRadius * maxRadius)
                            {
                                const float distance = std::sqrt(distanceSq);
                                const float weight = std::pow(1.0f - distance / maxRadius, module.Secondary[1]);
                                XMStoreFloat3(
                                    &particle.Velocity,
                                    XMVectorAdd(XMLoadFloat3(&particle.Velocity),
                                                XMVectorScale(offset, value[3] * weight * StepSeconds / distance)));
                            }
                            break;
                        }
                        case ModuleKind::VortexForce: {
                            const auto axis = XMLoadFloat3(&pre.NormalizedAxis);
                            const auto offset = XMVectorSubtract(
                                XMLoadFloat3(&particle.Position),
                                XMVectorSet(module.Secondary[0], module.Secondary[1], module.Secondary[2], 0.0f));
                            const auto radial =
                                XMVectorSubtract(offset, XMVectorScale(axis, XMVectorGetX(XMVector3Dot(offset, axis))));
                            const float distanceSq = XMVectorGetX(XMVector3LengthSq(radial));
                            const float maxRadius = module.Secondary[3];
                            if (distanceSq > 1e-10f && distanceSq < maxRadius * maxRadius)
                            {
                                const float distance = std::sqrt(distanceSq);
                                const float force = value[3] * (1.0f - distance / maxRadius);
                                XMStoreFloat3(&particle.Velocity,
                                              XMVectorAdd(XMLoadFloat3(&particle.Velocity),
                                                          XMVectorScale(XMVector3Cross(axis, radial),
                                                                        force * StepSeconds / distance)));
                            }
                            break;
                        }
                        case ModuleKind::LimitVelocity: {
                            const auto velocity = XMLoadFloat3(&particle.Velocity);
                            const float speedSq = XMVectorGetX(XMVector3LengthSq(velocity));
                            const float limit = value[0];
                            if (speedSq > limit * limit && speedSq > 1e-10f)
                            {
                                XMStoreFloat3(&particle.Velocity, XMVectorScale(velocity, limit / std::sqrt(speedSq)));
                            }
                            break;
                        }
                        case ModuleKind::RenderRadialWave: {
                            const auto radial = XMVectorSubtract(XMLoadFloat3(&particle.Position),
                                                                 XMVectorSet(value[0], value[1], value[2], 0.0f));
                            const float distanceSq = XMVectorGetX(XMVector3LengthSq(radial));
                            const float maxRadius = module.Secondary[3];
                            if (distanceSq > 1e-10f && distanceSq < maxRadius * maxRadius)
                            {
                                const float distance = std::sqrt(distanceSq);
                                const float phase =
                                    (distance * module.Secondary[1] - currentTime * module.Secondary[0]) * XM_2PI +
                                    module.Secondary[2];
                                const float force = std::sin(phase) * value[3] * (1.0f - distance / maxRadius);
                                XMStoreFloat3(&particle.Velocity,
                                              XMVectorAdd(XMLoadFloat3(&particle.Velocity),
                                                          XMVectorScale(radial, force * StepSeconds / distance)));
                            }
                            break;
                        }
                        case ModuleKind::RenderSpeedColor: {
                            const float speed = XMVectorGetX(XMVector3Length(XMLoadFloat3(&particle.Velocity)));
                            const float blend = std::clamp(
                                (speed - value[3]) / (std::max)(module.Secondary[3] - value[3], 1e-5f), 0.0f, 1.0f);
                            particle.Color.x =
                                particle.InitialColor.x * std::lerp(value[0], module.Secondary[0], blend);
                            particle.Color.y =
                                particle.InitialColor.y * std::lerp(value[1], module.Secondary[1], blend);
                            particle.Color.z =
                                particle.InitialColor.z * std::lerp(value[2], module.Secondary[2], blend);
                            break;
                        }
                        case ModuleKind::Gravity:
                            particle.Velocity.x += value[0] * StepSeconds;
                            particle.Velocity.y += value[1] * StepSeconds;
                            particle.Velocity.z += value[2] * StepSeconds;
                            break;
                        case ModuleKind::Drag: {
                            particle.Velocity.x *= pre.DragDamping;
                            particle.Velocity.y *= pre.DragDamping;
                            particle.Velocity.z *= pre.DragDamping;
                            break;
                        }
                        case ModuleKind::WindForce: {
                            const float seed = float(particle.Id % 10000) * 0.61803399f;
                            const float gust =
                                1.0f + module.Secondary[0] *
                                           std::sin(currentTime * module.Secondary[1] * XM_2PI + seed);
                            const float follow = pre.DragDamping;
                            particle.Velocity.x = std::lerp(value[0] * gust, particle.Velocity.x, follow);
                            particle.Velocity.y = std::lerp(value[1] * gust, particle.Velocity.y, follow);
                            particle.Velocity.z = std::lerp(value[2] * gust, particle.Velocity.z, follow);
                            break;
                        }
                        case ModuleKind::CurlNoiseForce: {
                            // Curl of a periodic vector potential, normalized by its spatial frequency.
                            const float frequency = module.Secondary[0];
                            const float phase = currentTime * module.Secondary[1];
                            const float x = particle.Position.x * frequency + phase;
                            const float y = particle.Position.y * frequency + phase * 1.31f;
                            const float z = particle.Position.z * frequency + phase * 0.79f;
                            const float cosXY = std::cos(x + y);
                            const float cosYZ = std::cos(y + z);
                            const float cosZX = std::cos(z + x);
                            const float strength = value[0] * StepSeconds;
                            particle.Velocity.x += (cosXY - cosZX) * strength;
                            particle.Velocity.y += (cosYZ - cosXY) * strength;
                            particle.Velocity.z += (cosZX - cosYZ) * strength;
                            break;
                        }
                        case ModuleKind::Noise: {
                            const float f = module.Secondary[0];
                            const float seed = float(particle.Id % 10000) * 0.61803399f;
                            particle.Velocity.x +=
                                std::sin(particle.Position.y * f + currentTime + seed) * value[0] * StepSeconds;
                            particle.Velocity.y +=
                                std::sin(particle.Position.z * f + currentTime * 1.13f + seed) * value[1] * StepSeconds;
                            particle.Velocity.z +=
                                std::sin(particle.Position.x * f + currentTime * 0.91f + seed) * value[2] * StepSeconds;
                            break;
                        }
                        case ModuleKind::ColorOverLife: {
                            Vector color{};
                            for (size_t c = 0; c < 4; ++c)
                            {
                                color[c] = value[c] + (module.Secondary[c] - value[c]) * t;
                            }
                            color = CurveValue(module, t, color);
                            particle.Color = {particle.InitialColor.x * color[0], particle.InitialColor.y * color[1],
                                              particle.InitialColor.z * color[2], particle.InitialColor.w * color[3]};
                            break;
                        }
                        case ModuleKind::SplineFlow: {
                            const float duration = (std::max)(value[3], StepSeconds);
                            const float progress = std::clamp(particle.Age / duration, 0.0f, 1.0f);
                            const auto start = XMVectorSet(module.Secondary[0], module.Secondary[1], module.Secondary[2], 0.0f);
                            const auto end = XMVectorSet(value[0], value[1], value[2], 0.0f);
                            const auto up = XMVectorSet(0.0f, module.Secondary[3], 0.0f, 0.0f);
                            const auto position = XMVectorLerp(start, end, progress) + up * (4.0f * progress * (1.0f - progress));
                            const auto velocity = progress < 1.0f
                                                      ? (end - start + up * (4.0f * (1.0f - 2.0f * progress))) / duration
                                                      : XMVectorZero();
                            XMStoreFloat3(&particle.Position, position - velocity * StepSeconds);
                            XMStoreFloat3(&particle.Velocity, velocity);
                            break;
                        }
                        case ModuleKind::PulseScale: {
                            const float pulse = 0.5f - 0.5f * std::cos(XM_2PI * particle.Age * value[2]);
                            particle.Size = particle.InitialSize * (std::max)(0.0f, std::lerp(value[0], value[1], pulse));
                            break;
                        }
                        case ModuleKind::ScaleOverLife:
                            particle.Size =
                                (std::max)(0.0f, particle.InitialSize *
                                                     CurveValue(module, t,
                                                                {value[0] + (module.Secondary[0] - value[0]) * t, 0.0f,
                                                                 0.0f, 0.0f})[0]);
                            break;
                        case ModuleKind::GroundCollision:
                            if (particle.Position.y < value[0])
                            {
                                particle.Position.y = value[0];
                                if (particle.Velocity.y < 0.0f)
                                {
                                    if (-particle.Velocity.y > particle.ImpactSpeed)
                                    {
                                        particle.ImpactSpeed = -particle.Velocity.y;
                                        particle.ImpactVelocity = particle.Velocity;
                                        particle.ImpactNormal = {0.0f, 1.0f, 0.0f};
                                    }
                                    particle.Velocity.y = -particle.Velocity.y * value[1];
                                }
                            }
                            break;
                        case ModuleKind::CustomGraph:
                            if (module.ExecutionStage == Stage::ParticleUpdate)
                            {
                                ApplyGraph(module, particle, emitterIndex);
                            }
                            break;
                        default:
                            break;
                    }
                }
                particle.Position.x += particle.Velocity.x * StepSeconds;
                particle.Position.y += particle.Velocity.y * StepSeconds;
                particle.Position.z += particle.Velocity.z * StepSeconds;
                if (prepared.HasPostIntegrateCollision)
                {
                    for (const auto& pre : prepared.Modules)
                    {
                        const auto& module = emitter.Modules[pre.ModuleIndex];
                        const auto& value = pre.Value;
                        if (module.Kind == ModuleKind::SurfaceSlide)
                        {
                            if (!pre.ValidAxis)
                            {
                                continue;
                            }
                            const auto normal = XMLoadFloat3(&pre.NormalizedAxis);
                            const auto position = XMLoadFloat3(&particle.Position);
                            const auto velocity = XMLoadFloat3(&particle.Velocity);
                            const float distance = XMVectorGetX(XMVector3Dot(normal, position)) - value[3];
                            const float normalSpeed = XMVectorGetX(XMVector3Dot(normal, velocity));
                            // The margin keeps friction acting on a resting particle despite rounding.
                            if (distance <= 1e-5f && normalSpeed <= 1e-5f)
                            {
                                if (-normalSpeed > particle.ImpactSpeed)
                                {
                                    particle.ImpactSpeed = -normalSpeed;
                                    particle.ImpactVelocity = particle.Velocity;
                                    XMStoreFloat3(&particle.ImpactNormal, normal);
                                }
                                XMStoreFloat3(&particle.Position,
                                              XMVectorSubtract(position, XMVectorScale(normal, distance)));
                                XMStoreFloat3(&particle.Velocity,
                                              XMVectorScale(XMVectorSubtract(velocity, XMVectorScale(normal, normalSpeed)),
                                                            pre.SurfaceFriction));
                            }
                        }
                        else if (module.Kind == ModuleKind::GroundCollision)
                        {
                            if (particle.Position.y < value[0])
                            {
                                particle.Position.y = value[0];
                                if (particle.Velocity.y < 0.0f)
                                {
                                    if (-particle.Velocity.y > particle.ImpactSpeed)
                                    {
                                        particle.ImpactSpeed = -particle.Velocity.y;
                                        particle.ImpactVelocity = particle.Velocity;
                                        particle.ImpactNormal = {0.0f, 1.0f, 0.0f};
                                    }
                                    particle.Velocity.y = -particle.Velocity.y * value[1];
                                }
                            }
                        }
                    }
                }
            }
            if (!depthCollisions.empty() && depthCollisions[emitterIndex].Enabled)
            {
                const auto& collision = depthCollisions[emitterIndex];
                CollideSceneDepth(particle, *m_SceneDepth, XMLoadFloat4x4(&collision.World),
                                  XMLoadFloat4x4(&collision.Inverse), collision.Settings);
            }
            particle.Rotation += particle.RotationRate * StepSeconds;
            for (const auto& entry : prepared.Final)
            {
                const auto& module = emitter.Modules[entry.ModuleIndex];
                if (module.Kind == ModuleKind::VelocityStretch)
                {
                    const float speed = XMVectorGetX(XMVector3Length(XMLoadFloat3(&particle.Velocity)));
                    particle.Stretch = std::clamp(1.0f + (speed - entry.Value[2]) * entry.Value[0], 1.0f,
                                                  (std::max)(entry.Value[1], 1.0f));
                }
                else if (InsideKillVolume(module, entry.Value, particle.Position))
                {
                    particle.Age = (std::max)(particle.Age, particle.Lifetime); // Death events still fire.
                }
            }
            if (particle.ImpactSpeed > 0)
            {
                const auto normal = XMLoadFloat3(&particle.ImpactNormal);
                const auto tangent = XMLoadFloat3(&particle.ImpactVelocity) + normal * particle.ImpactSpeed;
                for (const auto& module : emitter.Modules)
                {
                    if (!module.Enabled || module.Kind != ModuleKind::ImpactSplitBurst)
                    {
                        continue;
                    }
                    const auto value = Values(module, emitterIndex);
                    if (particle.ImpactSpeed < (std::max)(value[2], 1e-5f))
                    {
                        continue;
                    }
                    for (size_t group = 0; group < 2; ++group)
                    {
                        const auto target = static_cast<size_t>(module.Secondary[group]);
                        const auto count = static_cast<uint32_t>(std::clamp(value[group], 0.0f, float(MaxParticleCount)));
                        const auto& destination = m_System.Emitters[target];
                        if (!count || !active(destination) || phase < destination.Start || phase >= destination.End ||
                            (!m_System.Loop && m_Step >= cycleSteps) || events.size() >= MaxParticleCount)
                        {
                            continue;
                        }
                        auto position = XMLoadFloat3(&particle.Position);
                        auto velocity = (group == 0 ? tangent : tangent + normal * particle.ImpactSpeed) *
                                        (std::max)(0.0f, value[3]);
                        if (emitter.LocalSpace != destination.LocalSpace)
                        {
                            XMMATRIX transform;
                            if (!eventTransform(destination.LocalSpace, transform))
                            {
                                continue;
                            }
                            position = XMVector3TransformCoord(position, transform);
                            velocity = XMVector3TransformNormal(velocity, transform);
                        }
                        Event event{target, count, {}, {}};
                        XMStoreFloat3(&event.Position, position);
                        XMStoreFloat3(&event.Velocity, velocity);
                        events.push_back(event);
                    }
                }
            }
            if (particle.Age >= particle.Lifetime)
            {
                for (const auto& module : emitter.Modules)
                {
                    if (module.Enabled && module.Kind == ModuleKind::DeathEventSpawn &&
                        events.size() < MaxParticleCount)
                    {
                        const auto target = static_cast<size_t>(module.Secondary[0]);
                        const auto& targetEmitter = m_System.Emitters[target];
                        if (!active(targetEmitter) || phase < targetEmitter.Start || phase >= targetEmitter.End ||
                            (!m_System.Loop && m_Step >= cycleSteps))
                        {
                            continue;
                        }
                        XMFLOAT3 position = particle.Position;
                        if (emitter.LocalSpace != targetEmitter.LocalSpace)
                        {
                            XMMATRIX transform;
                            if (!eventTransform(targetEmitter.LocalSpace, transform))
                            {
                                m_Dropped += static_cast<uint32_t>(Values(module, emitterIndex)[0]);
                                continue;
                            }
                            XMStoreFloat3(&position, XMVector3TransformCoord(XMLoadFloat3(&position), transform));
                        }
                        events.push_back({target, static_cast<uint32_t>(Values(module, emitterIndex)[0]), position});
                    }
                }
            }
            else
            {
                ++m_LiveCounts[emitterIndex];
            }
        }
        std::erase_if(m_Particles, [](const Particle& p) {
            return p.Age >= p.Lifetime;
        });
        for (const auto& event : events)
        {
            Spawn(event.Emitter, event.Count, &event.Position, nullptr, &event.Velocity);
        }
        ++m_Step;
    }

    namespace
    {
        Json::Value JsonVector(const Vector& vector)
        {
            Json::Value result(Json::arrayValue);
            for (const auto value : vector)
            {
                result.append(value);
            }
            return result;
        }

        bool ReadVector(const Json::Value& value, Vector& vector)
        {
            if (!value.isArray() || value.size() != 4)
            {
                return false;
            }
            for (Json::ArrayIndex i = 0; i < 4; ++i)
            {
                if (!value[i].isNumeric())
                {
                    return false;
                }
                vector[i] = value[i].asFloat();
            }
            return Finite(vector);
        }

        bool ReadJson(const std::string& text, Json::Value& value, std::string& error)
        {
            Json::CharReaderBuilder builder;
            builder["rejectDupKeys"] = true;
            builder["failIfExtra"] = true;
            builder["stackLimit"] = 128;
            const auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
            return reader->parse(text.data(), text.data() + text.size(), &value, &error);
        }

        std::string JsonText(const Json::Value& value)
        {
            Json::StreamWriterBuilder writer;
            writer["indentation"] = "  ";
            return Json::writeString(writer, value);
        }
    }

    bool Save(const std::filesystem::path& path, const System& system, std::string& diagnostic)
    {
        if (!Validate(system, diagnostic))
        {
            return false;
        }
        try
        {
            Json::Value document(Json::objectValue);
            document["format"] = "Niagara";
            document["version"] = 1;
            document["name"] = system.Name;
            document["duration"] = system.Duration;
            document["loop"] = system.Loop;
            document["seed"] = system.Seed;
            document["parameters"] = Json::Value(Json::arrayValue);
            document["emitters"] = Json::Value(Json::arrayValue);
            for (const auto& parameter : system.Parameters)
            {
                Json::Value value(Json::objectValue);
                value["name"] = parameter.Name;
                value["type"] = static_cast<int>(parameter.Type);
                value["scope"] = static_cast<int>(parameter.Scope);
                value["value"] = JsonVector(parameter.Value);
                document["parameters"].append(value);
            }
            const auto writeModule = [&](const Module& module, Json::Value& item) {
                item["id"] = Json::UInt64(module.Id);
                item["kind"] = static_cast<int>(module.Kind);
                item["enabled"] = module.Enabled;
                item["value"] = JsonVector(module.Value);
                item["secondary"] = JsonVector(module.Secondary);
                item["parameter"] = module.ParameterName;
                item["target"] = static_cast<int>(module.Target);
                item["stage"] = static_cast<int>(module.ExecutionStage);
                item["output"] = Json::UInt64(module.OutputPin);
                item["curve"] = Json::Value(Json::arrayValue);
                for (const auto& key : module.Curve)
                {
                    Json::Value entry(Json::objectValue);
                    entry["time"] = key.Time;
                    entry["value"] = JsonVector(key.Value);
                    item["curve"].append(entry);
                }
                if (!module.Graph.Nodes.empty())
                {
                    Json::Value graph;
                    if (!ReadJson(module.Graph.Serialize(), graph, diagnostic))
                    {
                        return false;
                    }
                    item["graph"] = std::move(graph);
                }

                item["writeParameter"] = module.WriteParameter;
                return true;
            };
            document["modules"] = Json::Value(Json::arrayValue);
            for (const auto& module : system.Modules)
            {
                Json::Value item(Json::objectValue);
                if (!writeModule(module, item))
                {
                    return false;
                }
                document["modules"].append(std::move(item));
            }
            for (const auto& emitter : system.Emitters)
            {
                Json::Value value(Json::objectValue);
                value["id"] = Json::UInt64(emitter.Id);
                value["name"] = emitter.Name;
                value["position"] = Json::Value(Json::arrayValue);
                value["position"].append(emitter.Position[0]);
                value["position"].append(emitter.Position[1]);
                value["enabled"] = emitter.Enabled;
                value["solo"] = emitter.Solo;
                value["localSpace"] = emitter.LocalSpace;
                value["start"] = emitter.Start;
                value["end"] = emitter.End;
                value["maxParticles"] = emitter.MaxParticles;
                value["renderer"] = static_cast<int>(emitter.Renderer);
                if (emitter.Material)
                {
                    value["material"] = FormatAssetHandle(emitter.Material);
                }
                value["backend"] = static_cast<int>(emitter.Simulation);
                value["modules"] = Json::Value(Json::arrayValue);
                for (const auto& module : emitter.Modules)
                {
                    Json::Value item(Json::objectValue);
                    if (!writeModule(module, item))
                    {
                        return false;
                    }
                    value["modules"].append(std::move(item));
                }
                document["emitters"].append(std::move(value));
            }
            const auto serialized = JsonText(document);
            if (serialized.size() > 16 * 1024 * 1024)
            {
                diagnostic = "Niagara asset exceeds 16 MiB.";
                return false;
            }
            return WriteAssetFile(path, serialized, diagnostic);
        }
        catch (const std::exception& exception)
        {
            diagnostic = "Cannot save Niagara asset: " + std::string(exception.what());
            return false;
        }
    }

    bool Load(const std::filesystem::path& path, System& system, std::string& diagnostic)
    {
        diagnostic.clear();
        const auto fail = [&](const char* message) {
            diagnostic = message;
            return false;
        };
        try
        {
            std::error_code fileError;
            const auto size = std::filesystem::file_size(path, fileError);
            if (fileError || size > 16 * 1024 * 1024)
            {
                return fail("Cannot read Niagara asset or file exceeds 16 MiB.");
            }
            std::ifstream stream(path, std::ios::binary);
            if (!stream)
            {
                return fail("Cannot open Niagara asset.");
            }
            std::string text(static_cast<size_t>(size), '\0');
            stream.read(text.data(), static_cast<std::streamsize>(text.size()));
            if (!stream)
            {
                return fail("Cannot read complete Niagara asset.");
            }
            Json::Value document;
            if (!ReadJson(text, document, diagnostic))
            {
                return false;
            }
            if (!document.isObject() || document["format"] != "Niagara" || !document["version"].isInt() ||
                document["version"].asInt() != 1)
            {
                return fail("Unknown Niagara format or version.");
            }
            if (!document["name"].isString() || !document["duration"].isNumeric() || !document["loop"].isBool() ||
                !document["seed"].isUInt() || !document["parameters"].isArray() || !document["emitters"].isArray() ||
                document["parameters"].size() > MaxParameters || document["emitters"].size() > MaxEmitters)
            {
                return fail("Malformed Niagara system fields.");
            }
            System candidate;
            candidate.Name = document["name"].asString();
            candidate.Duration = document["duration"].asFloat();
            candidate.Loop = document["loop"].asBool();
            candidate.Seed = document["seed"].asUInt();
            for (const auto& value : document["parameters"])
            {
                Parameter parameter;
                if (!value.isObject() || !value["name"].isString() || !value["type"].isInt() ||
                    !value["scope"].isInt() || !ReadVector(value["value"], parameter.Value))
                {
                    return fail("Malformed Niagara parameter.");
                }
                parameter.Name = value["name"].asString();
                parameter.Type = static_cast<ParameterType>(value["type"].asInt());
                parameter.Scope = static_cast<ParameterScope>(value["scope"].asInt());
                candidate.Parameters.push_back(std::move(parameter));
            }
            const auto readModule = [&](const Json::Value& item, Module& module) {
                if (!item.isObject() || !item["id"].isUInt64() || !item["kind"].isInt() || !item["enabled"].isBool() ||
                    !item["parameter"].isString() || !item["target"].isInt() || !item["stage"].isInt() ||
                    !item["output"].isUInt64() || !ReadVector(item["value"], module.Value) ||
                    !ReadVector(item["secondary"], module.Secondary) || !item["curve"].isArray() ||
                    item["curve"].size() > 1024)
                {
                    return fail("Malformed Niagara module.");
                }
                module.Id = item["id"].asUInt64();
                module.Kind = static_cast<ModuleKind>(item["kind"].asInt());
                module.Enabled = item["enabled"].asBool();
                module.ParameterName = item["parameter"].asString();
                module.Target = static_cast<Attribute>(item["target"].asInt());
                module.ExecutionStage = static_cast<Stage>(item["stage"].asInt());
                module.OutputPin = item["output"].asUInt64();
                for (const auto& key : item["curve"])
                {
                    CurveKey entry;
                    if (!key.isObject() || !key["time"].isNumeric() || !ReadVector(key["value"], entry.Value))
                    {
                        return fail("Malformed Niagara curve.");
                    }
                    entry.Time = key["time"].asFloat();
                    module.Curve.push_back(entry);
                }
                if (item.isMember("graph"))
                {
                    if (!item["graph"].isObject() ||
                        !MaterialGraph::Deserialize(JsonText(item["graph"]), module.Graph, diagnostic))
                    {
                        return false;
                    }
                }

                if (item.isMember("writeParameter"))
                {
                    if (!item["writeParameter"].isString())
                    {
                        return fail("Malformed lifecycle write parameter.");
                    }
                    module.WriteParameter = item["writeParameter"].asString();
                }
                return true;
            };
            if (document.isMember("modules"))
            {
                if (!document["modules"].isArray() || document["modules"].size() > MaxModules)
                {
                    return fail("Malformed system module stack.");
                }
                for (const auto& item : document["modules"])
                {
                    Module module;
                    if (!readModule(item, module))
                    {
                        return false;
                    }
                    candidate.Modules.push_back(std::move(module));
                }
            }
            for (const auto& value : document["emitters"])
            {
                Emitter emitter;
                if (!value.isObject() || !value["id"].isUInt64() || !value["name"].isString() ||
                    !value["enabled"].isBool() || !value["solo"].isBool() || !value["localSpace"].isBool() ||
                    !value["start"].isNumeric() || !value["end"].isNumeric() || !value["maxParticles"].isUInt() ||
                    !value["renderer"].isInt() || !value["backend"].isInt() || !value["modules"].isArray() ||
                    value["modules"].size() > MaxModules)
                {
                    return fail("Malformed Niagara emitter.");
                }
                emitter.Id = value["id"].asUInt64();
                emitter.Name = value["name"].asString();
                if (value.isMember("position"))
                {
                    if (!value["position"].isArray() || value["position"].size() != 2 ||
                        !value["position"][0].isNumeric() || !value["position"][1].isNumeric())
                    {
                        return fail("Malformed emitter overview position.");
                    }
                    emitter.Position = {value["position"][0].asFloat(), value["position"][1].asFloat()};
                }
                emitter.Enabled = value["enabled"].asBool();
                emitter.Solo = value["solo"].asBool();
                emitter.LocalSpace = value["localSpace"].asBool();
                emitter.Start = value["start"].asFloat();
                emitter.End = value["end"].asFloat();
                emitter.MaxParticles = value["maxParticles"].asUInt();
                emitter.Renderer = static_cast<RendererKind>(value["renderer"].asInt());
                if (value.isMember("material"))
                {
                    if (!value["material"].isString())
                    {
                        diagnostic = "Invalid Niagara emitter material reference.";
                        return false;
                    }
                    const auto text = value["material"].asString();
                    emitter.Material = ParseAssetHandle(text);
                    if (!emitter.Material && text != FormatAssetHandle(0))
                    {
                        diagnostic = "Invalid Niagara emitter material GUID.";
                        return false;
                    }
                }
                emitter.Simulation = static_cast<Backend>(value["backend"].asInt());
                for (const auto& item : value["modules"])
                {
                    Module module;
                    if (!readModule(item, module))
                    {
                        return false;
                    }
                    emitter.Modules.push_back(std::move(module));
                }
                candidate.Emitters.push_back(std::move(emitter));
            }
            if (!Validate(candidate, diagnostic))
            {
                return false;
            }
            system = std::move(candidate);
            return true;
        }
        catch (const std::exception& exception)
        {
            diagnostic = "Cannot load Niagara asset: " + std::string(exception.what());
            return false;
        }
    }
}

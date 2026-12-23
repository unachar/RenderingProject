#include "pch.h"
#include "niagaragpugraph.h"
#include "materialgraphmath.h"
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace Niagara
{
    namespace
    {
        using Kind = MaterialNodeKind;

        std::string Number(float value)
        {
            char buffer[48]{};
            const int length = snprintf(buffer, sizeof(buffer), "%.9e", static_cast<double>(value));
            if (length > 0 && length < static_cast<int>(sizeof(buffer)))
            {
                return std::string(buffer, static_cast<size_t>(length));
            }
            return "0.0";
        }

        struct Value
        {
            std::string Expression = "float4(0,0,0,0)";
            int Count = 1;
        };

        std::string RawComponent(const Value& value, int index)
        {
            return "(" + value.Expression + ")." + "xyzw"[index];
        }

        std::string Component(const Value& value, int index)
        {
            int component = 0;
            if (value.Count > 1)
            {
                component = (std::min)(index, value.Count - 1);
            }
            return RawComponent(value, component);
        }

        std::string Pack(const std::array<std::string, 4>& values)
        {
            return "float4(" + values[0] + "," + values[1] + "," + values[2] + "," + values[3] + ")";
        }

        std::string Vector(const std::array<float, 4>& value)
        {
            return "float4(" + Number(value[0]) + "," + Number(value[1]) + "," + Number(value[2]) + "," +
                   Number(value[3]) + ")";
        }

        std::string Curve(const Module& module, const std::string& fallback)
        {
            if (module.Curve.empty())
            {
                return fallback;
            }
            std::string expression = Vector(module.Curve.back().Value);
            for (size_t i = module.Curve.size() - 1; i > 0; --i)
            {
                const auto& a = module.Curve[i - 1];
                const auto& b = module.Curve[i];
                expression = "(t<=" + Number(b.Time) + "?lerp(" + Vector(a.Value) + "," + Vector(b.Value) +
                             ",saturate((t-" + Number(a.Time) + ")/" + Number(b.Time - a.Time) + ")):" + expression +
                             ")";
            }
            return "(t<=" + Number(module.Curve.front().Time) + "?" + Vector(module.Curve.front().Value) + ":" +
                   expression + ")";
        }

        // Same formulas as the material graph helpers (MG_*) and the CPU versions in materialgraphmath.h.
        constexpr const char* NoiseHelpers =
            // precise: fused multiply-adds would change the low bits that this hash keeps.
            "float NG_Hash(float3 p){precise float3 q=frac(p*0.3183099+0.1)*17.0;"
            "precise float h=q.x*q.y*q.z*(q.x+q.y+q.z);return frac(h);}\n"
            "float NG_Noise(float3 x){float3 i=floor(x);float3 f=x-i;f=f*f*(3.0-2.0*f);\n"
            "return lerp(lerp(lerp(NG_Hash(i),NG_Hash(i+float3(1,0,0)),f.x),"
            "lerp(NG_Hash(i+float3(0,1,0)),NG_Hash(i+float3(1,1,0)),f.x),f.y),"
            "lerp(lerp(NG_Hash(i+float3(0,0,1)),NG_Hash(i+float3(1,0,1)),f.x),"
            "lerp(NG_Hash(i+float3(0,1,1)),NG_Hash(i+float3(1,1,1)),f.x),f.y),f.z);}\n";
        constexpr const char* ColorHelpers =
            "float3 NG_HueShift(float3 c,float shift){float mx=max(c.r,max(c.g,c.b));float mn=min(c.r,min(c.g,c.b));"
            "float d=mx-mn;float h=0;if(d>1e-6){h=mx==c.r?(c.g-c.b)/d:(mx==c.g?2+(c.b-c.r)/d:4+(c.r-c.g)/d);h=frac(h/6);}\n"
            "float3 k=frac(frac(h+shift)+float3(1.0,2.0/3.0,1.0/3.0))*6;float3 q=saturate(abs(k-3)-1);"
            "return mx*(1+(q-1)*(mx>1e-6?d/mx:0));}\n"
            "float3 NG_BlackBody(float kelvin){float t=clamp(kelvin,1000,40000)/100;float3 c;\n"
            "if(t<=66)c=float3(255,99.4708025861*log(t)-161.1195681661,"
            "t<=19?0:138.5177312231*log(max(t-10,1e-5))-305.0447927307);\n"
            "else c=float3(329.698727446*pow(t-60,-0.1332047592),288.1221695283*pow(t-60,-0.0755148492),255);\n"
            "c=saturate(c/255);return lerp(pow((c+0.055)/1.055,2.4),c/12.92,step(c,0.04045));}\n";
        constexpr const char* RotateHelper =
            "float3 NG_RotateAboutAxis(float3 axis,float turns,float3 pivot,float3 position){"
            "float q=dot(axis,axis);axis=q>1e-16?axis*rsqrt(q):float3(0,0,1);float3 d=position-pivot;"
            "float3 u=d-axis*dot(axis,d);float s,c;sincos(turns*6.283185307,s,c);return u*(c-1)+cross(axis,u)*s;}\n";

        class Generator
        {
          public:
            Generator(const Module& module, const System& system) : m_Module(module), m_System(system) {}

            bool Generate(std::string& hlsl, std::string& diagnostic)
            {
                std::string graphError;
                if (m_Module.Graph.Nodes.size() > 128 || m_Module.Graph.Links.size() > 512 ||
                    !m_Module.Graph.Validate(graphError))
                {
                    diagnostic = "GPU custom graph is invalid: " + graphError;
                    return false;
                }
                const auto* output = m_Module.Graph.FindPinNode(m_Module.OutputPin);
                if (!output || !output->OwnsOutput(m_Module.OutputPin))
                {
                    diagnostic = "GPU custom graph needs an output pin.";
                    return false;
                }
                int expected = 1;
                if (m_Module.Target == Attribute::Position || m_Module.Target == Attribute::Velocity)
                {
                    expected = 3;
                }
                else if (m_Module.Target == Attribute::Color)
                {
                    expected = 4;
                }
                if (static_cast<int>(m_Module.Graph.PinOutputType(m_Module.OutputPin)) != expected)
                {
                    diagnostic = "GPU custom graph output type does not match its particle attribute.";
                    return false;
                }
                if (m_Module.Target == Attribute::Lifetime && m_Module.ExecutionStage != Stage::ParticleSpawn)
                {
                    diagnostic = "GPU custom graph may write lifetime only during Particle Spawn.";
                    return false;
                }
                const Value result = Pin(m_Module.OutputPin, 0);
                if (!m_Error.empty())
                {
                    diagnostic = m_Error;
                    return false;
                }
                const auto value = result.Expression;
                // CPU ApplyGraph removes particles if a graph produces non-finite values.
                m_Code += "if(!all(isfinite(" + value + "))){p.VelocityLifetime.w=0;}else{";
                switch (m_Module.Target)
                {
                    case Attribute::Position:
                        m_Code += "p.PositionAge.xyz=(" + value + ").xyz;";
                        break;
                    case Attribute::Velocity:
                        m_Code += "p.VelocityLifetime.xyz=(" + value + ").xyz;";
                        break;
                    case Attribute::Color:
                        m_Code += "p.Color=" + value + ";";
                        break;
                    case Attribute::Size:
                        m_Code += "p.SizeInitialSeed.x=max(0,(" + value + ").x);";
                        break;
                    case Attribute::CustomX:
                        m_Code += "p.Custom.x=(" + value + ").x;";
                        break;
                    case Attribute::CustomY:
                        m_Code += "p.Custom.y=(" + value + ").x;";
                        break;
                    case Attribute::Rotation:
                        m_Code += "p.Custom.z=(" + value + ").x;";
                        break;
                    case Attribute::Lifetime:
                        m_Code += "p.VelocityLifetime.w=max(1.0/60.0,(" + value + ").x);";
                        break;
                    default:
                        diagnostic = "Unknown GPU custom graph output attribute.";
                        return false;
                }
                m_Code += "}\n";
                hlsl = "{\n" + m_Code + "}\n";
                diagnostic.clear();
                return true;
            }

          private:
            Value Literal(const std::array<float, 4>& input, int count)
            {
                std::array<std::string, 4> values;
                for (size_t index = 0; index < 4; ++index)
                {
                    if (!std::isfinite(input[index]))
                    {
                        m_Error = "GPU custom graph contains a non-finite constant.";
                        return {};
                    }
                    values[index] = Number(input[index]);
                }
                return {Pack(values), count};
            }

            Value Pin(uint64_t pin, size_t depth)
            {
                const auto* node = m_Module.Graph.FindPinNode(pin);
                if (!node || !node->OwnsOutput(pin) || depth > 128)
                {
                    m_Error = "GPU custom graph contains an invalid output or exceeds the depth limit.";
                    return {};
                }
                Value result = Node(*node, depth + 1);
                const int component = m_Module.Graph.OutputComponent(pin);
                if (component >= 0)
                {
                    result = {"float4(" + RawComponent(result, component) + ",0,0,0)", 1};
                }
                return result;
            }

            Value Input(const MaterialGraphNode& node, size_t index, size_t depth)
            {
                if (index >= node.InputPins.size())
                {
                    return {};
                }
                if (const auto* link = m_Module.Graph.InputLink(node.InputPins[index]))
                {
                    return Pin(link->SourcePin, depth);
                }
                const auto special = MaterialGraphMath::DefaultInput(node.Kind, index);
                if (special == MaterialGraphMath::SpecialInput::Time)
                {
                    return {"float4(Time,0,0,0)", 1};
                }
                if (special == MaterialGraphMath::SpecialInput::WorldPosition)
                {
                    return {"float4(p.PositionAge.xyz,0)", 3};
                }
                const auto& definition = MaterialGraph::Definition(node.Kind);
                if (index >= definition.Inputs.size())
                {
                    m_Error = "GPU custom graph has an invalid input layout.";
                    return {};
                }
                return Literal(MaterialGraph::UnconnectedInputValue(node, index),
                               (std::max)(1, static_cast<int>(definition.Inputs[index].Type)));
            }

            Value Parameter(const MaterialGraphNode& node, int count)
            {
                const auto scalar = [](const std::string& expression) {
                    return Value{"float4(" + expression + ",0,0,0)", 1};
                };
                if (node.Name == "Particles.Position")
                {
                    return {"float4(p.PositionAge.xyz,0)", 3};
                }
                if (node.Name == "Particles.Velocity")
                {
                    return {"float4(p.VelocityLifetime.xyz,0)", 3};
                }
                if (node.Name == "Particles.Color")
                {
                    return {"p.Color", 4};
                }
                if (node.Name == "Particles.Age")
                {
                    return scalar("p.PositionAge.w");
                }
                if (node.Name == "Particles.NormalizedAge")
                {
                    // CPU exposes the unclamped ratio to graph parameters.
                    return scalar("p.PositionAge.w/p.VelocityLifetime.w");
                }
                if (node.Name == "Particles.Size")
                {
                    return scalar("p.SizeInitialSeed.x");
                }
                if (node.Name == "Particles.Lifetime")
                {
                    return scalar("p.VelocityLifetime.w");
                }
                if (node.Name == "Particles.Rotation")
                {
                    return scalar("p.Custom.z");
                }
                if (node.Name == "Particles.CustomX")
                {
                    return scalar("p.Custom.x");
                }
                if (node.Name == "Particles.CustomY")
                {
                    return scalar("p.Custom.y");
                }
                if (node.Name == "System.Time")
                {
                    return scalar("Time");
                }
                for (size_t index = 0; index < m_System.Parameters.size(); ++index)
                {
                    if (m_System.Parameters[index].Name != node.Name)
                    {
                        continue;
                    }
                    // Values are uploaded every simulation step. Keeping only the stable
                    // parameter index in the source avoids recompiling animated uniforms.
                    const std::string parameter = "NiagaraParameters[" + std::to_string(index) + "]";
                    switch (count)
                    {
                        case 1:
                            return scalar(parameter + ".x");
                        case 2:
                            return {"float4(" + parameter + ".xy,0,0)", 2};
                        case 3:
                            return {"float4(" + parameter + ".xyz,0)", 3};
                        case 4:
                            return {parameter, 4};
                        default:
                            m_Error = "GPU custom graph parameter has an invalid type: " + node.Name;
                            return {};
                    }
                }
                m_Error = "GPU custom graph parameter is undefined: " + node.Name;
                return {};
            }

            static std::string Vector3(const Value& value)
            {
                if (value.Count == 1)
                {
                    return "(" + value.Expression + ").xxx";
                }
                return value.Count == 2 ? "float3((" + value.Expression + ").xy,0)" : "(" + value.Expression + ").xyz";
            }

            // Nodes that combine whole values. Returns false for the ones handled one component at a time.
            // The formulas match EvaluateUtility in niagara.cpp.
            bool Utility(const MaterialGraphNode& node, size_t depth, Value& result)
            {
                const auto input = [&](size_t index) { return Input(node, index, depth); };
                const auto scalar = [&](size_t index) { return RawComponent(Input(node, index, depth), 0); };
                const auto single = [&](const std::string& expression) {
                    result = {"float4(" + expression + ",0,0,0)", 1};
                    return true;
                };
                const auto vector = [&](const std::string& expression) {
                    result = {"float4(" + expression + ",0)", 3};
                    return true;
                };
                const auto each = [&](const std::string& before, const std::string& after) {
                    const auto value = input(0);
                    result = {"(" + before + "(" + value.Expression + ")" + after + ")", value.Count};
                    return true;
                };
                const auto pick = [&](const Value& value, const std::vector<int>& components) {
                    std::array<std::string, 4> values{"0", "0", "0", "0"};
                    for (size_t index = 0; index < components.size(); ++index)
                    {
                        values[index] = RawComponent(value, std::clamp(components[index], 0, value.Count - 1));
                    }
                    result = {Pack(values), static_cast<int>((std::max)(components.size(), size_t(1)))};
                    return true;
                };
                switch (node.Kind)
                {
                    case Kind::AppendVector: {
                        const auto a = input(0), b = input(1);
                        std::array<std::string, 4> values{"0", "0", "0", "0"};
                        const int count = (std::min)(a.Count + b.Count, 4);
                        for (int index = 0; index < count; ++index)
                        {
                            values[index] = index < a.Count ? RawComponent(a, index) : RawComponent(b, index - a.Count);
                        }
                        result = {Pack(values), count};
                        return true;
                    }
                    case Kind::ComponentMask: {
                        std::vector<int> components;
                        for (int index = 0; index < 4; ++index)
                        {
                            if (node.Value[index] > 0.5f)
                            {
                                components.push_back(index);
                            }
                        }
                        return pick(input(0), components.empty() ? std::vector<int>{0} : components);
                    }
                    case Kind::Swizzle: {
                        std::vector<int> components;
                        for (size_t index = 0; index < 4 && node.Value[index] >= 0.0f; ++index)
                        {
                            components.push_back(static_cast<int>(node.Value[index]));
                        }
                        return pick(input(0), components.empty() ? std::vector<int>{0} : components);
                    }
                    case Kind::If: {
                        const auto a = scalar(0), b = scalar(1);
                        const std::array<Value, 3> branches{input(2), input(3), input(4)};
                        const int count = (std::max)({branches[0].Count, branches[1].Count, branches[2].Count});
                        std::array<std::string, 3> widened;
                        for (size_t branch = 0; branch < 3; ++branch)
                        {
                            std::array<std::string, 4> values{"0", "0", "0", "0"};
                            for (int index = 0; index < count; ++index)
                            {
                                values[index] = Component(branches[branch], index);
                            }
                            widened[branch] = Pack(values);
                        }
                        result = {"(" + a + ">" + b + "?" + widened[0] + ":(" + a + "==" + b + "?" + widened[1] + ":" +
                                      widened[2] + "))", count};
                        return true;
                    }
                    case Kind::StaticSwitch:
                        result = input(node.Value[0] > 0.5f ? 0 : 1);
                        return true;
                    case Kind::RemapValueRange: {
                        const std::string low = "ngLow" + std::to_string(m_Next++), range = "ngRange" + std::to_string(m_Next++);
                        const std::string lowInput = scalar(1), highInput = scalar(2), target = scalar(3), end = scalar(4);
                        m_Code += "float " + low + "=" + lowInput + ";float " + range + "=" + highInput + "-" + low + ";\n";
                        return each(target + "+(" + end + "-" + target + ")*(abs(" + range + ")>1e-8?(",
                                    "-" + low + ")/" + range + ":0)");
                    }
                    case Kind::ConstantBiasScale: {
                        const auto bias = scalar(1), scale = scalar(2);
                        return each("(", "+" + bias + ")*" + scale);
                    }
                    case Kind::Posterize: {
                        const auto steps = "max(" + scalar(1) + ",1)";
                        return each("floor(", "*" + steps + ")/" + steps);
                    }
                    case Kind::SphereMask:
                        return single("saturate((1-distance(" + Vector3(input(0)) + "," + Vector3(input(1)) + ")/max(" +
                                      scalar(2) + ",1e-5))/max(1-" + scalar(3) + ",1e-5))");
                    case Kind::RotateAboutAxis:
                        return vector("NG_RotateAboutAxis(" + Vector3(input(0)) + "," + scalar(1) + "," +
                                      Vector3(input(2)) + "," + Vector3(input(3)) + ")");
                    case Kind::Noise:
                        return single("NG_Noise(" + Vector3(input(0)) + "*" + scalar(1) + ")");
                    case Kind::PingPong:
                        return single("1-abs(2*frac(" + scalar(0) + ")-1)");
                    case Kind::LoopPhase:
                        return single("frac(" + scalar(0) + "/max(" + scalar(1) + ",1e-5)+" + scalar(2) + ")");
                    case Kind::SinePulse:
                        return single("0.5*(1-cos(6.283185307*frac(" + scalar(0) + "/max(" + scalar(1) + ",1e-5)+" +
                                      scalar(2) + ")))");
                    case Kind::SteppedTime: {
                        const auto interval = "max(" + scalar(1) + ",1e-5)";
                        return single("floor(" + scalar(0) + "/" + interval + ")*" + interval);
                    }
                    case Kind::BlackBody:
                        return vector("NG_BlackBody(" + scalar(0) + ")");
                    case Kind::HueShift:
                        return vector("NG_HueShift(" + Vector3(input(0)) + "," + scalar(1) + ")");
                    case Kind::Desaturation: {
                        const auto color = Vector3(input(0));
                        return vector("lerp(" + color + ",dot(" + color + ",float3(0.3,0.59,0.11)).xxx," + scalar(1) + ")");
                    }
                    case Kind::Luminance:
                        return single("dot(" + Vector3(input(0)) + ",float3(0.2126,0.7152,0.0722))");
                    default:
                        return false;
                }
            }

            std::string Operation(Kind kind, const std::string& x, const std::string& y, const std::string& z)
            {
                if (MaterialGraphMath::IsUnary(kind))
                {
                    if (kind == Kind::Round)
                    {
                        // std::round uses ties away from zero; HLSL round uses ties to even.
                        return "(sign(" + x + ")*floor(abs(" + x + ")+0.5))";
                    }
                    return MaterialGraphMath::UnaryHlsl(kind, x);
                }
                if (MaterialGraphMath::IsBinary(kind))
                {
                    if (kind == Kind::Fmod)
                    {
                        return "(" + y + "==0?0:fmod(" + x + "," + y + "))";
                    }
                    if (kind == Kind::Power)
                    {
                        // Matches MaterialGraphMath::Binary: undefined powers are zero.
                        return "(" + y + "==0?1:(" + x + "==0?0:(" + x + "<0?(trunc(" + y + ")==" + y + "?pow(abs(" + x +
                               ")," + y + ")*(fmod(abs(" + y + "),2)==0?1:-1):0):pow(" + x + "," + y + "))))";
                    }
                    if (kind == Kind::Arctangent2)
                    {
                        return "(" + x + "==0&&" + y + "==0?0:atan2(" + x + "," + y + "))";
                    }
                    return MaterialGraphMath::BinaryHlsl(kind, x, y);
                }
                switch (kind)
                {
                    case Kind::Add:
                        return "(" + x + "+" + y + ")";
                    case Kind::Subtract:
                        return "(" + x + "-" + y + ")";
                    case Kind::Multiply:
                        return "(" + x + "*" + y + ")";
                    case Kind::Divide:
                        return "(abs(" + y + ")>1e-8?" + x + "/" + y + ":0)";
                    case Kind::InverseLerp: {
                        const std::string denName = "ngDen" + std::to_string(m_Next++);
                        m_Code += "float " + denName + "=" + z + "-" + y + ";\n";
                        return "(abs(" + denName + ")>1e-8?(" + x + "-" + y + ")/" + denName + ":0)";
                    }
                    case Kind::Lerp:
                        return "(" + x + "+(" + y + "-" + x + ")*" + z + ")";
                    case Kind::Clamp:
                        return "min(max(" + x + "," + y + ")," + z + ")";
                    case Kind::Smoothstep: {
                        const std::string fracName = "ngSm" + std::to_string(m_Next++);
                        m_Code += "float " + fracName + "=saturate((" + z + "-" + x + ")/max(" + y + "-" + x + ",1e-8));\n";
                        return "(" + fracName + "*" + fracName + "*(3-2*" + fracName + "))";
                    }
                    default:
                        return x;
                }
            }

            Value Node(const MaterialGraphNode& node, size_t depth)
            {
                if (const auto found = m_Cache.find(node.Id); found != m_Cache.end())
                {
                    return found->second;
                }
                if (!m_Visiting.insert(node.Id).second)
                {
                    m_Error = "GPU custom graph contains a cycle.";
                    return {};
                }
                if (!SupportsGraphNode(node.Kind) || node.Kind == Kind::Output || node.Kind == Kind::Group)
                {
                    m_Error = "GPU custom graph has an unsupported numeric node: " +
                              std::string(MaterialGraph::Definition(node.Kind).Name);
                    return {};
                }
                int count = std::clamp(static_cast<int>(m_Module.Graph.ResolveOutputType(node.Id)), 1, 4);
                Value result = Literal(node.Value, count);
                if (node.Kind == Kind::ScalarParameter || node.Kind == Kind::Vector2Parameter ||
                    node.Kind == Kind::VectorParameter || node.Kind == Kind::ColorParameter)
                {
                    result = Parameter(node, count);
                }
                else if (MaterialGraphMath::IsConstantNode(node.Kind))
                {
                    std::array<std::string, 4> components;
                    for (size_t index = 0; index < 4; ++index)
                    {
                        components[index] = Number(node.Value[index]);
                        if (index < node.InputPins.size())
                        {
                            if (const auto* link = m_Module.Graph.InputLink(node.InputPins[index]))
                            {
                                components[index] = RawComponent(Pin(link->SourcePin, depth), 0);
                            }
                        }
                    }
                    result.Expression = Pack(components);
                }
                else if (node.Kind == Kind::Time)
                {
                    result.Expression = "float4(Time,0,0,0)";
                }
                else if (node.Kind == Kind::WorldPosition)
                {
                    result.Expression = "float4(p.PositionAge.xyz,0)";
                }
                else if (node.Kind == Kind::Pi)
                {
                    result.Expression = "float4(3.14159265359,0,0,0)";
                }
                else if (node.Kind == Kind::PerInstanceRandom)
                {
                    const auto name = "ngHash" + std::to_string(m_Next++);
                    m_Code += "uint " + name + "=asuint(p.SizeInitialSeed.w)^" + std::to_string(m_System.Seed) + "u;" +
                              name + "^=" + name + ">>16;" + name + "*=0x7feb352du;" + name + "^=" + name + ">>15;" +
                              name + "*=0x846ca68bu;" + name + "^=" + name + ">>16;\n";
                    result.Expression = "float4(float(" + name + ">>8)/16777216.0,0,0,0)";
                }
                else if (Utility(node, depth, result))
                {
                }
                else if (node.Kind == Kind::ReflectVector)
                {
                    const auto incident = Input(node, 0, depth);
                    const auto normal = Input(node, 1, depth);
                    const std::string iName = "ngRi" + std::to_string(m_Next++);
                    const std::string nName = "ngRn" + std::to_string(m_Next++);
                    const std::string sqName = "ngRsq" + std::to_string(m_Next++);
                    m_Code += "float3 " + iName + "=float3(" + Component(incident, 0) + "," + Component(incident, 1) +
                              "," + Component(incident, 2) + ");\n";
                    m_Code += "float3 " + nName + "=float3(" + Component(normal, 0) + "," + Component(normal, 1) + "," +
                              Component(normal, 2) + ");\n";
                    m_Code += "float " + sqName + "=dot(" + nName + "," + nName + ");\n";
                    result = {"float4((" + sqName + ">1e-8?" + iName + "-2*dot(" + iName + "," + nName + ")*" + nName +
                                  "*rcp(" + sqName + "):" + iName + "),0)",
                              3};
                }
                else
                {
                    const auto a = Input(node, 0, depth);
                    const auto b = Input(node, 1, depth);
                    const auto c = Input(node, 2, depth);
                    count = (std::max)({a.Count, b.Count, c.Count});
                    std::array<std::string, 4> components;
                    std::string sum = "0.0";
                    for (int index = 0; index < 4; ++index)
                    {
                        components[index] = Number(node.Value[index]);
                        if (index >= count)
                        {
                            continue;
                        }
                        const auto x = Component(a, index);
                        const auto y = Component(b, index);
                        components[index] = Operation(node.Kind, x, y, Component(c, index));
                        std::string term = "(" + x + "*" + x + ")";
                        if (node.Kind == Kind::Dot)
                        {
                            term = "(" + x + "*" + y + ")";
                        }
                        else if (node.Kind == Kind::Distance)
                        {
                            term = "((" + x + "-" + y + ")*(" + x + "-" + y + "))";
                        }
                        sum += "+" + term;
                    }
                    if (node.Kind == Kind::Dot || node.Kind == Kind::Length || node.Kind == Kind::Distance)
                    {
                        if (node.Kind != Kind::Dot)
                        {
                            sum = "sqrt(" + sum + ")";
                        }
                        result = {"float4(" + sum + ",0,0,0)", 1};
                    }
                    else if (node.Kind == Kind::CrossProduct)
                    {
                        result = {"float4(cross((" + a.Expression + ").xyz,(" + b.Expression + ").xyz),0)", 3};
                    }
                    else
                    {
                        if (node.Kind == Kind::Normalize)
                        {
                            // Compute reciprocal length once instead of repeating sqrt/div per component.
                            const std::string sumName = "ngLenSq" + std::to_string(m_Next++);
                            const std::string invName = "ngInvLen" + std::to_string(m_Next++);
                            m_Code += "float " + sumName + "=" + sum + ";\n";
                            m_Code += "float " + invName + "=" + sumName + ">1e-16?rsqrt(" + sumName + "):0.0;\n";
                            for (int index = 0; index < count; ++index)
                            {
                                components[index] = "(" + RawComponent(a, index) + "*" + invName + ")";
                            }
                        }
                        result = {Pack(components), count};
                    }
                }
                const std::string name = "ng" + std::to_string(m_Next++);
                m_Code += "float4 " + name + "=" + result.Expression + ";\n";
                result.Expression = name;
                m_Visiting.erase(node.Id);
                m_Cache.emplace(node.Id, result);
                return result;
            }

            const Module& m_Module;
            const System& m_System;
            std::string m_Code;
            std::string m_Error;
            std::unordered_map<uint64_t, Value> m_Cache;
            std::unordered_set<uint64_t> m_Visiting;
            unsigned int m_Next = 0;
        };
    }

    std::string GenerateGPUShader(const System& system, const Emitter& emitter, std::string& diagnostic)
    {
        std::string shader = R"(
struct Particle { float4 PositionAge; float4 VelocityLifetime; float4 Color; float4 SizeInitialSeed; float4 InitialColor; float4 Impact; float4 ImpactVelocity; float4 Custom; };
RWStructuredBuffer<Particle> Particles : register(u0);
StructuredBuffer<float4> NiagaraParameters : register(t0);
cbuffer Settings : register(b0) { uint Count; float Time; float Dt; uint FirstParticle; };
[numthreads(64,1,1)] void CS(uint3 id:SV_DispatchThreadID) {
if(id.x>=Count) return;
uint particleIndex=FirstParticle+id.x; Particle p=Particles[particleIndex]; p.PositionAge.w+=Dt;
float t=saturate(p.PositionAge.w/max(p.VelocityLifetime.w,1.0/60.0));
)";
        for (size_t moduleIndex = 0; moduleIndex < emitter.Modules.size(); ++moduleIndex)
        {
            const auto& module = emitter.Modules[moduleIndex];
            if (!module.Enabled)
            {
                continue;
            }
            const auto index = system.Parameters.size() + moduleIndex * 2;
            shader += "{float4 v=NiagaraParameters[" + std::to_string(index) + "];float4 s=NiagaraParameters[" +
                      std::to_string(index + 1) + "];";
            switch (module.Kind)
            {
                case ModuleKind::CustomGraph:
                    if (module.ExecutionStage == Stage::ParticleUpdate)
                    {
                        std::string graph;
                        if (!GenerateGPUGraph(module, system, graph, diagnostic))
                        {
                            return {};
                        }
                        shader += graph;
                    }
                    break;
                case ModuleKind::PointAttraction:
                    shader += "float3 q=v.xyz-p.PositionAge.xyz;float rSq=dot(q,q);"
                              "if(rSq>1e-10&&rSq<s.x*s.x){float r=sqrt(rSq);"
                              "p.VelocityLifetime.xyz+=q*(v.w*pow(1-r*rcp(s.x),s.y)*Dt*rcp(r));}";
                    break;
                case ModuleKind::VortexForce:
                    shader += "float3 axis=normalize(v.xyz);float3 q=p.PositionAge.xyz-s.xyz;"
                              "q-=axis*dot(q,axis);float rSq=dot(q,q);"
                              "if(rSq>1e-10&&rSq<s.w*s.w){float r=sqrt(rSq);"
                              "p.VelocityLifetime.xyz+=cross(axis,q)*(v.w*(1-r*rcp(s.w))*Dt*rcp(r));}";
                    break;
                case ModuleKind::LimitVelocity:
                    shader += "float speedSq=dot(p.VelocityLifetime.xyz,p.VelocityLifetime.xyz);"
                              "if(speedSq>v.x*v.x&&speedSq>1e-10)p.VelocityLifetime.xyz*=v.x*rsqrt(speedSq);";
                    break;
                case ModuleKind::RenderRadialWave:
                    shader += "float3 q=p.PositionAge.xyz-v.xyz;float rSq=dot(q,q);"
                              "if(rSq>1e-10&&rSq<s.w*s.w){float r=sqrt(rSq);float phase=(r*s.y-Time*s.x)*6.283185307+s.z;"
                              "p.VelocityLifetime.xyz+=q*(sin(phase)*v.w*(1-r*rcp(s.w))*Dt*rcp(r));}";
                    break;
                case ModuleKind::RenderSpeedColor:
                    shader += "float blend=saturate((length(p.VelocityLifetime.xyz)-v.w)/max(s.w-v.w,1e-5));"
                              "p.Color.rgb=p.InitialColor.rgb*lerp(v.rgb,s.rgb,blend);";
                    break;
                case ModuleKind::Gravity:
                    shader += "p.VelocityLifetime.xyz+=v.xyz*Dt;";
                    break;
                case ModuleKind::Drag:
                    shader += "p.VelocityLifetime.xyz*=exp(-v.x*Dt);";
                    break;
                case ModuleKind::WindForce:
                    shader += "float gust=1+s.x*sin(Time*s.y*6.283185307+p.SizeInitialSeed.z*0.61803399);"
                              "p.VelocityLifetime.xyz=lerp(v.xyz*gust,p.VelocityLifetime.xyz,exp(-v.w*Dt));";
                    break;
                case ModuleKind::CurlNoiseForce:
                    shader +=
                        "float phase=Time*s.y;"
                        "float3 q=p.PositionAge.xyz*s.x+phase*float3(1,1.31,0.79);"
                        "float3 wave=cos(q.yzx+q.zxy);"
                        "p.VelocityLifetime.xyz+=(wave.zxy-wave.yzx)*v.x*Dt;";
                    break;
                case ModuleKind::Noise:
                    shader +=
                        "float seed=p.SizeInitialSeed.z*0.61803399;float3 q=p.PositionAge.xyz*s.x;"
                        "p.VelocityLifetime.xyz+=sin(float3(q.y+Time+seed,q.z+Time*1.13+seed,q.x+Time*0.91+seed))*v.xyz*Dt;";
                    break;
                case ModuleKind::ColorOverLife:
                    shader += "p.Color=p.InitialColor*" + Curve(module, "lerp(v,s,t)") + ";";
                    break;
                case ModuleKind::SplineFlow:
                    shader +=
                        "float duration=max(v.w,Dt); float progress=saturate(p.PositionAge.w/duration);"
                        "float3 up=float3(0,s.w,0);"
                        "float3 pos=lerp(s.xyz,v.xyz,progress)+up*(4*progress*(1-progress));"
                        "float3 motion=progress<1?(v.xyz-s.xyz+up*(4*(1-2*progress)))/duration:0;"
                        "p.PositionAge.xyz=pos-motion*Dt; p.VelocityLifetime.xyz=motion;";
                    break;
                case ModuleKind::PulseScale:
                    shader +=
                        "float pulse=0.5-0.5*cos(6.283185307*p.PositionAge.w*v.z);"
                        "p.SizeInitialSeed.x=p.SizeInitialSeed.y*max(0,lerp(v.x,v.y,pulse));";
                    break;
                case ModuleKind::ScaleOverLife:
                    shader +=
                        "p.SizeInitialSeed.x=max(0,p.SizeInitialSeed.y*(" + Curve(module, "lerp(v,s,t)") + ").x);";
                    break;
                case ModuleKind::GroundCollision:
                    shader +=
                        "if(p.PositionAge.y<v.x){p.PositionAge.y=v.x;if(p.VelocityLifetime.y<0){"
                        "if(-p.VelocityLifetime.y>p.Impact.w){p.Impact=float4(0,1,0,-p.VelocityLifetime.y);"
                        "p.ImpactVelocity=p.VelocityLifetime;}p.VelocityLifetime.y=-p.VelocityLifetime.y*v.y;}}";
                    break;
                default:
                    break;
            }
            shader += "}\n";
        }
        shader += "p.PositionAge.xyz+=p.VelocityLifetime.xyz*Dt;\n";
        for (size_t moduleIndex = 0; moduleIndex < emitter.Modules.size(); ++moduleIndex)
        {
            const auto& module = emitter.Modules[moduleIndex];
            if (module.Enabled && module.Kind == ModuleKind::SurfaceSlide)
            {
                const auto index = system.Parameters.size() + moduleIndex * 2;
                shader += "{float4 plane=NiagaraParameters[" + std::to_string(index) +
                          "];float friction=NiagaraParameters[" + std::to_string(index + 1) + "].x;"
                          "float normalLength=length(plane.xyz);"
                          "float3 normal=plane.xyz/max(normalLength,1e-5);"
                          "float distance=dot(normal,p.PositionAge.xyz)-plane.w;"
                          "float normalSpeed=dot(normal,p.VelocityLifetime.xyz);"
                          "if(normalLength>=1e-5&&distance<=1e-5&&normalSpeed<=1e-5){p.PositionAge.xyz-=normal*distance;"
                          "if(-normalSpeed>p.Impact.w){p.Impact=float4(normal,-normalSpeed);p.ImpactVelocity=p.VelocityLifetime;}"
                          "p.VelocityLifetime.xyz=(p.VelocityLifetime.xyz-normal*normalSpeed)*exp(-friction*Dt);}}\n";
            }
            else if (module.Enabled && module.Kind == ModuleKind::GroundCollision)
            {
                const auto index = system.Parameters.size() + moduleIndex * 2;
                shader += "{float4 collision=NiagaraParameters[" + std::to_string(index) +
                          "];"
                          "if(p.PositionAge.y<collision.x){p.PositionAge.y=collision.x;"
                          "if(p.VelocityLifetime.y<0){if(-p.VelocityLifetime.y>p.Impact.w){"
                          "p.Impact=float4(0,1,0,-p.VelocityLifetime.y);p.ImpactVelocity=p.VelocityLifetime;}"
                          "p.VelocityLifetime.y=-p.VelocityLifetime.y*collision.y;}}}\n";
            }
        }
        shader += "Particles[particleIndex]=p;}";
        std::string helpers;
        if (shader.find("NG_Noise(") != std::string::npos)
        {
            helpers += NoiseHelpers;
        }
        if (shader.find("NG_HueShift(") != std::string::npos || shader.find("NG_BlackBody(") != std::string::npos)
        {
            helpers += ColorHelpers;
        }
        if (shader.find("NG_RotateAboutAxis(") != std::string::npos)
        {
            helpers += RotateHelper;
        }
        return helpers + shader;
    }

    bool GenerateGPUGraph(const Module& module, const System& system, std::string& hlsl, std::string& diagnostic)
    {
        Generator generator(module, system);
        return generator.Generate(hlsl, diagnostic);
    }
}

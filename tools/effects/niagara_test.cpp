// Niagara modules and graph nodes: behaviour on the CPU, and the same system on the CPU and the GPU backend.
#include "pch.h"
#include "check.h"
#include "niagara.h"
#include "vulkanbackend.h"
#include "../assets/materialgraphmath.h"
#include <cmath>
#include <unistd.h>

using namespace Niagara;
using Kind = MaterialNodeKind;

namespace
{
    float Length(const XMFLOAT3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

    // One emitter that spawns `count` particles on the first step.
    System Burst(uint32_t count, std::vector<Module> modules)
    {
        System system;
        Emitter emitter;
        emitter.Id = 1;
        emitter.Modules.push_back(MakeModule(ModuleKind::Burst));
        emitter.Modules.back().Value = {float(count), 0, 0, 0};
        for (auto& module : modules)
        {
            emitter.Modules.push_back(std::move(module));
        }
        for (size_t i = 0; i < emitter.Modules.size(); ++i)
        {
            emitter.Modules[i].Id = i + 2;
        }
        system.Emitters.push_back(std::move(emitter));
        return system;
    }

    Module Make(ModuleKind kind, std::array<float, 4> value, std::array<float, 4> secondary = {})
    {
        auto module = MakeModule(kind);
        module.Value = value;
        module.Secondary = secondary;
        return module;
    }

    Module Initialize(float lifetime = 10, float radius = 0)
    {
        return Make(ModuleKind::Initialize, {1, 0.5f, 0.25f, 1}, {lifetime, 0.2f, radius, 0});
    }

    std::vector<Particle> Simulate(const System& system, int steps)
    {
        std::string error;
        if (!Check(Validate(system, error), "valid system: " + error))
        {
            return {};
        }
        Runtime runtime;
        runtime.Reset(system);
        for (int i = 0; i < steps; ++i)
        {
            runtime.Advance(1.0f / 60.0f + 1e-5f);
        }
        Check(!runtime.Failed(), "simulation: " + runtime.Diagnostic());
        return runtime.Particles();
    }

    void ExpectInvalid(Module module, const std::string& part)
    {
        std::string error;
        const bool valid = Validate(Burst(1, {std::move(module)}), error);
        Check(!valid && error.find(part) != std::string::npos, "rejected with \"" + part + "\", got: " + error);
    }

    void Shapes()
    {
        const auto spawn = [](SpawnShape shape, float radius, float size, float arc, bool surface, float speed = 0) {
            return Simulate(Burst(4000, {Initialize(), Make(ModuleKind::ShapeLocation, {radius, size, arc, 0},
                                                            {float(shape), surface ? 1.0f : 0.0f, speed, 0})}),
                            1);
        };
        for (const bool surface : {false, true})
        {
            const std::string kind = surface ? " surface" : " volume";
            float smallest = 1e9f, largest = 0, lowest = 1e9f;
            for (const auto& p : spawn(SpawnShape::Sphere, 2, 0, 360, surface))
            {
                smallest = (std::min)(smallest, Length(p.Position));
                largest = (std::max)(largest, Length(p.Position));
            }
            Check(largest < 2.001f && largest > 1.95f && (surface ? smallest > 1.999f : smallest < 0.5f), "sphere" + kind);
            for (const auto& p : spawn(SpawnShape::Hemisphere, 2, 0, 360, surface))
            {
                lowest = (std::min)(lowest, p.Position.y);
            }
            Check(lowest >= 0 && lowest < 0.05f, "hemisphere" + kind);
            bool inside = true;
            float top = 0;
            for (const auto& p : spawn(SpawnShape::Cylinder, 1, 4, 360, surface))
            {
                const float r = std::hypot(p.Position.x, p.Position.z);
                inside &= r < 1.001f && std::abs(p.Position.y) <= 2.001f && (!surface || r > 0.999f);
                top = (std::max)(top, p.Position.y);
            }
            Check(inside && top > 1.95f, "cylinder" + kind);
            inside = true;
            for (const auto& p : spawn(SpawnShape::Cone, 1, 2, 360, surface))
            {
                const float r = std::hypot(p.Position.x, p.Position.z), limit = p.Position.y * 0.5f;
                inside &= p.Position.y >= 0 && p.Position.y <= 2.001f && r <= limit + 0.001f && (!surface || r > limit - 0.001f);
            }
            Check(inside, "cone" + kind);
            inside = true;
            double outer = 0, count = 0;
            for (const auto& p : spawn(SpawnShape::Torus, 2, 1, 360, surface))
            {
                const float r = std::hypot(p.Position.x, p.Position.z), tube = std::hypot(r - 2, p.Position.y);
                inside &= tube <= 1.001f && (!surface || tube > 0.999f);
                outer += r > 2, ++count;
            }
            // The outer half of a torus with R=2, r=1 holds 60.6% of the volume and 65.9% of the surface.
            const double expected = surface ? 0.5 + 1.0 / (2 * XM_PI) : 0.5 + 1.0 / (3 * XM_PI);
            Check(inside && std::abs(outer / count - expected) < 0.03, "torus" + kind + " " + std::to_string(outer / count));
            inside = true;
            for (const auto& p : spawn(SpawnShape::Disc, 3, 1, 90, surface))
            {
                const float r = std::hypot(p.Position.x, p.Position.z);
                inside &= p.Position.y == 0 && r < 3.001f && r > (surface ? 2.999f : 1.999f) && p.Position.x > -0.001f &&
                          p.Position.z > -0.001f;
            }
            Check(inside, "quarter disc" + kind);
        }
        // Outward speed follows the surface normal.
        bool outward = true;
        for (const auto& p : spawn(SpawnShape::Sphere, 1, 0, 360, true, 3))
        {
            const float along = (p.Position.x * p.Velocity.x + p.Position.y * p.Velocity.y + p.Position.z * p.Velocity.z) /
                                (Length(p.Position) * Length(p.Velocity));
            outward &= along > 0.999f && std::abs(Length(p.Velocity) - 3) < 0.001f;
        }
        Check(outward, "outward speed");
        ExpectInvalid(Make(ModuleKind::ShapeLocation, {-1, 0, 360, 0}), "Shape Location");
        ExpectInvalid(Make(ModuleKind::ShapeLocation, {1, 0, 400, 0}), "Shape Location");
        ExpectInvalid(Make(ModuleKind::ShapeLocation, {1, 0, 360, 0}, {17, 0, 0, 0}), "Shape Location");
    }

    void RotationWindAndStretch()
    {
        for (const auto& p : Simulate(Burst(50, {Initialize(), Make(ModuleKind::SpriteRotation, {10, 20, 60, 60})}), 60))
        {
            Check(p.Rotation > 69.9f && p.Rotation < 80.1f, "one second at 60 degrees/s: " + std::to_string(p.Rotation));
        }
        // Wind accelerates particles towards its own velocity, never past it.
        const auto wind = Simulate(Burst(1, {Initialize(), Make(ModuleKind::WindForce, {4, 0, -2, 2})}), 60);
        const float expected = 4 * (1 - std::exp(-2.0f));
        Check(wind.size() == 1 && std::abs(wind[0].Velocity.x - expected) < 0.01f &&
                  std::abs(wind[0].Velocity.z + expected / 2) < 0.01f, "wind response");
        ExpectInvalid(Make(ModuleKind::WindForce, {1, 0, 0, -1}), "Wind Force");
        const auto fast = Make(ModuleKind::Velocity, {0, 10, 0, 0});
        const auto stretch = Simulate(Burst(1, {Initialize(), fast, Make(ModuleKind::VelocityStretch, {0.2f, 4, 2, 0})}), 1);
        Check(stretch.size() == 1 && std::abs(stretch[0].Stretch - 2.6f) < 1e-4f, "stretch above the minimum speed");
        const auto capped = Simulate(Burst(1, {Initialize(), fast, Make(ModuleKind::VelocityStretch, {5, 3, 0, 0})}), 1);
        Check(capped.size() == 1 && capped[0].Stretch == 3, "stretch limit");
        ExpectInvalid(Make(ModuleKind::VelocityStretch, {1, 0.5f, 0, 0}), "Velocity Stretch");
    }

    void KillVolumes()
    {
        const auto remaining = [](KillMode mode, std::array<float, 3> size) {
            return Simulate(Burst(3000, {Initialize(10, 2), Make(ModuleKind::KillVolume, {},
                                                                 {size[0], size[1], size[2], float(mode)})}), 1);
        };
        const auto all = [](const std::vector<Particle>& particles, const auto& keep) {
            return !particles.empty() && particles.size() < 3000 && std::all_of(particles.begin(), particles.end(), keep);
        };
        const auto box = [](const Particle& p) {
            return std::abs(p.Position.x) <= 1 && std::abs(p.Position.y) <= 0.5f && std::abs(p.Position.z) <= 1;
        };
        Check(all(remaining(KillMode::OutsideBox, {1, 0.5f, 1}), box), "outside box");
        Check(all(remaining(KillMode::InsideBox, {1, 0.5f, 1}), [&](const auto& p) { return !box(p); }), "inside box");
        Check(all(remaining(KillMode::OutsideSphere, {1, 0, 0}), [](const auto& p) { return Length(p.Position) <= 1.001f; }), "outside sphere");
        Check(all(remaining(KillMode::InsideSphere, {1, 0, 0}), [](const auto& p) { return Length(p.Position) >= 0.999f; }), "inside sphere");
        Check(all(remaining(KillMode::BehindPlane, {0, 1, 0}), [](const auto& p) { return p.Position.y >= 0; }), "plane");
        ExpectInvalid(Make(ModuleKind::KillVolume, {}, {0, 0, 0, float(KillMode::BehindPlane)}), "Kill Volume");
        ExpectInvalid(Make(ModuleKind::KillVolume, {}, {1, 1, 1, 9}), "Kill Volume");

        // Leaving the volume is a death, so Death Event Spawn runs in the same step.
        auto system = Burst(5, {Initialize(10, 2), Make(ModuleKind::KillVolume, {}, {50, 50, 50, float(KillMode::InsideBox)}),
                                Make(ModuleKind::DeathEventSpawn, {3, 0, 0, 0}, {1, 0, 0, 0})});
        system.Emitters[0].Modules.back().Id = 90;
        Emitter target;
        target.Id = 50;
        target.Modules.push_back(Initialize(5));
        target.Modules.back().Id = 91;
        system.Emitters.push_back(target);
        const auto spawned = Simulate(system, 1);
        Check(spawned.size() == 15 && spawned[0].EmitterId == 50, "kill triggers death events");
    }

    // ---- CPU and GPU agreement
    bool Near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * (1 + std::abs(a)); }

    void Compare(System system, int steps, const std::string& name, float tolerance = 2e-4f)
    {
        const auto cpu = Simulate(system, steps);
        for (auto& emitter : system.Emitters)
        {
            emitter.Simulation = Backend::GPU;
        }
        const auto gpu = Simulate(system, steps);
        if (!Check(!cpu.empty() && cpu.size() == gpu.size(), name + ": particle count " + std::to_string(cpu.size()) + " / " +
                                                                 std::to_string(gpu.size())))
        {
            return;
        }
        for (size_t i = 0; i < cpu.size(); ++i)
        {
            const float a[] = {cpu[i].Position.x, cpu[i].Position.y, cpu[i].Position.z, cpu[i].Velocity.x, cpu[i].Velocity.y,
                               cpu[i].Velocity.z, cpu[i].Color.x, cpu[i].Color.y, cpu[i].Color.z, cpu[i].Color.w, cpu[i].Size,
                               cpu[i].Custom.x, cpu[i].Custom.y, cpu[i].Rotation, cpu[i].Stretch, cpu[i].Age};
            const float b[] = {gpu[i].Position.x, gpu[i].Position.y, gpu[i].Position.z, gpu[i].Velocity.x, gpu[i].Velocity.y,
                               gpu[i].Velocity.z, gpu[i].Color.x, gpu[i].Color.y, gpu[i].Color.z, gpu[i].Color.w, gpu[i].Size,
                               gpu[i].Custom.x, gpu[i].Custom.y, gpu[i].Rotation, gpu[i].Stretch, gpu[i].Age};
            for (size_t c = 0; c < std::size(a); ++c)
            {
                if (!Near(a[c], b[c], tolerance))
                {
                    Check(false, name + ": particle " + std::to_string(i) + " value " + std::to_string(c) + " CPU " +
                                     std::to_string(a[c]) + " GPU " + std::to_string(b[c]));
                    return;
                }
            }
        }
        Check(true, name);
    }

    void ModulesMatch()
    {
        const std::vector<std::pair<std::string, Module>> modules = {
            {"gravity", MakeModule(ModuleKind::Gravity)}, {"drag", MakeModule(ModuleKind::Drag)},
            {"color", MakeModule(ModuleKind::ColorOverLife)}, {"scale", MakeModule(ModuleKind::ScaleOverLife)},
            {"noise", MakeModule(ModuleKind::Noise)}, {"curl", MakeModule(ModuleKind::CurlNoiseForce)},
            {"point", MakeModule(ModuleKind::PointAttraction)}, {"vortex", MakeModule(ModuleKind::VortexForce)},
            {"limit", Make(ModuleKind::LimitVelocity, {1.5f, 0, 0, 0})}, {"wave", MakeModule(ModuleKind::RenderRadialWave)},
            {"speed color", MakeModule(ModuleKind::RenderSpeedColor)}, {"pulse", MakeModule(ModuleKind::PulseScale)},
            {"spline", MakeModule(ModuleKind::SplineFlow)}, {"slide", Make(ModuleKind::SurfaceSlide, {0.3f, 1, 0, 0}, {1, 0, 0, 0})},
            {"ground", MakeModule(ModuleKind::GroundCollision)}, {"wind", MakeModule(ModuleKind::WindForce)},
            {"rotation", MakeModule(ModuleKind::SpriteRotation)}, {"stretch", MakeModule(ModuleKind::VelocityStretch)},
            {"kill", Make(ModuleKind::KillVolume, {}, {1, 1, 1, float(KillMode::OutsideBox)})},
            {"shape", Make(ModuleKind::ShapeLocation, {1, 0.4f, 360, 0}, {float(SpawnShape::Torus), 0, 1, 0})}};
        for (const auto& [name, module] : modules)
        {
            Compare(Burst(100, {Initialize(10, 1), Make(ModuleKind::Velocity, {0.5f, 0.2f, 0, 0}, {1, 1, 1, 0}), module}), 20, name);
        }
    }

    // Every supported node, fed by particle attributes, must give the same particle on both backends.
    void NodesMatch()
    {
        int kinds = 0;
        for (int index = 0; index <= static_cast<int>(Kind::MoteStone); ++index)
        {
            const auto kind = static_cast<Kind>(index);
            const bool parameter = kind == Kind::ScalarParameter || kind == Kind::VectorParameter ||
                                   kind == Kind::ColorParameter || kind == Kind::Vector2Parameter;
            if (!SupportsGraphNode(kind) || kind == Kind::Output || kind == Kind::Group || parameter)
            {
                continue;
            }
            ++kinds;
            const auto& definition = MaterialGraph::Definition(kind);
            // Variant 0 leaves every input unconnected; 1 and 2 drive them with attributes of different widths.
            for (int variant = 0; variant < 3; ++variant)
            {
                Module module;
                module.Kind = ModuleKind::CustomGraph;
                module.Graph.AddNode(Kind::Output, 0, 0);
                const auto id = module.Graph.AddNode(kind, 0, 0);
                std::string error;
                bool connected = true;
                const auto attribute = [&](const char* name, Kind type) {
                    const auto source = module.Graph.AddNode(type, 0, 0);
                    module.Graph.FindNode(source)->Name = name;
                    return module.Graph.FindNode(source)->OutputPin;
                };
                if (kind == Kind::Swizzle)
                {
                    module.Graph.FindNode(id)->Value = variant == 1 ? std::array<float, 4>{0, 0, -1, -1} : std::array<float, 4>{2, 0, 1, -1};
                }
                if (kind == Kind::StaticSwitch)
                {
                    module.Graph.FindNode(id)->Value[0] = float(variant % 2);
                }
                const auto pins = module.Graph.FindNode(id)->InputPins;
                for (size_t pin = 0; variant && pin < pins.size() && pin < definition.Inputs.size(); ++pin)
                {
                    const bool vector = definition.Inputs[pin].Type == MaterialGraphType::Vector3 ||
                                        (definition.Inputs[pin].Type == MaterialGraphType::Numeric &&
                                         (pin == 0 || (variant == 2 && kind != Kind::AppendVector)));
                    const auto source = vector ? attribute(pin % 2 ? "Particles.Velocity" : "Particles.Position", Kind::VectorParameter)
                                               : attribute(pin % 2 ? "Particles.Size" : "Particles.CustomX", Kind::ScalarParameter);
                    connected &= module.Graph.Connect(source, pins[pin], error);
                }
                Check(connected, std::string(definition.Name) + " connects: " + error);
                // Bring the result to a particle attribute of the right width. NaN would remove the particle on both.
                auto output = module.Graph.FindNode(id)->OutputPin;
                if (!output && !module.Graph.FindNode(id)->SplitPins.empty())
                {
                    output = module.Graph.FindNode(id)->SplitPins[0];
                }
                const auto width = static_cast<int>(module.Graph.PinOutputType(output));
                if (width == 2)
                {
                    const auto append = module.Graph.AddNode(Kind::AppendVector, 0, 0);
                    const auto* node = module.Graph.FindNode(append);
                    module.Graph.Connect(output, node->InputPins[0], error);
                    module.Graph.Connect(attribute("Particles.Size", Kind::ScalarParameter), module.Graph.FindNode(append)->InputPins[1], error);
                    output = module.Graph.FindNode(append)->OutputPin;
                }
                module.OutputPin = output;
                module.Target = width == 1 ? Attribute::CustomY : width == 4 ? Attribute::Color : Attribute::Velocity;
                Module custom;
                custom.Kind = ModuleKind::CustomGraph;
                custom.ExecutionStage = Stage::ParticleSpawn;
                custom.Target = Attribute::CustomX;
                custom.Graph.AddNode(Kind::Output, 0, 0);
                const auto random = custom.Graph.AddNode(Kind::PerInstanceRandom, 0, 0);
                custom.OutputPin = custom.Graph.FindNode(random)->OutputPin;
                Compare(Burst(64, {Initialize(10, 1.5f), Make(ModuleKind::Velocity, {0.3f, 0.6f, 0.2f, 0}, {0.2f, 0.2f, 0.2f, 0}), custom, module}),
                        3, std::string(definition.Name) + " variant " + std::to_string(variant),
                        kind == Kind::Noise || kind == Kind::Tangent ? 2e-2f : 1e-3f);
            }
        }
        std::printf("%d node kinds compared\n", kinds);
    }

    void NodeValues()
    {
        // Known answers, so that both backends agreeing on a wrong value is caught.
        const auto evaluate = [](const auto& build) {
            Module module;
            module.Kind = ModuleKind::CustomGraph;
            module.ExecutionStage = Stage::ParticleSpawn;
            module.Target = Attribute::Color;
            module.Graph.AddNode(Kind::Output, 0, 0);
            const auto constant = [&](std::array<float, 4> value) {
                const auto id = module.Graph.AddNode(Kind::Constant4Vector, 0, 0);
                module.Graph.FindNode(id)->Value = value;
                return module.Graph.FindNode(id)->OutputPin;
            };
            module.OutputPin = build(module.Graph, constant);
            const auto particles = Simulate(Burst(1, {module}), 1);
            return particles.empty() ? XMFLOAT4{} : particles[0].Color;
        };
        const auto equals = [](const XMFLOAT4& a, std::array<float, 4> b) {
            return Near(a.x, b[0], 1e-5f) && Near(a.y, b[1], 1e-5f) && Near(a.z, b[2], 1e-5f) && Near(a.w, b[3], 1e-5f);
        };
        std::string error;
        Check(equals(evaluate([&](auto& graph, const auto& constant) {
            const auto id = graph.AddNode(Kind::Swizzle, 0, 0);
            graph.FindNode(id)->Value = {3, 2, 1, 0};
            graph.Connect(constant({1, 2, 3, 4}), graph.FindNode(id)->InputPins[0], error);
            return graph.FindNode(id)->OutputPin;
        }), {4, 3, 2, 1}), "swizzle wzyx");
        Check(equals(evaluate([&](auto& graph, const auto& constant) {
            const auto id = graph.AddNode(Kind::RemapValueRange, 0, 0);
            graph.Connect(constant({0, 5, 10, 20}), graph.FindNode(id)->InputPins[0], error);
            graph.FindNode(id)->PinValues = {std::nanf(""), 0, 10, 1, 3};
            return graph.FindNode(id)->OutputPin;
        }), {1, 2, 3, 5}), "remap 0..10 to 1..3");
        Check(equals(evaluate([&](auto& graph, const auto& constant) {
            const auto mask = graph.AddNode(Kind::ComponentMask, 0, 0), append = graph.AddNode(Kind::AppendVector, 0, 0);
            graph.FindNode(mask)->Value = {0, 1, 0, 1};
            const auto source = constant({1, 2, 3, 4});
            graph.Connect(source, graph.FindNode(mask)->InputPins[0], error);
            graph.Connect(graph.FindNode(mask)->OutputPin, graph.FindNode(append)->InputPins[0], error);
            graph.Connect(graph.FindNode(mask)->OutputPin, graph.FindNode(append)->InputPins[1], error);
            return graph.FindNode(append)->OutputPin;
        }), {2, 4, 2, 4}), "mask and append");
        Check(equals(evaluate([&](auto& graph, const auto& constant) {
            const auto id = graph.AddNode(Kind::If, 0, 0);
            graph.FindNode(id)->PinValues = {3, 3, 1, std::nanf(""), 2};
            graph.Connect(constant({7, 8, 9, 6}), graph.FindNode(id)->InputPins[3], error);
            return graph.FindNode(id)->OutputPin;
        }), {7, 8, 9, 6}), "if equal");
    }

    void SaveAndLoad()
    {
        auto system = Burst(3, {});
        for (const auto kind : {ModuleKind::ShapeLocation, ModuleKind::SpriteRotation, ModuleKind::WindForce,
                                ModuleKind::KillVolume, ModuleKind::VelocityStretch})
        {
            system.Emitters[0].Modules.push_back(MakeModule(kind));
            system.Emitters[0].Modules.back().Id = NextId(system);
        }
        const auto path = std::filesystem::temp_directory_path() / ("niagara_test_" + std::to_string(getpid()) + ".naiagara");
        std::string error;
        System loaded;
        Check(Save(path, system, error) && Load(path, loaded, error), "save and load: " + error);
        Check(loaded.Emitters.size() == 1 && loaded.Emitters[0].Modules.size() == system.Emitters[0].Modules.size(), "modules kept");
        for (size_t i = 0; i < loaded.Emitters[0].Modules.size(); ++i)
        {
            const auto &a = loaded.Emitters[0].Modules[i], &b = system.Emitters[0].Modules[i];
            Check(a.Kind == b.Kind && a.Value == b.Value && a.Secondary == b.Secondary, ModuleName(b.Kind));
        }
        std::filesystem::remove(path);
        for (int kind = 0; kind < static_cast<int>(ModuleKind::Count); ++kind)
        {
            const auto module = MakeModule(static_cast<ModuleKind>(kind));
            Check(Validate(Burst(1, {module}), error), std::string("default ") + ModuleName(module.Kind) + ": " + error);
        }
    }
}

int main(int argc, char** argv)
{
    EffectsTest::StartVulkan(argc > 1 ? argv[1] : "shaders");
    Shapes();
    RotationWindAndStretch();
    KillVolumes();
    SaveAndLoad();
    NodeValues();
    ModulesMatch();
    NodesMatch();
    const size_t shaders = EffectsTest::ShaderCount();
    const int errors = EffectsTest::StopVulkan();
    std::printf("%d checks, %d failed, %zu shaders, %d Vulkan validation errors\n", g_Checks, g_Failures, shaders, errors);
    return g_Failures || errors ? 1 : 0;
}

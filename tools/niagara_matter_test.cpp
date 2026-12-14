// Standalone: cl /std:c++20 /EHsc /W4 /WX tools/niagara_matter_test.cpp
#ifdef NIAGARA_MATTER_RUNTIME_TEST
// CPU integration: in a VS x64 developer command prompt, set ROOT to the repo and run in a temp directory.
// set "JSON=%ROOT%\External\RTXNS\external\donut\thirdparty\jsoncpp"
// cl /std:c++20 /EHsc /utf-8 /DNOMINMAX /DNIAGARA_MATTER_RUNTIME_TEST /I"%ROOT%\source" ^
//   /I"%ROOT%\source\rendering" /I"%ROOT%\External\ImGUI" /I"%JSON%\include" ^
//   "%ROOT%\tools\niagara_matter_test.cpp" "%ROOT%\source\effects\niagara.cpp" ^
//   "%ROOT%\source\assets\materialgraph.cpp" "%ROOT%\source\assets\materialasset.cpp" ^
//   "%JSON%\src\lib_json\json_*.cpp" && niagara_matter_test.exe
#include "pch.h"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include "../source/effects/niagaragpu.h"
#endif
#undef NDEBUG
#include "../source/effects/niagaramatter.h"
#include <cassert>
#include <limits>

#ifdef NIAGARA_MATTER_RUNTIME_TEST
namespace Niagara
{
    bool SupportsGPU(const Emitter&, std::string&) { std::abort(); }

    bool UpdateGPU(const std::vector<GPUEmitterUpdate>&, std::vector<Particle>&, float, float, std::string&)
    {
        std::abort();
    }
}

static void TestDeathEventCapacity()
{
    using namespace Niagara;
    System system;
    system.Emitters.resize(2);
    auto& source = system.Emitters[0];
    source.Id = 1;
    source.MaxParticles = 2;
    source.Modules = {MakeModule(ModuleKind::MatterSpawnRate), MakeModule(ModuleKind::Initialize),
                      MakeModule(ModuleKind::DeathEventSpawn)};
    source.Modules[0].Id = 2;
    source.Modules[0].Value[0] = 120;
    source.Modules[1].Id = 3;
    source.Modules[1].Secondary[0] = 1.0f / 60;
    source.Modules[2].Id = 4;
    source.Modules[2].Secondary[0] = 1;
    source.Modules[2].Value[0] = 2;
    auto& target = system.Emitters[1];
    target.Id = 5;
    target.MaxParticles = 3;
    target.Modules = {MakeModule(ModuleKind::SpawnRate), MakeModule(ModuleKind::Initialize)};
    target.Modules[0].Id = 6;
    target.Modules[0].Value[0] = 60;
    target.Modules[1].Id = 7;
    target.Modules[1].Secondary[0] = 2.0f / 60;

    Runtime runtime;
    runtime.Reset(system);
    runtime.SetMatterInput(MatterSpawn::FromValues(400, 0, 0, 1, 0));
    runtime.Advance(1.0f / 60);
    const auto& particles = runtime.Particles();
    // Both source particles die immediately. The target already has one particle and accepts two of four.
    assert(!runtime.Failed() && particles.size() == 3 && runtime.Dropped() == 2);
    assert(particles[0].Id == 3 && particles[1].Id == 4 && particles[2].Id == 5);

    runtime.Advance(1.0f / 60);
    // The regular spawn is blocked. Particle 3 then dies, leaving exactly one slot for the next event.
    assert(!runtime.Failed() && particles.size() == 3 && runtime.Dropped() == 6);
    assert(particles[0].Id == 4 && particles[1].Id == 5 && particles[2].Id == 8);
    assert(particles[2].EmitterId == target.Id && particles[2].Age == 0);
}

static void TestImpactAndDeathOrder()
{
    using namespace Niagara;
    constexpr float dt = 1.0f / 60;
    System system;
    system.Emitters.resize(5);
    auto& target = system.Emitters.back();
    target.Id = 1;
    auto& gravity = target.Modules.emplace_back(MakeModule(ModuleKind::Gravity));
    gravity.Id = 2;
    gravity.Value = {0, -3, 0, 0};
    uint64_t id = gravity.Id;
    for (size_t i = 0; i < 4; ++i)
    {
        auto& source = system.Emitters[i];
        source.Id = ++id;
        const auto add = [&](ModuleKind kind) -> Module& {
            auto& module = source.Modules.emplace_back(MakeModule(kind));
            module.Id = ++id;
            return module;
        };
        add(ModuleKind::Burst).Value[0] = 1;
        add(ModuleKind::Initialize).Secondary = {i % 2 == 0 ? dt : 2.0f, 0.1f, 0, 0};
        auto& velocity = add(ModuleKind::Velocity);
        velocity.Value = {float(i + 1), -2, 0, 0};
        velocity.Secondary = {};
        add(ModuleKind::GroundCollision);
        auto& impact = add(ModuleKind::ImpactSplitBurst);
        impact.Secondary = {4, 4, 0, 0};
        impact.Value = {1, 0, 0.5f, 1};
        add(ModuleKind::DeathEventSpawn).Secondary[0] = 4;
    }

    Runtime runtime;
    runtime.Reset(system);
    runtime.Advance(dt);
    const auto& particles = runtime.Particles();
    // All four hit the ground; 1 and 3 also expire. Survivors stay ahead of the deferred spawns.
    assert(!runtime.Failed() && particles.size() == 8 && runtime.Dropped() == 0);
    assert(particles[0].Id == 2 && particles[1].Id == 4);
    assert(particles[0].ImpactSpeed == 2 && particles[1].ImpactSpeed == 2);
    // Each impact inherits horizontal velocity, then any death event spawns with zero velocity.
    constexpr float speeds[] = {1, 0, 2, 3, 0, 4};
    for (size_t i = 0; i < 6; ++i)
    {
        const auto& spawned = particles[i + 2];
        assert(spawned.Id == 5 + i && spawned.EmitterId == target.Id);
        assert(spawned.Age == 0 && spawned.Velocity.x == speeds[i] && spawned.Velocity.y == 0);
    }

    runtime.Advance(dt);
    // The survivors are moving up. A stale impact would fire again.
    assert(!runtime.Failed() && particles.size() == 8 && runtime.Dropped() == 0);
    assert(particles[0].ImpactSpeed == 0 && particles[1].ImpactSpeed == 0);
    // The previously empty target must now prepare and run its update stack.
    for (size_t i = 2; i < particles.size(); ++i)
    {
        assert(particles[i].Age == dt && particles[i].Velocity.y == -3.0f * dt);
    }
}

static void TestEventWorldToLocal()
{
    using namespace Niagara;
    constexpr float dt = 1.0f / 60;
    System system;
    system.Emitters.resize(2);
    auto& source = system.Emitters.front();
    source.Id = 1;
    source.LocalSpace = false;
    uint64_t id = source.Id;
    const auto add = [&](ModuleKind kind) -> Module& {
        auto& module = source.Modules.emplace_back(MakeModule(kind));
        module.Id = ++id;
        return module;
    };
    add(ModuleKind::SpawnRate).Value[0] = 120;
    add(ModuleKind::Initialize).Secondary = {dt, 1, 0, 0};
    auto& velocity = add(ModuleKind::Velocity);
    velocity.Value = {2, -2, 0, 0};
    velocity.Secondary = {};
    add(ModuleKind::GroundCollision);
    auto& impact = add(ModuleKind::ImpactSplitBurst);
    impact.Value = {1, 1, 0.5f, 1};
    impact.Secondary = {1, 1, 0, 0};
    add(ModuleKind::DeathEventSpawn).Secondary[0] = 1;

    auto& target = system.Emitters.back();
    target.Id = ++id;
    target.LocalSpace = true;
    auto& init = target.Modules.emplace_back(MakeModule(ModuleKind::Initialize));
    init.Id = ++id;
    init.Secondary[0] = dt;

    Runtime runtime;
    runtime.Reset(system);
    const auto step = [&](float scaleX, float y) {
        runtime.SetTransform({scaleX, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, y, 0, 1});
        runtime.Advance(dt);
        assert(!runtime.Failed());
    };
    const auto check = [&](float expectedY) {
        const auto& particles = runtime.Particles();
        assert(particles.size() == 6);
        // Each world-space source emits two impacts followed by a death at the same local position.
        for (size_t i = 0; i < particles.size(); ++i)
        {
            const auto& p = particles[i];
            assert(p.EmitterId == target.Id && p.Age == 0);
            assert(std::abs(p.Position.x - 2 * dt) < 1e-5f && std::abs(p.Position.y - expectedY) < 1e-5f);
            assert(p.Velocity.x == (i % 3 == 2 ? 0 : 2) && p.Velocity.y == (i % 3 == 1 ? 2 : 0));
        }
    };
    step(2, -2);
    check(1 + dt);
    // A singular transform skips impacts but charges both death spawns. The next step must retry.
    step(0, -2);
    assert(runtime.Particles().empty() && runtime.Dropped() == 2);
    step(-2, -4);
    check(2 + dt);
    assert(runtime.Dropped() == 2);

    // The determinant is 2 * scaleX. Equality at the existing cutoff must remain valid.
    step(5e-9f, -2);
    assert(runtime.Particles().size() == 6 && runtime.Dropped() == 2);
    step(std::nextafter(5e-9f, 0.0f), -2);
    assert(runtime.Particles().empty() && runtime.Dropped() == 4);
}

static void TestDelayedBurst()
{
    using namespace Niagara;
    constexpr float dt = 1.0f / 60;
    System system;
    auto& emitter = system.Emitters.emplace_back();
    emitter.Id = 1;
    emitter.Start = 3 * dt;
    emitter.Modules = {MakeModule(ModuleKind::Burst), MakeModule(ModuleKind::Gravity)};
    emitter.Modules[0].Id = 2;
    emitter.Modules[0].Value[0] = 2;
    emitter.Modules[1].Id = 3;
    emitter.Modules[1].Value = {0, -3, 0, 0};

    Runtime runtime;
    runtime.Reset(system);
    for (int step = 1; step <= 3; ++step)
    {
        runtime.Advance(dt);
        assert(!runtime.Failed() && runtime.Particles().empty() && runtime.Time() == float(step) / 60);
    }
    runtime.Advance(dt);
    assert(!runtime.Failed() && runtime.Dropped() == 0 && runtime.Particles().size() == 2);
    for (const auto& particle : runtime.Particles())
    {
        assert(particle.Age == dt && particle.Velocity.y == -3.0f * dt);
    }
}

static void TestRuntime()
{
    using namespace Niagara;
    auto system = MakeDefaultSystem();
    auto& modules = system.Emitters.front().Modules;
    auto& matter = modules.front();
    matter = MakeModule(ModuleKind::MatterSpawnRate);
    matter.Id = 2;
    matter.Secondary = {0, 300, 400, 375};
    std::string diagnostic;
    assert(Validate(system, diagnostic));

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto path = std::filesystem::temp_directory_path() / ("niagara-matter-" + std::to_string(stamp) + ".naiagara");
    assert(!std::filesystem::exists(path));
    assert(Save(path, system, diagnostic));
    System restored;
    assert(Load(path, restored, diagnostic));
    const auto& saved = restored.Emitters.front().Modules.front();
    assert(saved.Kind == matter.Kind && saved.Secondary == matter.Secondary && saved.Value == matter.Value);
    assert(saved.ExecutionStage == Stage::EmitterUpdate);
    std::filesystem::remove(path);

    Runtime runtime;
    runtime.Reset(restored);
    auto advance = [&](int frames) {
        for (int i = 0; i < frames; ++i)
            runtime.Advance(1.0f / 60);
        assert(!runtime.Failed());
    };
    advance(10);
    assert(runtime.Particles().empty());
    runtime.SetMatterInput(MatterSpawn::FromValues(350, 0, 0, 1, 0));
    advance(10);
    assert(runtime.Particles().size() == 5);
    runtime.SetMatterInput({});
    advance(10);
    assert(runtime.Particles().size() == 5);
    runtime.SetMatterInput(MatterSpawn::Preview());
    advance(20);
    assert(runtime.Particles().size() == 20);
    matter.Secondary[2] = 300;
    assert(!Validate(system, diagnostic));
    matter.Secondary[2] = 400;
    Parameter maximum;
    maximum.Name = "MatterMax";
    maximum.Value[0] = 120;
    system.Parameters.push_back(maximum);
    matter.ParameterName = maximum.Name;
    runtime.Reset(system);
    runtime.SetMatterInput(MatterSpawn::FromValues(350, 0, 0, 1, 0));
    advance(10);
    assert(runtime.Particles().size() == 10);
    assert(runtime.SetUserFloat(maximum.Name, 0));
    advance(10);
    assert(runtime.Particles().size() == 10);
    matter.ParameterName.clear();
    auto base = MakeModule(ModuleKind::SpawnRate);
    base.Id = NextId(system);
    modules.push_back(base);
    runtime.Reset(system);
    runtime.SetMatterInput(MatterSpawn::FromValues(350, 0, 0, 1, 0));
    advance(20);
    assert(runtime.Particles().size() == 20);
    modules.front().Enabled = false;
    runtime.Reset(system);
    runtime.SetMatterInput(MatterSpawn::Preview());
    advance(20);
    assert(runtime.Particles().size() == 10);
}
#endif

int main()
{
#ifdef NIAGARA_MATTER_RUNTIME_TEST
    TestRuntime();
    TestDeathEventCapacity();
    TestImpactAndDeathOrder();
    TestEventWorldToLocal();
    TestDelayedBurst();
#endif
    using namespace Niagara::MatterSpawn;
    const auto hot = FromValues(350.0, -20.0, 0.25, 2.0, 0.5);
    const Settings temperature{0, 300, 400, 375};
    assert(Valid(60, temperature));
    assert(Rate(60, temperature, hot) == 30);
    assert(Rate(60, temperature, Preview()) == 45);
    assert(Rate(60, temperature, Input{}) == 0);
    assert(Rate(60, temperature, FromValues(250, 0, 0, 1, 0)) == 0);
    assert(Rate(60, temperature, FromValues(500, 0, 0, 1, 0)) == 60);
    assert(Rate(100, {1, -40, 0, 0}, hot) == 50);
    assert(Rate(100, {2, 0, 1, 0}, hot) == 25);
    assert(Rate(100, {3, 0, 1, 0}, hot) == 25);
    assert(Rate(100, {3, 0, 1, 0}, FromValues(350, 0, 0, 0, 0.5)) == 0);
    assert(Rate(60, temperature, FromValues(std::numeric_limits<double>::quiet_NaN(), 0, 0, 1, 0)) == 0);
    assert(!Valid(-1, temperature) && !Valid(1000001, temperature));
    assert(!Valid(60, {4, 0, 1, 0}) && !Valid(60, {0.5f, 0, 1, 0}));
    assert(!Valid(60, {0, 400, 400, 350}) && !Valid(60, {0, 400, 300, 350}));
    assert(!Valid(60, {3, 0, 1.5f, 0}) && !Valid(60, {3, 0, 1, -0.1f}));
    assert(!Valid(60, {0, 0, 1, std::numeric_limits<float>::infinity()}));
    assert(Rate(-10, temperature, hot) == 0);
    assert(Rate(60, {0, 400, 400, 350}, hot) == 0);
}

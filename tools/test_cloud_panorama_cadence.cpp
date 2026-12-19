#include "../source/rendering/cloud/cloudpanoramahistory.h"
#include <cassert>
#include <cstdio>
#include <limits>

namespace History = CloudPanoramaHistory;
using History::Update;
using History::SolarSample;

static SolarSample Sun(float degrees, float irradiance = 3.0f, std::uint32_t source = 5, bool automatic = true)
{
    const float angle = degrees * 0.01745329252f;
    return {{std::cos(angle), std::sin(angle), 0.0f}, {irradiance, irradiance, irradiance}, source, automatic, true};
}

static Update Change(SolarSample& observed, SolarSample current, bool valid = true,
                     bool clear = false, unsigned age = 0)
{
    return History::Observe(observed, current, valid, clear, age, 2);
}

int main()
{
    SolarSample observed;
    assert(Change(observed, Sun(-1.2f), false) == Update::Replace);
    assert(Change(observed, Sun(-1.2f)) == Update::Reuse);
    assert(Change(observed, Sun(-1.2f), true, false, 1) == Update::Blend);
    assert(Change(observed, Sun(-1.2f), true, true) == Update::Replace);

    for (unsigned age : {0u, 1u})
    {
        observed = Sun(-1.2f);
        assert(Change(observed, Sun(-2.7f), true, false, age) == Update::Replace);
        assert(Change(observed, Sun(-2.7f)) == Update::Reuse);
        assert(Change(observed, Sun(-2.7f), true, false, 1) == Update::Blend);
    }

    for (unsigned initialAge : {0u, 1u})
    {
        // Retain the old texture until the writer runs: reflection samples before it.
        auto beforeSun = Sun(-1.2f);
        auto age = initialAge;
        float published = 1.0f;
        for (unsigned frame = 0; frame < 8; ++frame)
        {
            assert(published == (frame == 0 ? 1.0f : 0.0f));
            const Update decision = Change(beforeSun, Sun(-2.7f), true, false, age);
            if (decision == Update::Reuse) ++age;
            else
            {
                published = decision == Update::Replace ? 0.0f : published * 0.5f;
                age = 0;
            }
        }
    }

    observed = Sun(-1.2f);
    assert(Change(observed, Sun(-1.69f)) == Update::Reuse);
    observed = Sun(-1.2f);
    assert(Change(observed, Sun(-1.71f)) == Update::Replace);

    // 3,000+ degrees of continuous movement; no cumulative resets/additional draws.
    observed = Sun(0);
    unsigned renders = 0, idle = 0, age = 0;
    for (int position = 1; position <= 24000; ++position)
    {
        const auto result = Change(observed, Sun(position * 0.15f), true, false, age);
        assert(result != Update::Replace);
        if (result == Update::Blend) { ++renders; age = 0; }
        else { ++idle; ++age; }
    }
    assert(renders == 12000 && idle == 12000);

    observed = Sun(-1.2f);
    assert(Change(observed, Sun(-1.2f, 3.1f)) == Update::Reuse);
    assert(Change(observed, Sun(-1.2f, 0.5f)) == Update::Replace);
    assert(Change(observed, Sun(-1.2f, 0.5f, 6)) == Update::Replace);
    assert(Change(observed, Sun(-1.2f, 0.5f, 6, false)) == Update::Replace);
    auto manualColor = Sun(-1.2f, 0.5f, 6, false);
    manualColor.Irradiance[2] = 0.1f;
    assert(Change(observed, manualColor) == Update::Replace);
    assert(Change(observed, Sun(-1.2f, 0.5f, UINT32_MAX, false)) == Update::Replace);

    // An unavailable render clears the host's history. The next draw cannot blend stale pixels.
    auto invalid = Sun(20);
    invalid.Direction[0] = std::numeric_limits<float>::quiet_NaN();
    invalid.Valid = false;
    observed = Sun(20);
    assert(Change(observed, invalid) == Update::Reuse);
    assert(Change(observed, Sun(20), false) == Update::Replace);
    assert(Change(observed, Sun(20)) == Update::Reuse);
    std::puts("Panorama cadence: 24000 smooth frames, both abrupt phases, source/radiance, invalid & recovery passed.");
}

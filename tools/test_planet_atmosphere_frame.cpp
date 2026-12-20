#include "../source/rendering/field/planetatmosphereframe.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    namespace P = UnifiedField::PlanetAtmosphereFrame;
    using P::Status;
    unsigned checks = 0;

    void Check(bool result, int line)
    {
        ++checks;
        if (!result)
        {
            std::fprintf(stderr, "planet_atmosphere_frame: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(result) Check((result), __LINE__)

    void Frame()
    {
        using UnifiedField::PlanetFrame::Position;
        constexpr auto k = std::int64_t{1} << 51;
        constexpr P::Shell model{6371000.0, 100000.0, 2.0};
        const Position centre{{k, -k, 9}, {0.031, -0.12, 0.07}};
        auto eye = centre;
        eye.key.z += 6371000;
        eye.metres.z += 0.01;
        P::ShaderFrame camera;
        CHECK(P::Build(model, {1}, eye, centre, 0.01, camera) == Status::Ok);
        CHECK(camera.enabled == 1u && camera.up.x == 0 && camera.up.y == 0 && camera.up.z == 1);
        CHECK(std::abs(camera.altitudeMetres - 0.01) < 1e-8);
        CHECK(camera.groundRadiusMetres == 6371000.0f && camera.thicknessMetres == 100000.0f);
        P::Mapped m;
        CHECK(P::Map(camera, 10, {0, 0, 1}, {1, 0, 1}, m) == Status::Ok);
        CHECK(m.view.y == 1.0f && m.view.x == 0 && m.view.z == 0 && !m.legacyLutCompatible);
        CHECK(std::abs(m.sun.y - std::sqrt(0.5)) < 1e-6);
        CHECK(P::Build(model, {1}, centre, centre, 0.01, camera) == Status::InvalidInput);
        CHECK(camera.up.z == 1);
        eye.key.z += 384400000;
        CHECK(P::Build(model, {1}, eye, centre, 0.01, camera) == Status::PrecisionLoss);
        CHECK(P::Build(model, {1}, eye, centre, 128, camera) == Status::Ok);

        constexpr P::ShaderFrame disabled{};
        const P::Float3 direction{0.2f, -0.2f, 1.05f}, sun{0.3f, 0.4f, -2.f};
        for (float legacyY : {-1000.f, 0.f, 2.f, 8765.5f})
        {
            CHECK(P::Map(disabled, legacyY, direction, sun, m) == Status::Ok);
            CHECK(m.legacyLutCompatible && m.legacyOrigin.y == 6360000.0f + std::fmax(legacyY, 2.0f));
            CHECK(m.view.x == direction.x && m.view.y == direction.y && m.view.z == direction.z);
            CHECK(m.sun.x == sun.x && m.sun.y == sun.y && m.sun.z == sun.z);
        }
        P::Interval untouched{1, 2, true};
        CHECK(P::Clip(disabled, direction, 10, untouched) == Status::Legacy);
        CHECK(untouched.startMetres == 1 && untouched.endMetres == 2 && untouched.groundHit);
    }

    void Clips()
    {
        P::ShaderFrame frame{{0, 1, 0}, 0.01f, 6371000.0f, 100000.0f, 2.0f, 1};
        P::Interval i;
        CHECK(P::Clip(frame, {0, -1, 0}, 10000, i) == Status::Ok);
        CHECK(i.startMetres == 0 && std::abs(i.endMetres - 0.01) < 1e-7 && i.groundHit);
        CHECK(P::Clip(frame, {0, 1, 0}, 64000, i) == Status::Ok);
        CHECK(i.startMetres == 0 && std::abs(i.endMetres - 100000) < 0.1 && !i.groundHit);
        CHECK(P::Clip(frame, {0, 7, 0}, 16500, i) == Status::Ok);
        CHECK(i.endMetres == 33000 && !i.groundHit);
        CHECK(P::Clip(frame, {1, 0, 0}, 2e6, i) == Status::Ok);
        CHECK(i.endMetres > 1.13e6 && i.endMetres < 1.14e6 && !i.groundHit);

        frame.altitudeMetres = 0;
        CHECK(P::Clip(frame, {1, 0, 0}, 2e6, i) == Status::AmbiguousLimb);
        CHECK(P::Clip(frame, {0, -1, 0}, 2e6, i) == Status::GroundBlocked);
        frame.altitudeMetres = -10;
        CHECK(P::Clip(frame, {0, 1, 0}, 2e6, i) == Status::BelowGround);

        frame.altitudeMetres = 400000;
        CHECK(P::Clip(frame, {0, -1, 0}, 1e6, i) == Status::Ok);
        CHECK(std::abs(i.startMetres - 300000) < 0.25 && std::abs(i.endMetres - 400000) < 0.25 && i.groundHit);
        CHECK(P::Clip(frame, {0, -1, 0}, 175000, i) == Status::Ok);
        CHECK(std::abs(i.startMetres - 300000) < 0.25 && i.endMetres == 350000 && !i.groundHit);
        CHECK(P::Clip(frame, {0, -1, 0}, 100000, i) == Status::Miss);
        CHECK(P::Clip(frame, {0, 1, 0}, 1e6, i) == Status::Miss);
        const float s = frame.groundRadiusMetres / (frame.groundRadiusMetres + frame.altitudeMetres);
        CHECK(P::Clip(frame, {s, -std::sqrt(1 - s * s), 0}, 1e7, i) == Status::AmbiguousLimb);
        frame.altitudeMetres = 1e10f;
        CHECK(P::Clip(frame, {0, -1, 0}, 1e11f, i) == Status::Ok && i.groundHit);
        CHECK(i.endMetres > i.startMetres && std::abs((i.endMetres - i.startMetres) - 100000) < 2048);
        CHECK(P::Clip(frame, {0.004f, -1, 0}, 1e11f, i) == Status::Miss);
        CHECK(P::Clip(frame, {0, 0, 0}, 1e9, i) == Status::InvalidInput);
        CHECK(P::Clip(frame, {0, -(std::numeric_limits<float>::max)(), 0}, 1e9, i) == Status::InvalidInput);
        CHECK(P::Clip(frame, {0, -1e-25f, 0}, 1e9, i) == Status::InvalidInput);
        frame.metresPerWorldUnit = 1e-6f;
        CHECK(P::Clip(frame, {0, -1, 0}, std::numeric_limits<float>::denorm_min(), i) == Status::PrecisionLoss);
        CHECK(P::Clip(frame, {0, -1, 0}, std::numeric_limits<float>::infinity(), i) == Status::InvalidInput);
    }
}

int main()
{
    Frame();
    Clips();
    std::printf("planet_atmosphere_frame: %u checks passed\n", checks);
}

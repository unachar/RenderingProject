#include "../source/rendering/field/fieldvolumepresets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    namespace P = UnifiedField::FieldVolumePresets;
    namespace V = UnifiedField::FieldVolumeRay;
    namespace O = VolumeOptics;
    using UnifiedField::FieldKind;
    using UnifiedField::Vec3;
    using P::ColorChannel;

    unsigned checks = 0;
    void Check(bool value, int line)
    {
        ++checks;
        if (!value)
        {
            std::fprintf(stderr, "field_volume_presets: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(condition) Check((condition), __LINE__)

    void Vacuum(P::NebulaSample s)
    {
        CHECK(s.extinction.kind == FieldKind::Extinction && s.extinction.IsValid() && s.extinction.value == 0.0);
        for (const auto& e : s.emission)
            CHECK(e.kind == FieldKind::Emission && e.IsValid() && e.value == 0.0);
    }

    void Samples()
    {
        const P::NebulaSettings setup{{9, -13, 5}, {48, 30, 34}, 23, 1.0};
        P::GlowingNebula cloud(setup), repeated(setup);
        auto revised = setup;
        revised.seed ^= 0x32fca39au;
        const P::GlowingNebula other(revised);
        Vec3 lo, hi;
        CHECK(cloud.IsValid() && cloud.Bounds(lo, hi));
        CHECK(lo.x == -39 && lo.y == -43 && lo.z == -29);
        CHECK(hi.x == 57 && hi.y == 17 && hi.z == 39);
        Vacuum(cloud.Evaluate({lo.x, -13, 5}));
        Vacuum(cloud.Evaluate({hi.x, -13, 5}));
        Vacuum(cloud.Evaluate({hi.x + 0.0001, -13, 5}));
        Vacuum(cloud.Evaluate({55, 15, 5})); // Inside the box but outside the ellipsoid.

        // A smooth edge for both physical channels, not a hard clip at the box.
        const auto innerEdge = cloud.Evaluate({hi.x - 0.001, -13, 5});
        CHECK(innerEdge.extinction.value > 0.0 && innerEdge.extinction.value < 1e-7);
        CHECK(innerEdge.emission[0].value > 0.0 && innerEdge.emission[0].value < 3e-7);

        unsigned changed = 0;
        for (int x = -7; x <= 7; ++x)
            for (int z = -6; z <= 6; ++z)
            {
                const Vec3 p{setup.centre.x + 3.5 * x, setup.centre.y + 8, setup.centre.z + 3.5 * z};
                const auto s = cloud.Evaluate(p);
                const auto again = repeated.Evaluate(p);
                CHECK(s.extinction.kind == FieldKind::Extinction && s.extinction.IsValid());
                CHECK(s.extinction.value > 0.0 && s.extinction.value <= P::NebulaPeakExtinctionPerMetre);
                CHECK(s.extinction.value == again.extinction.value);
                changed += s.extinction.value != other.Evaluate(p).extinction.value;
                for (unsigned ch = 0; ch < 3; ++ch)
                {
                    const auto e = s.emission[ch];
                    CHECK(e.kind == FieldKind::Emission && e.IsValid() && e.value == again.emission[ch].value);
                    CHECK(e.value > 0 && e.value <= s.extinction.value * P::NebulaSourceRadiance);
                }
            }
        CHECK(changed > 180);
        const auto middle = cloud.Evaluate(setup.centre);
        CHECK(middle.Optical(ColorChannel::Red).emission.value == middle.emission[0].value);
        CHECK(middle.Optical(ColorChannel::Blue).emission.value == middle.emission[2].value);
        CHECK(!middle.Optical(static_cast<ColorChannel>(255)).emission.IsValid());

        revised.emissionIntensity = P::NebulaMaxEmissionIntensity + 1.0;
        const P::GlowingNebula invalid(revised);
        CHECK(!invalid.IsValid() && !invalid.Bounds(lo, hi));
        CHECK(!invalid.Evaluate({1, 2, 3}).extinction.IsValid());
        const double nan = std::numeric_limits<double>::quiet_NaN();
        CHECK(!cloud.Evaluate({1, nan, 3}).extinction.IsValid());
        revised = setup;
        revised.halfExtentMetres.y = 0;
        const P::GlowingNebula flat(revised);
        CHECK(!flat.IsValid());
    }

    O::Result Trace(const P::GlowingNebula& nebula, Vec3 origin, ColorChannel channel, double background,
                    double farMetres = 100.0)
    {
        O::Result result;
        constexpr V::Options opts{0.7, 256, 0};
        const auto evaluation = [&](Vec3 position) { return nebula.Evaluate(position).Optical(channel); };
        CHECK(V::Integrate({origin, {0, 0, 2}}, {0, farMetres}, opts, evaluation, background, result) == V::Status::Ok);
        return result;
    }

    void Integration()
    {
        using P::GlowingNebula;
        const GlowingNebula nebula;
        P::NebulaSettings darkSettings, brighterSettings;
        darkSettings.emissionIntensity = 0;
        brighterSettings.emissionIntensity = 2;
        const GlowingNebula dark(darkSettings), brighter(brighterSettings);
        for (auto channel : {ColorChannel::Red, ColorChannel::Green, ColorChannel::Blue})
        {
            const auto vacuum = Trace(nebula, {49, 0, -50}, channel, 2.5);
            CHECK(vacuum.transmittance == 1.0 && vacuum.mediumRadiance == 0.0 && vacuum.radiance == 2.5);
            const auto onlyEmission = Trace(nebula, {0, 0, -50}, channel, 0.0);
            const auto throughNebula = Trace(nebula, {0, 0, -50}, channel, 2.5);
            CHECK(onlyEmission.transmittance > 0.0 && onlyEmission.transmittance < 0.6);
            CHECK(onlyEmission.radiance > 0.03 && onlyEmission.radiance < P::NebulaSourceRadiance);
            CHECK(std::abs(throughNebula.radiance - onlyEmission.radiance - 2.5 * onlyEmission.transmittance) < 1e-12);
            const auto absorptionOnly = Trace(dark, {0, 0, -50}, channel, 2.5);
            CHECK(absorptionOnly.transmittance == onlyEmission.transmittance && absorptionOnly.mediumRadiance == 0);
            CHECK(absorptionOnly.radiance < 1.5 && absorptionOnly.radiance > 0.0);
            const auto twice = Trace(brighter, {0, 0, -50}, channel, 0.0);
            CHECK(twice.transmittance == onlyEmission.transmittance);
            CHECK(std::abs(twice.radiance - 2.0 * onlyEmission.radiance) < 1e-12);
            // Caller cuts the march at a foreground surface. Material behind
            // that end distance must never add light in front of the surface.
            const auto foreground = Trace(nebula, {0, 0, -50}, channel, 2.5, 15.0);
            CHECK(foreground.transmittance == 1.0 && foreground.mediumRadiance == 0.0 && foreground.radiance == 2.5);
            const auto partial = Trace(nebula, {0, 0, -50}, channel, 0.0, 38.0);
            CHECK(partial.transmittance > onlyEmission.transmittance);
            CHECK(partial.mediumRadiance > 0.0 && partial.mediumRadiance < onlyEmission.mediumRadiance);

        }
        const auto red = Trace(nebula, {0, 0, -50}, ColorChannel::Red, 0.0);
        const auto blue = Trace(nebula, {0, 0, -50}, ColorChannel::Blue, 0.0);
        CHECK(std::abs(red.radiance - blue.radiance) > 0.015);
        double dim = (std::numeric_limits<double>::max)(), bright = 0, minT = 1;
        unsigned illuminated = 0;
        for (int y = -6; y <= 6; ++y)
            for (int x = -8; x <= 8; ++x)
            {
                const auto r = Trace(nebula, {x * 6.0, y * 5.5, -50}, ColorChannel::Green, 0.0);
                CHECK(r.radiance >= 0 && r.radiance <= P::NebulaSourceRadiance);
                CHECK(r.transmittance >= 0 && r.transmittance <= 1);
                dim = (std::min)(dim, r.radiance);
                bright = (std::max)(bright, r.radiance);
                minT = (std::min)(minT, r.transmittance);
                illuminated += r.radiance > 0.03;
            }
        CHECK(dim == 0 && bright > 0.2 && minT < 0.4);
        CHECK(illuminated > 45 && illuminated < 190);
        std::printf("nebula image probe: %u/221 lit, green radiance %.4f..%.4f, minimum T %.4f\n",
                    illuminated, dim, bright, minT);
    }
}

int main()
{
    Samples();
    Integration();
    std::printf("field_volume_presets: %u checks passed\n", checks);
}

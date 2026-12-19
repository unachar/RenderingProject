#include "../source/rendering/field/fieldopticaltexture.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{
    namespace T = UnifiedField::FieldOpticalTexture;
    namespace V = UnifiedField::FieldVolumeRay;
    using UnifiedField::FieldKind;
    using UnifiedField::Sample;
    using UnifiedField::Vec3;
    using T::Status;

    unsigned checks = 0;
    void Check(bool condition, int line)
    {
        ++checks;
        if (!condition)
        {
            std::fprintf(stderr, "field_optical_texture: check at line %d failed\n", line);
            std::exit(1);
        }
    }
#define CHECK(condition) Check((condition), __LINE__)

    void Half()
    {
        std::uint16_t bits = 123;
        CHECK(T::EncodePositiveHalf(0.0, bits) && bits == 0);
        CHECK(T::EncodePositiveHalf(-0.0, bits) && bits == 0);
        CHECK(T::EncodePositiveHalf(1e-90, bits) && bits == 1);
        CHECK(T::DecodePositiveHalf(bits) == 0x1p-24);
        CHECK(T::EncodePositiveHalf(0.5, bits) && bits == 0x3800);
        CHECK(T::EncodePositiveHalf(1.0 + 0x1p-11, bits) && bits == 0x3c00);
        CHECK(T::EncodePositiveHalf(1.0 + 3 * 0x1p-11, bits) && bits == 0x3c02);
        CHECK(T::EncodePositiveHalf(65504.0, bits) && bits == 0x7bff && T::DecodePositiveHalf(bits) == 65504.0);
        CHECK(!T::EncodePositiveHalf(65505.0, bits) && bits == 0x7bff);
        CHECK(!T::EncodePositiveHalf(-1.0, bits));
        CHECK(!T::EncodePositiveHalf(std::numeric_limits<double>::infinity(), bits));
        CHECK(!T::EncodePositiveHalf(std::numeric_limits<double>::quiet_NaN(), bits));
        for (unsigned x = 0; x <= 0x7bff; ++x)
            CHECK(T::EncodePositiveHalf(T::DecodePositiveHalf(static_cast<std::uint16_t>(x)), bits) && bits == x);
    }

    void Optical()
    {
        const T::Request q{{-8, -4, -2}, {8, 4, 2}, {5, 5, 5}, 17};
        const auto separated = [](Vec3 p)
        {
            T::Channels c;
            if (p.x == -4 && p.y == 0 && p.z == 0)
                c.emission[0] = Sample::EmissionCoefficient(1.0);
            if (p.x == 4 && p.y == 0 && p.z == 0)
                c.extinction = Sample::ExtinctionPerMetre(0.5);
            return c;
        };
        T::PackedTexture texture;
        CHECK(T::Build(q, separated, texture) == Status::Ok);
        CHECK(texture.Version() == 17 && texture.Bytes() == 1000 && texture.Texels().size() == 125);

        Vec3 uv;
        CHECK(texture.TextureUv(q.minimumMetres, uv) && uv.x == 0.1 && uv.y == 0.1 && uv.z == 0.1);
        CHECK(texture.TextureUv(q.maximumMetres, uv) && uv.x == 0.9 && uv.y == 0.9 && uv.z == 0.9);
        CHECK(texture.TextureUv({-4, 0, 0}, uv) && uv.x == 0.3 && uv.y == 0.5 && uv.z == 0.5);
        CHECK(!texture.TextureUv({8.01, 0, 0}, uv));
        CHECK(texture.Texels()[61].rgba[0] == 0x3c00 && texture.Texels()[61].rgba[3] == 0);
        CHECK(texture.Texels()[63].rgba[0] == 0 && texture.Texels()[63].rgba[3] == 0x3800);

        T::Channels v;
        CHECK(texture.SampleAt({-4,0,0}, v));
        CHECK(v.extinction.kind == FieldKind::Extinction && v.extinction.value == 0 &&
              v.emission[0].kind == FieldKind::Emission && v.emission[0].value == 1);
        CHECK(texture.SampleAt({-2,0,0}, v) && v.extinction.value == 0 && v.emission[0].value == 0.5);
        CHECK(texture.SampleAt({4,0,0}, v) && v.extinction.value == 0.5 && v.emission[0].value == 0);
        CHECK(texture.SampleAt({2,0,0}, v) && v.extinction.value == 0.25 && v.emission[0].value == 0);
        CHECK(texture.SampleAt({100,200,300}, v) && v.extinction.value == 0 && v.emission[0].value == 0);
        CHECK(texture.SampleAt({-8,0,0}, v) && v.extinction.value == 0 && v.emission[0].value == 0);
        const double nan = std::numeric_limits<double>::quiet_NaN();
        CHECK(!texture.SampleAt({nan, 0, 0}, v));

        // Transport through the disjoint optical channels is not a density/albedo surrogate.
        VolumeOptics::Result through{};
        CHECK(V::Integrate({{-10,0,0}, {1,0,0}}, {0,20}, {.125, 160, 0},
                           [&](Vec3 p) { T::Channels s; texture.SampleAt(p, s); return s.Optical(0); },
                           0, through) == V::Status::Ok);
        CHECK(std::abs(through.transmittance - std::exp(-2.0)) < 1e-12);
        CHECK(std::abs(through.mediumRadiance - 4) < 1e-12);
    }

    void BoundsAndBudgets()
    {
        const auto empty = [](Vec3) { return T::Channels{}; };
        T::Request r{{-1,-1,-1}, {1,1,1}, {T::MaxNodes,T::MaxNodes,T::MaxNodes}, 71};
        T::PackedTexture t;
        CHECK(T::Build(r, empty, t) == Status::Ok);
        CHECK(t.Bytes() == 2097152 && t.Version() == 71);
        auto attempts = 0u;
        ++r.nodes[0];
        CHECK(T::Build(r, [&](Vec3 p) { ++attempts; return empty(p); }, t) == Status::LimitExceeded);
        CHECK(attempts == 0 && t.Version() == 71 && t.Bytes() == 2097152);
        r.nodes = {3,3,3};
        r.revision++;
        CHECK(T::Build(r, [](Vec3) { T::Channels c; c.extinction = Sample::Density(3); return c; }, t)
              == Status::InvalidSample);
        CHECK(T::Build(r, [](Vec3) { T::Channels c; c.emission[1] = Sample::EmissionCoefficient(.1); return c; }, t)
              == Status::NonVacuumBoundary);
        CHECK(T::Build(r, [](Vec3 p) {
            T::Channels c;
            if (p.x == 0 && p.y == 0 && p.z == 0) c.emission[1] = Sample::EmissionCoefficient(80000.0);
            return c;
        }, t) == Status::NonRepresentable);
        CHECK(t.Bytes() == 2097152 && t.Version() == 71);
        r.minimumMetres.x = 1e9;
        r.maximumMetres.x = 1e9 + 1.0;
        CHECK(T::Build(r, empty, t) == Status::PrecisionLoss);
        CHECK(t.Version() == 71);

        r.minimumMetres = {-1.000000003, -1, -1};
        r.maximumMetres = {1.000000003, 1, 1};
        CHECK(T::Build(r, empty, t) == Status::Ok);
        CHECK(t.Layout().minimumMetres[0] < r.minimumMetres.x && t.Layout().maximumMetres[0] > r.maximumMetres.x);
    }

    void Nebula()
    {
        namespace A = UnifiedField::FieldVolumeAsset;
        T::PackedTexture texture;
        const A::Recipe model;
        CHECK(T::BakeNebula(model, {32, 32, 32}, 5, texture) == Status::Ok);
        CHECK(texture.Bytes() == 262144 && texture.Version() == 5);
        T::Channels v;
        CHECK(texture.SampleAt({0,0,0}, v) && v.extinction.value > 0.0 && v.emission[2].value > 0.0);
        CHECK(texture.SampleAt({48,0,0}, v) && v.extinction.value == 0 && v.emission[2].value == 0);
        CHECK(texture.SampleAt({-49,0,0}, v) && v.extinction.value == 0 && v.emission[2].value == 0);
        const UnifiedField::FieldVolumePresets::GlowingNebula direct(A::ModelSettings(model));
        VolumeOptics::Result dense, analytic;
        constexpr V::Ray ray{{0,0,-50}, {0,0,1}};
        CHECK(V::Integrate(ray, {0,100}, {.5, 200, 0},
                           [&](Vec3 p) { T::Channels s; texture.SampleAt(p,s); return s.Optical(2); },
                           0, dense) == V::Status::Ok);
        CHECK(V::Integrate(ray, {0,100}, {.5, 200, 0},
                           [&](Vec3 p) { return direct.Evaluate(p).Optical(UnifiedField::FieldVolumePresets::ColorChannel::Blue); },
                           0, analytic) == V::Status::Ok);
        CHECK(std::abs(dense.radiance - analytic.radiance) < 0.15);
        CHECK(std::abs(dense.transmittance - analytic.transmittance) < 0.03);
        std::printf("optical texture: 32³ %zu bytes, analytic vs packed ray L %.5f / %.5f, T %.5f / %.5f\n",
                    texture.Bytes(), analytic.radiance, dense.radiance, analytic.transmittance, dense.transmittance);
    }
}

int main()
{
    Half();
    Optical();
    BoundsAndBudgets();
    Nebula();
    std::printf("field_optical_texture: %u checks passed\n", checks);
}

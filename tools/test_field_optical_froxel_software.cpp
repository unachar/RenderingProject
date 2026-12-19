/*
  DXC=/path/to/dxc; VULKAN_INCLUDE=/path/to/usr/include
  FLAGS="-spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-u-shift 4 0 -T cs_6_0 -O3 -WX -Ges -I shader/hlsl"
  "$DXC" $FLAGS -E Probe tools/test_field_optical_froxel_shader.hlsl -Fo /tmp/froxel-probe.spv
  "$DXC" $FLAGS -E Preview -D UNIFIED_OPTICAL_PREVIEW_PACKED_TEST=1 shader/hlsl/UnifiedFieldOpticalFroxelPreviewCS.hlsl -Fo /tmp/froxel-preview.spv
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -I "$VULKAN_INCLUDE" -I source tools/test_field_optical_froxel_software.cpp -l:libvulkan.so.1 -o /tmp/froxel-software
  /tmp/froxel-software /tmp/froxel-probe.spv /tmp/froxel-preview.spv

  The software pipeline executes the real preview shader, substituting packed
  uint2 trilinear loads for Texture3D hardware filtering and buffer UAV writes
  for the 2D UAV. It does not run legacy FogInject or use a D3D12 device.
*/
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wreturn-type"
#endif
#define main ExistingUnifiedFieldSoftwareMain
#include "test_unified_field_software_vulkan.cpp"
#undef main
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include "rendering/field/fieldopticaltexture.h"

namespace
{
    namespace O = UnifiedField::FieldOpticalTexture;
    using UnifiedField::Sample;
    using UnifiedField::Vec3;
    Vec3 operator+(Vec3 a, Vec3 b) { return {a.x+b.x, a.y+b.y, a.z+b.z}; }
    Vec3 operator*(Vec3 a, double b) { return {a.x*b, a.y*b, a.z*b}; }
    constexpr F4 Vacuum{0, 0, 0, 1};
    using D4 = std::array<double, 4>;
    unsigned comparisons = 0;
    double maxError = 0;

    void Same(F4 gpu, const D4& cpu, const std::string& where)
    {
        for (unsigned c = 0; c < 4; ++c)
        {
            const double error = std::abs(gpu[c] - cpu[c]);
            Require(std::isfinite(gpu[c]) && error <= 4e-6 * (1.0 + std::abs(cpu[c])),
                where + ", channel " + std::to_string(c) + ", CPU " + std::to_string(cpu[c]) +
                ", GPU " + std::to_string(gpu[c]));
            if (cpu[c] == 0)
                Require(gpu[c] == 0, where + ": expected exact zero");
            maxError = (std::max)(maxError, error);
            ++comparisons;
        }
    }

    // Independent double-precision oracle, not a copy of the HLSL series or
    // compensated float running optical depth. CPU uses expm1 and multiplies T.
    void Advance(D4& out, D4 m, double distance)
    {
        const double trans = std::exp(-distance * m[3]);
        const double scale = m[3] > 0 ? -std::expm1(-distance * m[3]) / m[3] : distance;
        for (unsigned c = 0; c < 3; ++c)
            out[c] += out[3] * scale * m[c];
        out[3] *= trans;
    }

    struct Segment { F4 legacy{}, authored{}, setup{}; };
    static_assert(sizeof(Segment) == 48);
    using RaySegments = std::array<Segment, 3>;

    [[maybe_unused]] void Probe(Harness& h, VkPipeline kernel)
    {
        constexpr F4 Zero{}, Emission{1, 2, 3, 0}, Extinction{0, 0, 0, .5f};
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const auto Step = [](F4 base, F4 added, float metres, bool enabled) {
            return Segment{base, added, {metres, enabled ? 1.0f : 0.0f, 0, 0}};
        };
        const Segment blank = Step(Zero, Zero, 0, true);
        const std::array<RaySegments, 11> input{{
            {Step(Zero, Zero, 23, true), blank, blank},
            {Step(Zero, Emission, 2, true), blank, blank},
            {Step(Zero, Extinction, 4, true), blank, blank},
            {Step(Zero, Extinction, 4, true), Step(Zero, Emission, 2, true), blank},
            {Step(Zero, Emission, 2, true), Step(Zero, Extinction, 4, true), blank},
            {Step(Zero, {nan,0,0,2}, 2, false), blank, blank},
            {Step({.125f,.25f,.5f,.75f}, Emission, 2, false), blank, blank},
            {Step({.125f,.25f,.5f,.75f}, {1,2,3,.5f}, 2, true), blank, blank},
            {Step(Zero, {1,2,3,1e-7f}, .025f, true), blank, blank},
            {Step(Zero, Emission, 1, true), Step(Zero, {1,2,3,-1}, 1, true), Step(Zero, Extinction, 3, true)},
            {Step({-1,-2,0,.25f}, {2,3,0,.25f}, 2, true), blank, blank},
        }};
        Buffer segments, result;
        h.Alloc(segments, sizeof(input));
        h.Alloc(result, input.size() * sizeof(F4));
        std::memcpy(segments.data, input.data(), sizeof(input));
        h.Bind(1, segments);
        h.Bind(4, result);
        h.Dispatch({{kernel, 1}});
        for (unsigned i = 0; i < input.size(); ++i)
        {
            D4 expected{0, 0, 0, 1};
            for (const auto& s : input[i])
            {
                D4 m{};
                for (unsigned c = 0; c < 4; ++c)
                    m[c] = double(s.legacy[c]) + (s.setup[1] > 0 ? s.authored[c] : 0.0);
                if (m[3] >= 0)
                    Advance(expected, m, s.setup[0]);
            }
            if (i == 9) expected[3] += 10; // negative sigma is rejected atomically.
            Same(result.As<F4>()[i], expected, "RGB froxel segment " + std::to_string(i));
        }
        Require(result.As<F4>()[0] == Vacuum && result.As<F4>()[5] == Vacuum, "strict vacuum/disabled");
        Require(result.As<F4>()[3][0] < result.As<F4>()[4][0], "front extinction must veil rear emission");
        Require(result.As<F4>()[3][3] == result.As<F4>()[4][3], "total extinction is independent of segment order");
    }

    struct alignas(16) Uniforms
    {
        F4 eyePerspective{}, rightHalfWidth{}, upHalfHeight{}, forwardDepth{}, lower{}, upper{};
        U4 shapeEnabled{}, outputSteps{};
    };
    static_assert(sizeof(Uniforms) == 128);

    bool Clip(Vec3 a, Vec3 d, Vec3 lo, Vec3 hi, double depth, double& n, double& f)
    {
        const std::array<double,3> o{a.x,a.y,a.z}, ray{d.x,d.y,d.z}, low{lo.x,lo.y,lo.z}, high{hi.x,hi.y,hi.z};
        n = 0;
        f = depth;
        for (unsigned i = 0; i < 3; ++i)
        {
            if (ray[i] == 0)
            {
                if (o[i] <= low[i] || o[i] >= high[i])
                    return false;
                continue;
            }
            const double aTime = (low[i] - o[i]) / ray[i], bTime = (high[i] - o[i]) / ray[i];
            const auto times = std::minmax(aTime, bTime);
            n = (std::max)(n, times.first);
            f = (std::min)(f, times.second);
        }
        return f > n;
    }

    Vec3 XYZ(const F4& f) { return {f[0],f[1],f[2]}; }

    D4 Pixel(const O::PackedTexture& texture, const Uniforms& p, unsigned x, unsigned y)
    {
        D4 out{0, 0, 0, 1};
        if (!p.shapeEnabled[3] || p.outputSteps[2] == 0 || p.outputSteps[2] > 64 ||
            p.shapeEnabled[0] != texture.Layout().nodes[0] || !(p.forwardDepth[3] > 0))
            return out;
        auto origin = XYZ(p.eyePerspective), dir = XYZ(p.forwardDepth);
        const double u = (2 * (x + .5) / p.outputSteps[0] - 1) * p.rightHalfWidth[3];
        const double v = (1 - 2 * (y + .5) / p.outputSteps[1]) * p.upHalfHeight[3];
        const Vec3 offset = XYZ(p.rightHalfWidth) * u + XYZ(p.upHalfHeight) * v;
        if (p.eyePerspective[3] == 0)
            origin = origin + offset;
        else
            dir = dir + offset * p.eyePerspective[3];
        dir = dir * (1 / std::sqrt(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z));
        double low, high;
        if (!Clip(origin, dir, XYZ(p.lower), XYZ(p.upper), p.forwardDepth[3], low, high))
            return out;
        const double ds = (high - low) / p.outputSteps[2];
        for (unsigned i = 0; i < p.outputSteps[2]; ++i)
        {
            O::Channels m;
            Require(texture.SampleAt(origin + dir * (low + (i + .5) * ds), m), "CPU sampled known texture");
            Advance(out, {m.emission[0].value, m.emission[1].value, m.emission[2].value, m.extinction.value}, ds);
        }
        return out;
    }

    std::vector<F4> Image(Harness& h, VkPipeline kernel, const O::PackedTexture& texture, const Uniforms& p)
    {
        const std::size_t count = p.outputSteps[0] * p.outputSteps[1];
        Buffer uniform, optical, pixels;
        h.Alloc(uniform, sizeof(p));
        h.Alloc(optical, texture.Bytes());
        h.Alloc(pixels, (count + 17) * sizeof(F4));
        std::memcpy(uniform.data, &p, sizeof(p));
        for (std::size_t k = 0; k < texture.Texels().size(); ++k)
        {
            const auto& rgba = texture.Texels()[k].rgba;
            optical.As<std::uint32_t>()[2*k] = std::uint32_t(rgba[0]) | (std::uint32_t(rgba[1]) << 16);
            optical.As<std::uint32_t>()[2*k+1] = std::uint32_t(rgba[2]) | (std::uint32_t(rgba[3]) << 16);
        }
        h.Fill(pixels, 0xa3);
        h.Bind(0, uniform);
        h.Bind(1, optical);
        h.Bind(4, pixels);
        h.Dispatch({{kernel, static_cast<unsigned>((count + 63) / 64)}});
        for (unsigned y = 0; y < p.outputSteps[1]; ++y)
            for (unsigned x = 0; x < p.outputSteps[0]; ++x)
            {
                const auto& image = pixels.As<F4>()[y * p.outputSteps[0] + x];
                const auto ref = Pixel(texture, p, x, y);
                Same(image, ref, "preview pixel " + std::to_string(x) + "," + std::to_string(y));
                if (ref == D4{0,0,0,1})
                    Require(image == Vacuum, "preview vacuum must be exact");
            }
        for (std::size_t b = count * sizeof(F4); b < pixels.size; ++b)
            Require(pixels.As<unsigned char>()[b] == 0xa3, "preview UAV write crossed requested extent");
        return {pixels.As<F4>(), pixels.As<F4>() + count};
    }

    Uniforms Parameters(const O::PackedTexture& tex)
    {
        Uniforms p;
        p.eyePerspective = {0, 0, -8, 0};
        p.rightHalfWidth = {1, 0, 0, 3};
        p.upHalfHeight = {0, 1, 0, 3};
        p.forwardDepth = {0, 0, 1, 20};
        for (unsigned i = 0; i < 3; ++i)
        {
            p.lower[i] = tex.Layout().minimumMetres[i];
            p.upper[i] = tex.Layout().maximumMetres[i];
            p.shapeEnabled[i] = tex.Layout().nodes[i];
        }
        p.shapeEnabled[3] = 1;
        p.outputSteps = {23,17,32,0};
        return p;
    }

    [[maybe_unused]] void Render(Harness& h, VkPipeline kernel)
    {
        O::PackedTexture field;
        Require(O::Build({{-2,-2,-4},{2,2,4},{5,5,9},1}, [](Vec3 p) {
            O::Channels m;
            if (std::abs(p.x) < 2 && std::abs(p.y) < 2 && std::abs(p.z) < 4)
            {
                if (p.z == -2) m.extinction = Sample::ExtinctionPerMetre(1.25);
                if (p.z == 2) m.emission = {Sample::EmissionCoefficient(2), Sample::EmissionCoefficient(1),
                                            Sample::EmissionCoefficient(.5)};
            }
            return m;
        }, field) == O::Status::Ok, "asymmetric field built");
        auto p = Parameters(field);
        const unsigned center = (p.outputSteps[1] / 2u) * p.outputSteps[0] + p.outputSteps[0] / 2u;
        const auto forwards = Image(h, kernel, field, p);
        Require(forwards[0] == Vacuum && forwards[center][0] > 0, "visible region separating sky vacuum");
        p.eyePerspective[2] = 8;
        p.forwardDepth[2] = -1;
        const auto backwards = Image(h, kernel, field, p);
        Require(backwards[center][0] > 3 * forwards[center][0], "rotation reverses the order of extinction");
        Require(std::abs(backwards[center][3] - forwards[center][3]) <= 2e-6, "total sigma is unchanged");
        p = Parameters(field);
        p.forwardDepth[3] = 9;
        const auto occluded = Image(h, kernel, field, p);
        Require(occluded[center][0] == 0 && occluded[center][3] < .5f, "depth occludes emission but not foreground sigma");
        p = Parameters(field);
        p.eyePerspective[3] = .125f;
        const auto perspective = Image(h, kernel, field, p);
        Require(perspective != forwards, "perspective actually changes preview");
        p.shapeEnabled[3] = 0;
        const auto off = Image(h, kernel, field, p);
        Require(off[center] == Vacuum, "disable authored preview leaves vacuum");
        p = Parameters(field);
        p.shapeEnabled[0] = 4;
        const auto malformed = Image(h, kernel, field, p);
        Require(malformed[center] == Vacuum, "clip grid mismatch leaves vacuum");
        p = Parameters(field);
        p.outputSteps[2] = 65;
        const auto rejected = Image(h, kernel, field, p);
        Require(rejected[center] == Vacuum, "step budget enforced");
        O::PackedTexture nebula;
        Require(O::BakeNebula({}, {24,20,22}, 12, nebula) == O::Status::Ok, "nebula bake");
        p = Parameters(nebula);
        p.eyePerspective[2] = -90;
        p.rightHalfWidth[3] = 55;
        p.upHalfHeight[3] = 38;
        p.forwardDepth[3] = 170;
        p.outputSteps[2] = 64;
        const auto authored = Image(h, kernel, nebula, p);
        Require(authored[center][0] > .2f && authored[center][3] < .5f && authored[0] == Vacuum, "decoded real nebula rendered");
        std::printf("Centre ray front extinction %.6f vs reverse %.6f, T %.6f; nebula R %.6f T %.6f\n",
                    forwards[center][0], backwards[center][0], forwards[center][3],
                    authored[center][0], authored[center][3]);
    }
}

#ifndef UNIFIED_OPTICAL_IMAGE_FIXTURE
int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3, "Pass SPIR-V from Probe and Preview");
        Harness h;
        h.Init();
        Probe(h, h.Compile(argv[1], "Probe"));
        Render(h, h.Compile(argv[2], "Preview"));
        std::printf("Optical froxel preview: %u components, max absolute error %.9g\n", comparisons, maxError);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "field optical froxel preview: %s\n", e.what());
        return 1;
    }
}
#endif

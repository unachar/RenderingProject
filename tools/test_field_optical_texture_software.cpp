/*
Optional Vulkan 1.2 software dispatch. Reuse the existing CPU-only harness;
no atomics, descriptors, or tests are added to its original executable.

  DXC=/path/to/dxc; VULKAN_INCLUDE=/path/to/usr/include
  "$DXC" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 \
      -fvk-u-shift 4 0 -T cs_6_0 -E ProbePacked -O3 -WX -Ges -I shader/hlsl \
      tools/test_field_optical_texture_shader.hlsl -Fo /tmp/optical_texture.spv
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -I "$VULKAN_INCLUDE" -I source \
      tools/test_field_optical_texture_software.cpp -l:libvulkan.so.1 -o /tmp/optical_texture_test
  /tmp/optical_texture_test /tmp/optical_texture.spv

This executes explicit packed half sampling with the real uploaded bytes.
Shader Texture3D/linear clamp is DXC-tested separately, not exercised here.
*/
// The included fixture's main has the standard implicit return 0.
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
#include <random>

namespace
{
    namespace T = UnifiedField::FieldOpticalTexture;
    using UnifiedField::Sample;
    using UnifiedField::Vec3;
    using OpticalQuery = std::array<float, 4>;

    struct alignas(16) Parameters
    {
        std::array<float, 4> low{}, high{};
        std::array<std::uint32_t, 4> shapeCount{};
    };
    static_assert(sizeof(Parameters) == 48);

    unsigned ExercisePacked(Harness& h, VkPipeline pipeline, const T::PackedTexture& field,
                            const std::vector<OpticalQuery>& queries, double& maxErr)
    {
        const auto& layout = field.Layout();
        const Parameters params{
            {layout.minimumMetres[0], layout.minimumMetres[1], layout.minimumMetres[2], 0},
            {layout.maximumMetres[0], layout.maximumMetres[1], layout.maximumMetres[2], 0},
            {layout.nodes[0], layout.nodes[1], layout.nodes[2], static_cast<std::uint32_t>(queries.size())}};
        Buffer uniform, packed, points, output;
        h.Alloc(uniform, sizeof(params));
        h.Alloc(packed, field.Bytes());
        h.Alloc(points, queries.size() * sizeof(OpticalQuery));
        h.Alloc(output, queries.size() * sizeof(OpticalQuery));
        std::memcpy(uniform.data, &params, sizeof(params));
        std::memcpy(points.data, queries.data(), points.size);
        for (std::size_t k = 0; k < field.Texels().size(); ++k)
        {
            const auto& rgba = field.Texels()[k].rgba;
            packed.As<std::uint32_t>()[2*k] = std::uint32_t(rgba[0]) | (std::uint32_t(rgba[1]) << 16);
            packed.As<std::uint32_t>()[2*k+1] = std::uint32_t(rgba[2]) | (std::uint32_t(rgba[3]) << 16);
        }
        h.Bind(0, uniform);
        h.Bind(1, packed);
        h.Bind(2, points);
        h.Bind(4, output);
        h.Dispatch({{pipeline, static_cast<std::uint32_t>((queries.size() + 63) / 64)}});
        unsigned n = 0;
        for (std::size_t i = 0; i < queries.size(); ++i)
        {
            const auto p = queries[i];
            T::Channels expected;
            (void)field.SampleAt({p[0],p[1],p[2]}, expected);
            const std::array<double, 4> ref{
                expected.emission[0].value + p[3]*.125, expected.emission[1].value + p[3]*.25,
                expected.emission[2].value + p[3]*.5, expected.extinction.value + p[3]*.0625};
            const auto result = output.As<OpticalQuery>()[i];
            for (unsigned c = 0; c < 4; ++c)
            {
                Require(std::isfinite(result[c]) && std::abs(result[c] - ref[c]) <= 3e-6,
                        "packed optical interpolation mismatch ray " + std::to_string(i) +
                        ", channel " + std::to_string(c) + ", GPU " + std::to_string(result[c]) +
                        ", CPU " + std::to_string(ref[c]));
                if (ref[c] == 0)
                    Require(result[c] == 0, "optical vacuum or independent channel lost");
                else
                    Require(result[c] > 0, "positive half was decoded as vacuum");
                maxErr = (std::max)(maxErr, std::abs(result[c] - ref[c]));
                ++n;
            }
        }
        return n;
    }
}

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Pass the SPIR-V from test_field_optical_texture_shader.hlsl ProbePacked");
        Harness harness;
        harness.Init();
        const auto pipeline = harness.Compile(argv[1], "ProbePacked");
        T::PackedTexture known;
        Require(T::Build({{-8,-4,-2}, {8,4,2}, {5,5,5}, 12}, [](Vec3 pos) {
            T::Channels c;
            if (pos.y == 0 && pos.z == 0 && pos.x == -4)
                c.emission[0] = Sample::EmissionCoefficient(1);
            if (pos.y == 0 && pos.z == 0 && pos.x == 4)
                c.extinction = Sample::ExtinctionPerMetre(.5);
            if (pos.y == 0 && pos.z == 0 && pos.x == 0)
                c.emission[2] = Sample::EmissionCoefficient(1e-40);
            return c;
        }, known) == T::Status::Ok, "Known typed texture");
        double maxErr = 0;
        unsigned n = ExercisePacked(harness, pipeline, known, {
            {-4,0,0,0}, {4,0,0,0}, {-2,0,0,0}, {2,0,0,0}, {-8,0,0,0}, {8,0,0,0},
            {0,0,0,0}, {0,0,0,1}, {9,0,0,1}, {-8.1f,0,0,0},
            {0,std::numeric_limits<float>::quiet_NaN(),0,0}, {-4,0,0,1}, {4,0,0,1}
        }, maxErr);
        T::PackedTexture nebula;
        Require(T::BakeNebula({}, {32,32,32}, 19, nebula) == T::Status::Ok, "Baked emissive optical texture");
        std::mt19937 rng(24817);
        std::uniform_real_distribution<float> f(-1.02f, 1.02f);
        std::vector<OpticalQuery> points(768);
        for (unsigned i = 0; i < points.size(); ++i)
            points[i] = {48*f(rng), 30*f(rng), 34*f(rng), (i % 2) ? 1.0f : 0.0f};
        n += ExercisePacked(harness, pipeline, nebula, points, maxErr);
        std::printf("Packed authored optical texture: %u component checks, max absolute error %.9g (software Vulkan)\n",
                    n, maxErr);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "test_field_optical_texture_software: %s\n", e.what());
        return 1;
    }
}

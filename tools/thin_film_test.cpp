// VS x64 developer prompt, build in a scratch directory (R = repo, J = External/RTXNS/external/donut/thirdparty/jsoncpp).
// cl /EHsc /std:c++20 /utf-8 /DNOMINMAX /I%R%/source /I%R%/source/rendering /I%R%/External/ImGUI /I%J%/include %R%/tools/thin_film_test.cpp
//    %R%/source/science/optics/spectral.cpp %R%/source/assets/materialasset.cpp %R%/source/assets/materialgraph.cpp
//    %J%/src/lib_json/json_*.cpp d3d11.lib d3dcompiler.lib
// thin_film_test.exe %R%/tools/thin_film_test.hlsl
#include "assets/materialgraph.h"
#include "science/optics/spectral.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using Microsoft::WRL::ComPtr;

static void Check(bool valid, int line, const std::string& error = {})
{
    if (!valid)
    {
        std::fprintf(stderr, "Failure on line %d: %s\n", line, error.c_str());
        std::exit(1);
    }
}
#define REQUIRE(expr) Check((expr), __LINE__, #expr)

static void MaterialRoundTrip()
{
    const auto file = std::filesystem::temp_directory_path() / ("ThinFilmTest_" + std::to_string(GetCurrentProcessId()));
    std::string error;
    MaterialAssetData input, read;
    for (unsigned model = 0; model < 8; ++model)
    {
        input.ShadingModel = model;
        input.ShadingStrength = 13.0f / 31.0f;
        Check(MaterialSerializer::Save(file, input, error), __LINE__, error);
        Check(MaterialSerializer::Load(file, read, error), __LINE__, error);
        REQUIRE(input == read);
        MaterialGraph graph = MaterialGraph::FromMaterial(input), loaded;
        REQUIRE(graph.Settings.ShadingModel == static_cast<int>(model));
        Check(graph.Save(file, error), __LINE__, error);
        Check(MaterialGraph::Load(file, loaded, error), __LINE__, error);
        REQUIRE(loaded.Settings.ShadingModel == static_cast<int>(model));
    }
    std::filesystem::remove(file);
    input.ShadingModel = 8;
    REQUIRE(MaterialGraph::FromMaterial(input).Settings.ShadingModel == 0);
    REQUIRE(!MaterialSerializer::Validate(input, error));
    input.ShadingModel = 6;
    input.ShadingStrength = std::numeric_limits<float>::infinity();
    REQUIRE(!MaterialSerializer::Validate(input, error));
}

static double Reference(unsigned channel, double cosine, unsigned x)
{
    const double base[] = {0.04, 0.25, 0.81}, wavelength[] = {610.0, 550.0, 460.0};
    if ((x & 31) == 0)
        return base[channel];
    const double root = std::sqrt(base[channel]), substrate = (1.0 + root) / (1.0 - root);
    const auto r = Science::Spectral::ThinFilmReflectanceAtAngle(wavelength[channel], 1.0, x < 32 ? 1.33 : 2.0,
                                                                 (x & 31) * 25, {substrate, 0.0}, std::acos(cosine));
    return 0.5 * (r.S + r.P);
}

int wmain(int argc, wchar_t** argv)
{
    REQUIRE(argc == 2);
    MaterialRoundTrip();
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                        &device, nullptr, &context)));
    ComPtr<ID3DBlob> code, errors;
    const HRESULT compile = D3DCompileFromFile(argv[1], nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_5_0",
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, 0, &code, &errors);
    if (errors)
        std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
    REQUIRE(SUCCEEDED(compile));
    ComPtr<ID3D11ComputeShader> shader;
    REQUIRE(SUCCEEDED(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)));
    context->CSSetShader(shader.Get(), nullptr, 0);
    constexpr UINT bytes = 64 * 8 * 2 * 4 * sizeof(float);
    D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                           D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4 * sizeof(float)};
    D3D11_BUFFER_DESC cpu{bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    ComPtr<ID3D11Buffer> output, staging;
    REQUIRE(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &output)));
    REQUIRE(SUCCEEDED(device->CreateBuffer(&cpu, nullptr, &staging)));
    ComPtr<ID3D11UnorderedAccessView> view;
    REQUIRE(SUCCEEDED(device->CreateUnorderedAccessView(output.Get(), nullptr, &view)));
    context->CSSetUnorderedAccessViews(0, 1, view.GetAddressOf(), nullptr);
    context->Dispatch(1, 8, 1);
    context->CopyResource(staging.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)));
    const auto* samples = static_cast<const float*>(map.pData);
    double maxAiry = 0, maxF0 = 0;
    for (unsigned y = 0; y < 8; ++y)
    {
        const double cosine = y / 7.0;
        const double incidence = std::max(cosine, 0.05);
        const double grazing = std::pow(1.0 - incidence, 5);
        for (unsigned x = 0; x < 64; ++x, samples += 8)
        {
            REQUIRE(samples[3] == 1);
            for (unsigned channel = 0; channel < 3; ++channel)
            {
                const double airy = Reference(channel, cosine, x);
                const double directional = Reference(channel, incidence, x);
                const double expected = (x & 31) ? std::clamp((directional - grazing) / (1.0 - grazing), 0.0, 1.0)
                                                 : airy;
                const float actual = samples[channel], applied = samples[channel + 4];
                REQUIRE(actual >= 0 && actual <= 1 && applied >= 0 && applied <= 1);
                maxAiry = std::max(maxAiry, std::abs(actual - airy));
                maxF0 = std::max(maxF0, std::abs(applied - expected));
            }
        }
    }
    context->Unmap(staging.Get(), 0);
    std::printf("8 material/graph round trips; WARP 512 samples, max Airy error %.8f, effective F0 error %.8f\n",
                maxAiry, maxF0);
    REQUIRE(maxAiry < 0.00005 && maxF0 < 0.0001);
}

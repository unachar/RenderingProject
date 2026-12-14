// Standalone numeric regression. Run in a VS x64 developer prompt:
//   fxc /T cs_5_0 /E main /O3 /Fo cloud_march_test.cso tools\cloud_march_test.hlsl
//   cl /std:c++17 /EHsc tools\cloud_march_test.cpp d3d11.lib d3dcompiler.lib
//   cloud_march_test.exe
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static void Check(HRESULT result)
{
    if (FAILED(result))
    {
        std::fprintf(stderr, "D3D11 WARP failed: 0x%08x\n", unsigned(result));
        std::exit(2);
    }
}

struct Float4
{
    float x, y, z, w;
};

struct CloudParams
{
    Float4 layer, shape, lighting, wind;
    unsigned quality[4];
    Float4 extent, trace, layers[9], optics, simulation, vertical, sampling, evolution, previous[4], temporal;
};
static_assert(sizeof(CloudParams) == 416);
static constexpr UINT lanes = 16;
static constexpr UINT bytes = lanes * sizeof(Float4);

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                           &device, nullptr, &context));
    ComPtr<ID3DBlob> blob;
    Check(D3DReadFileToBlob(L"cloud_march_test.cso", &blob));
    ComPtr<ID3D11ComputeShader> shader;
    Check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader));
    context->CSSetShader(shader.Get(), nullptr, 0);

    // 1x1x1, wrapped. No erosion; every horizontal sample is identical.
    auto setDensity = [&](float density) {
        D3D11_SUBRESOURCE_DATA data{&density, 4, 4};
        D3D11_TEXTURE3D_DESC texture{1, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, D3D11_USAGE_IMMUTABLE,
                                     D3D11_BIND_SHADER_RESOURCE};
        ComPtr<ID3D11Texture3D> volume;
        Check(device->CreateTexture3D(&texture, &data, &volume));
        ComPtr<ID3D11ShaderResourceView> view;
        Check(device->CreateShaderResourceView(volume.Get(), nullptr, &view));
        ID3D11ShaderResourceView* views[]{view.Get(), view.Get()};
        context->CSSetShaderResources(31, 2, views);
    };
    setDensity(1);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ComPtr<ID3D11SamplerState> wrap;
    Check(device->CreateSamplerState(&sampler, &wrap));
    context->CSSetSamplers(3, 1, wrap.GetAddressOf());

    auto buffer = [&](D3D11_BUFFER_DESC desc, const void* init = nullptr) {
        ComPtr<ID3D11Buffer> result;
        D3D11_SUBRESOURCE_DATA initial{init};
        Check(device->CreateBuffer(&desc, init ? &initial : nullptr, &result));
        return result;
    };
    ComPtr<ID3D11ShaderReflection> reflection;
    Check(D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&reflection)));
    auto* lightParams = reflection->GetConstantBufferByName("LightParams");
    D3D11_SHADER_BUFFER_DESC lightDesc{};
    Check(lightParams->GetDesc(&lightDesc));
    std::vector<Float4> lightData(lightDesc.Size / sizeof(Float4));
    auto field = [&](const char* name) -> Float4& {
        D3D11_SHADER_VARIABLE_DESC variable{};
        Check(lightParams->GetVariableByName(name)->GetDesc(&variable));
        return lightData.at(variable.StartOffset / sizeof(Float4));
    };
    field("LightCount").x = 1;
    field("LightColors") = {1, 1, 1, 1};
    field("SkySunDirection") = {0, 1, 0, 1};
    auto lights = buffer({lightDesc.Size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}, lightData.data());
    context->CSSetConstantBuffers(1, 1, lights.GetAddressOf());
    auto result = buffer({bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                          D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Float4)});
    auto stage = buffer({bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ});
    ComPtr<ID3D11UnorderedAccessView> uav;
    Check(device->CreateUnorderedAccessView(result.Get(), nullptr, &uav));
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);

    auto dispatch = [&](const CloudParams& params) {
        auto constants = buffer({sizeof(params), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}, &params);
        context->CSSetConstantBuffers(9, 1, constants.GetAddressOf());
        context->Dispatch(1, 1, 1);
        context->CopyResource(stage.Get(), result.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        std::array<Float4, lanes> rows;
        std::memcpy(rows.data(), mapped.pData, bytes);
        context->Unmap(stage.Get(), 0);
        return rows;
    };
    unsigned failures = 0;
    auto run = [&](unsigned steps, float tau, bool simulation, bool distant = false) {
        CloudParams params{};
        const float length = distant ? 1.f : 1000.f;
        params.layer = distant ? Float4{40000, 40001, 1, 1} : Float4{0, 1000, 1, 1};
        params.shape.w = tau / length;
        params.lighting = {0.75f, 0, 0, distant ? 0.f : 1.f};
        params.quality[0] = steps;
        params.quality[1] = 2;
        params.quality[3] = 1;
        params.trace.x = distant ? 41000.f : length;
        params.optics = {0.85f, 0.4f, 1, 0.5f};
        params.simulation.w = simulation ? 1.f : 0.f;
        const auto rows = dispatch(params);
        // First moment of exp(-tau * x) on [0,1]. Keep tau below the 1% early exit.
        const double expectedDepth = (distant ? 40000 : 0) + length * (1.0 / tau - 1.0 / std::expm1(double(tau)));
        double depthError = 0, transmittanceError = 0, lightError = 0;
        for (const auto& row : rows)
        {
            depthError = std::fmax(depthError, std::abs(row.x - expectedDepth));
            transmittanceError = std::fmax(transmittanceError, std::abs(row.y - std::exp(-double(tau))));
            if (!distant)
                lightError = std::fmax(lightError, std::abs(row.z - row.w));
            if (!std::isfinite(row.x + row.y + row.z + row.w) || (!distant && row.z <= 0))
                ++failures;
        }
        std::printf("steps=%u tau=%.3f simulation=%d distant=%d max |error|: depth=%g T=%g radiance=%g\n",
                    steps, tau, simulation, distant, depthError, transmittanceError, lightError);
        if (depthError > 0.06 || transmittanceError > 0.00002 || lightError > 0.00001)
            ++failures;
    };
    run(1, 4.0f, true);
    run(4, 0.05f, true);
    run(40, 1.0f, true);
    run(64, 2.0f, false);
    run(96, 3.0f, true);
    run(40, 1.0f, true, true);
    field("SkySunDirection").y = -1;
    field("SkyParameters").x = 1;
    context->UpdateSubresource(lights.Get(), 0, nullptr, lightData.data(), 0, 0);
    std::puts("Night");
    run(64, 1.5f, false);
    run(64, 1.5f, true);

    auto setSun = [&](float mu, float density, bool moon, Float4 color = {1, 1, 1, 1}) {
        field("SkySunDirection") = {0, mu, std::sqrt(1 - mu * mu), 1};
        field("SkyParameters").x = moon ? 1.f : 0.f;
        field("AtmosphereParams0") = {1, .42f, .075f, density};
        field("LightColors") = color;
        context->UpdateSubresource(lights.Get(), 0, nullptr, lightData.data(), 0, 0);
    };
    for (bool procedural : {false, true})
    {
        // Match optical depth, not raw texel values: simulation stores 1/m, procedural noise is unitless.
        std::puts(procedural ? "Procedural" : "Simulation");
        setDensity(procedural ? 1.f : 1.f / 4096);
        auto profile = [&](float bottom, float top, float scale = 1, float ground = 0, float mode = 1,
                           bool mapped = true) {
            CloudParams p{};
            p.layer = {ground + bottom / scale, ground + top / scale, 1, 1};
            p.quality[0] = 8;
            p.quality[1] = 6;
            p.quality[3] = 1;
            p.extent.x = static_cast<float>(lanes);
            p.trace.x = 512 / scale;
            if (procedural)
            {
                p.shape = {.006f, .04f, 0, scale / 4096};
                p.lighting.x = .65f;
                p.optics = mapped ? Float4{ground, scale, 0, 0} : Float4{};
            }
            else
            {
                p.shape.w = scale;
                p.optics = {.85f, .4f, 1, .5f};
                constexpr float width = 16000 * (4.f / 3.f);
                p.simulation = {-.5f * width / scale, -.5f * width / scale, scale / width, mode};
                p.vertical = {ground, mapped ? scale / 16000 : 0, .15f, 1};
            }
            const auto rows = dispatch(p);
            for (unsigned i = 0; i < lanes; ++i)
            {
                const auto& row = rows[i];
                // At full coverage the existing procedural shape is just its vertical density gradient.
                auto smooth = [](double t) {
                    t = std::fmin(1., std::fmax(0., t));
                    return t * t * (3 - 2 * t);
                };
                const double h = (i + .5) / lanes;
                const double gradient = procedural ? smooth(h / .11) * (1 - smooth((h - .65) / .35)) : 1;
                if (!std::isfinite(row.x + row.y + row.z + row.w) ||
                    std::abs(row.w - std::exp(-.125 * gradient)) > 2e-5)
                {
                    ++failures;
                }
            }
            return rows;
        };

        // Include both clamps on the light march (50 and 3000 m), a sub-world-unit layer and a translated ground.
        float scaleError = 0;
        for (float mu : {.35f, -.03f, -1.f})
        {
            setSun(mu, .36f, true);
            for (float thickness : {64.f, 2048.f, 14336.f})
            {
                const auto reference = profile(512, 512 + thickness);
                for (float scale : {.01f, .125f, 1.f, 8.f, 128.f, 1000.f})
                {
                    const auto rows = profile(512, 512 + thickness, scale, -32, 2);
                    for (unsigned i = 0; i < lanes; ++i)
                    {
                        scaleError = std::fmax(scaleError, std::abs(rows[i].x - reference[i].x));
                        scaleError = std::fmax(scaleError, std::abs(rows[i].y - reference[i].y));
                        scaleError = std::fmax(scaleError, std::abs(rows[i].z - reference[i].z));
                    }
                }
            }
        }
        std::printf("World-scale and ground invariance: max RGB error=%g\n", scaleError);
        failures += scaleError > 1e-6f;

        // With air, ambient and moon disabled, the ratio to an unobstructed horizontal sun is the
        // visible disc fraction. Compare against circular segment area, not the shader's polynomial.
        setSun(0, 0, false);
        const auto full = profile(0, 16000);
        double discError = 0;
        for (float mu : {-.01f, -.0199f, -.0201f, -.03f, -.04f, -.05f, -.06f, -.065f, -.08f})
        {
            setSun(mu, 0, false);
            const auto rows = profile(0, 16000);
            for (unsigned i = 0; i < lanes; ++i)
            {
                // Stay on the flat part of the procedural profile along the entire shadow ray.
                if (procedural && (i < 3 || i > 9))
                {
                    continue;
                }
                const double altitude = (i + .5) * 16000 / lanes;
                const double dip = std::acos(6360000 / (6360000 + altitude));
                const double q = std::fmin(1, std::fmax(-1, (std::asin(double(mu)) + dip) / .00465));
                const double expected = (std::acos(-q) + q * std::sqrt(1 - q * q)) / std::acos(-1.);
                if (full[i].x <= 0 || (q <= -1 && rows[i].x != 0))
                {
                    ++failures;
                }
                discError = std::fmax(discError, std::abs(rows[i].x / full[i].x - expected));
            }
        }
        std::printf("Planet shadow: max visible fraction error=%g\n", discError);
        failures += discError > .01;

        // Missing metadata or invalid simulation: retain the old cutoff, never reinterpret the Mie data.
        setSun(-.03f, 0, false);
        for (const auto& row : profile(0, 16000, 1, 0, 1, false))
        {
            failures += row.x != 0 || row.y != 0 || row.z != 0;
        }

        // Automatic DayNightCycle at mu=-.03, default DayIntensity=3 and deferred strength 1.35.
        // Subtract the moonlit control so that a surviving terrestrial shadow cannot pass as sunlight.
        setSun(-.03f, .36f, true, {1, .38f, .12f, 0});
        const auto unlit = profile(0, 16000);
        setSun(-.03f, .36f, true, {1, .38f, .12f, .11788505f * 1.35f});
        const auto twilight = profile(0, 16000);
        std::printf("Twilight solar R: base=%g top=%g\n", twilight.front().x - unlit.front().x,
                    twilight.back().x - unlit.back().x);
        failures += twilight.front().x != unlit.front().x || twilight.back().x <= unlit.back().x;

        // Divide out cloud self-shadowing to check that moonlight also sees less air at higher altitude.
        setSun(-1, 0, true);
        const auto vacuum = profile(0, 16000);
        setSun(-1, .36f, true);
        const auto air = profile(0, 16000);
        const float base = air.front().z / vacuum.front().z;
        const float top = air.back().z / vacuum.back().z;
        std::printf("Lunar blue transmission: base=%g top=%g\n", base, top);
        failures += !(base > 0 && top > base && top <= 1);
    }
    std::printf("%u failures\n", failures);
    return failures != 0;
}

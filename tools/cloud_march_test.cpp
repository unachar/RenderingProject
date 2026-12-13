// Standalone numeric regression. Run in a VS x64 developer prompt:
//   fxc /T cs_5_0 /E main /O3 /Fo cloud_march_test.cso tools\cloud_march_test.hlsl
//   cl /std:c++17 /EHsc tools\cloud_march_test.cpp d3d11.lib d3dcompiler.lib
//   cloud_march_test.exe
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

    // 1x1x1, wrapped, unit density. No erosion; every horizontal sample is identical.
    float one = 1;
    D3D11_SUBRESOURCE_DATA data{&one, 4, 4};
    D3D11_TEXTURE3D_DESC texture{1, 1, 1, 1, DXGI_FORMAT_R32_FLOAT, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture3D> volume;
    Check(device->CreateTexture3D(&texture, &data, &volume));
    ComPtr<ID3D11ShaderResourceView> view;
    Check(device->CreateShaderResourceView(volume.Get(), nullptr, &view));
    ID3D11ShaderResourceView* views[]{view.Get(), view.Get()};
    context->CSSetShaderResources(31, 2, views);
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
    constexpr UINT lanes = 16, bytes = lanes * sizeof(Float4);
    auto result = buffer({bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                          D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Float4)});
    auto stage = buffer({bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ});
    ComPtr<ID3D11UnorderedAccessView> uav;
    Check(device->CreateUnorderedAccessView(result.Get(), nullptr, &uav));
    context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);

    unsigned failures = 0;
    auto run = [&](unsigned steps, float tau, bool simulation, bool distant = false) {
        struct
        {
            Float4 layer, shape, lighting, wind;
            unsigned quality[4];
            Float4 extent, trace, layers[9], optics, simulation, vertical, sampling, evolution, previous[4], temporal;
        } params{};
        static_assert(sizeof(params) == 416);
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
        auto constants = buffer({sizeof(params), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER}, &params);
        context->CSSetConstantBuffers(9, 1, constants.GetAddressOf());
        context->Dispatch(1, 1, 1);
        context->CopyResource(stage.Get(), result.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(context->Map(stage.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        // First moment of exp(-tau * x) on [0,1]. Keep tau below the 1% early exit.
        const double expectedDepth = (distant ? 40000 : 0) + length * (1.0 / tau - 1.0 / std::expm1(double(tau)));
        double depthError = 0, transmittanceError = 0, lightError = 0;
        for (unsigned i = 0; i < lanes; ++i)
        {
            const auto& row = static_cast<const Float4*>(mapped.pData)[i];
            depthError = std::fmax(depthError, std::abs(row.x - expectedDepth));
            transmittanceError = std::fmax(transmittanceError, std::abs(row.y - std::exp(-double(tau))));
            if (!distant)
                lightError = std::fmax(lightError, std::abs(row.z - row.w));
            if (!std::isfinite(row.x + row.y + row.z + row.w) || (!distant && row.z <= 0))
                ++failures;
        }
        context->Unmap(stage.Get(), 0);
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
    std::printf("%u failures\n", failures);
    return failures != 0;
}

// From the repo root: cl /std:c++17 /EHsc tools\local_exposure_test.cpp d3d11.lib d3dcompiler.lib
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;
static void Check(HRESULT hr)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "D3D11 WARP: %08x\n", unsigned(hr));
        std::exit(2);
    }
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &device, nullptr, &context));
    auto compile = [&](const char* entry) {
        ComPtr<ID3DBlob> cs, errors;
        HRESULT hr = D3DCompileFromFile(L"tools/local_exposure_test.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                        entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &errors);
        if (errors) std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
        Check(hr);
        ComPtr<ID3D11ComputeShader> shader;
        Check(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &shader));
        return shader;
    };
    auto build = compile("Build"), probe = compile("Probe");
    auto buffer = [&](D3D11_BUFFER_DESC desc, const void* initial = nullptr) {
        ComPtr<ID3D11Buffer> result;
        D3D11_SUBRESOURCE_DATA data{initial};
        Check(device->CreateBuffer(&desc, initial ? &data : nullptr, &result));
        return result;
    };
    struct Pixel { float r, g, b, gain; };
    using Row = std::array<Pixel, 131>;
    constexpr float gray = 0.18f;
    const float init[9] = {1, gray, 1, std::log2(gray)};
    auto state = buffer({sizeof(init), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                         D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(float)}, init);
    auto out = buffer({sizeof(Row), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                       D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Pixel)});
    auto staging = buffer({sizeof(Row), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ});
    auto cb = buffer({32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER});
    ComPtr<ID3D11UnorderedAccessView> stateView, outView;
    Check(device->CreateUnorderedAccessView(state.Get(), nullptr, &stateView));
    Check(device->CreateUnorderedAccessView(out.Get(), nullptr, &outView));
    ID3D11UnorderedAccessView* views[]{stateView.Get(), outView.Get()};
    context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
    context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
    int failures = 0;
    auto run = [&](unsigned pattern, float strength = 1.0f) {
        struct { float grid[4]; unsigned mode[4]; } params{{5, 1, strength, 0}, {pattern}};
        context->UpdateSubresource(cb.Get(), 0, nullptr, &params, 0, 0);
        context->CSSetShader(build.Get(), nullptr, 0);
        context->Dispatch(5, 1, 1);
        context->CSSetShader(probe.Get(), nullptr, 0);
        context->Dispatch(131, 1, 1);
        context->CopyResource(staging.Get(), out.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        Row row;
        std::memcpy(row.data(), map.pData, sizeof(row));
        context->Unmap(staging.Get(), 0);
        for (const auto& p : row)
            if (!std::isfinite(p.r + p.g + p.b + p.gain) || p.gain < 0.49999f || p.gain > 2.00001f ||
                std::abs(p.r - 3 * p.b) > 1e-5f * (1 + p.r) || std::abs(p.g - 1.8f * p.b) > 1e-5f * (1 + p.g))
                ++failures;
        return row;
    };
    auto window = run(1);
    if (window[56].gain < 1.5f || window[57].gain > 0.67f || window[56].r >= window[57].r)
        ++failures;
    for (unsigned x = 0; x < window.size(); ++x)
        if (std::abs(window[x].gain - window[x < 57 ? 0 : 130].gain) > 0.015f)
            ++failures;
    for (const auto& p : run(1, 0)) // previous frame had a non-neutral guide
        if (p.gain != 1.0f) ++failures;
    for (const auto& p : run(0))
        if (p.gain != 1.0f) ++failures;
    for (unsigned pattern : {2u, 3u})
    {
        auto impulse = run(pattern);
        for (unsigned x = 0; x < impulse.size(); ++x)
            if (x != 64 && impulse[x].gain != 1.0f) ++failures;
        if (pattern == 3 && impulse[64].r != 0.0f) ++failures;
    }
    const float brighterNeighbors = run(4)[48].gain, sameNeighbors = run(5)[48].gain;
    if (!(brighterNeighbors < sameNeighbors - 0.02f)) ++failures;
    std::printf("window %.4f / %.4f, context %.4f / %.4f, %d failures\n",
                window[56].gain, window[57].gain, brighterNeighbors, sameNeighbors, failures);
    return failures != 0;
}

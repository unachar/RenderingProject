// Run via python tools/test_histogram_extent.py. No GPU, game assets or editor required.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include "histogram_groups.inl"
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
    ComPtr<ID3D11DeviceContext> ctx;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                            &ctx));
    auto kernel = [&](const char* entry) {
        ComPtr<ID3DBlob> code, errors;
        auto hr = D3DCompileFromFile(L"histogram.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, "cs_5_0",
                                     D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (errors)
        {
            std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
        }
        Check(hr);
        ComPtr<ID3D11ComputeShader> cs;
        Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
        return cs;
    };
    auto clear = kernel("HistogramClear"), build = kernel("HistogramBuild"), adapt = kernel("ExposureAdapt");
    auto buffer = [&](D3D11_BUFFER_DESC d) {
        ComPtr<ID3D11Buffer> b;
        Check(device->CreateBuffer(&d, nullptr, &b));
        return b;
    };
    constexpr UINT size = 64 * sizeof(UINT);
    auto histogram =
        buffer({size, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4});
    auto state =
        buffer({size, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4});
    auto staging = buffer({size, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ});
    auto read = [&](ID3D11Buffer* input, void* output) {
        ctx->CopyResource(staging.Get(), input);
        D3D11_MAPPED_SUBRESOURCE map{};
        Check(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        std::memcpy(output, map.pData, size);
        ctx->Unmap(staging.Get(), 0);
    };
    ComPtr<ID3D11UnorderedAccessView> histView, stateView;
    Check(device->CreateUnorderedAccessView(histogram.Get(), nullptr, &histView));
    Check(device->CreateUnorderedAccessView(state.Get(), nullptr, &stateView));
    ID3D11UnorderedAccessView* views[] = {histView.Get(), stateView.Get()};
    ctx->CSSetUnorderedAccessViews(4, 2, views, nullptr);

    struct Params
    {
        UINT extent[4];
        float local[4], range[4] = {-10, 16, 0, 1}, limits[4] = {0, 10000, 0, 1}, camera[4] = {},
                        reset[4] = {0, 0, 0, 1};
    };

    auto cb = buffer({sizeof(Params), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER});
    ctx->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
    unsigned failures = 0, cases = 0;
    for (UINT h : {1u, 32u, 33u, 34u, 65u})
    {
        for (UINT w : {1u, 2u, 31u, 32u, 33u, 34u, 63u, 64u, 65u})
        {
            ++cases;
            auto tx = HistogramGroups(w), ty = HistogramGroups(h);
            Params p{{w, h, 0, 0}, {float(tx), float(ty), 1, 0}};
            ctx->UpdateSubresource(cb.Get(), 0, nullptr, &p, 0, 0);
            // Exactly one bright sample at the final even coordinate. Dark and bright hit bins 16 and 51.
            using Pixel = std::array<float, 4>;
            std::vector<Pixel> data(w * h, Pixel{1.f / 64, 1.f / 64, 1.f / 64, 1});
            data[((h - 1) & ~1u) * w + ((w - 1) & ~1u)] = Pixel{8, 8, 8, 1};
            D3D11_TEXTURE2D_DESC td{
                w, h, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
            D3D11_SUBRESOURCE_DATA initial{data.data(), UINT(w * sizeof(Pixel)), 0};
            ComPtr<ID3D11Texture2D> image;
            ComPtr<ID3D11ShaderResourceView> srv;
            Check(device->CreateTexture2D(&td, &initial, &image));
            Check(device->CreateShaderResourceView(image.Get(), nullptr, &srv));
            ctx->CSSetShaderResources(6, 1, srv.GetAddressOf());
            const UINT zeros[4] = {};
            ctx->ClearUnorderedAccessViewUint(stateView.Get(), zeros);
            ctx->CSSetShader(clear.Get(), nullptr, 0);
            ctx->Dispatch(1, 1, 1);
            ctx->CSSetShader(build.Get(), nullptr, 0);
            ctx->Dispatch(tx, ty, 1);
            ctx->CSSetShader(adapt.Get(), nullptr, 0);
            ctx->Dispatch(1, 1, 1);
            UINT bins[64];
            float exposure[64];
            read(histogram.Get(), bins);
            read(state.Get(), exposure);
            const auto samples = ((w + 1) / 2) * ((h + 1) / 2);
            const auto lastTile = (((w - 1) % 32) / 2 + 1) * (((h - 1) % 32) / 2 + 1);
            auto logMean = [](UINT n) {
                return -10.f + (15.5f + 35.f / n) * 16.f / 62.f;
            };
            const auto mean = std::exp2(logMean(samples));
            if (!tx || !ty || bins[16] != samples - 1 || bins[51] != 1 ||
                !(std::abs(exposure[1] - mean) < mean * .0001f) ||
                !(std::abs(exposure[0] - .18f / mean) < .0001f * (1 + .18f / mean)) ||
                !(std::abs(exposure[3 + tx * ty] - logMean(lastTile)) < .0001f))
            {
                if (w == h)
                {
                    std::printf("%ux%u groups=%ux%u dark=%u bright=%u mean=%f expected=%f\n", w, h, tx, ty, bins[16],
                                bins[51], exposure[1], mean);
                }
                ++failures;
            }
        }
    }
    std::printf("Histogram WARP: %u extents, %u failures\n", cases, failures);
    return failures != 0;
}

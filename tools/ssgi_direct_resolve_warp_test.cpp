// Standalone WARP pipeline comparison. Run through test_ssgi_direct_resolve.py.
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

#define CHECK(call) do { const HRESULT checkResult = (call); if (FAILED(checkResult)) { \
    std::fprintf(stderr, "line %d failed: %08x\n", __LINE__, static_cast<unsigned>(checkResult)); std::exit(1); \
} } while (0)

struct Constants
{
    float InvViewProjection[16]{};
    UINT FullExtent[2]{};
    UINT DeinterleavedExtent[2]{};
    float EffectParams[4]{};
    UINT FeatureFlags[4]{};
};
static_assert(sizeof(Constants) == 112);

struct Texture
{
    ComPtr<ID3D11Texture2D> Resource;
    ComPtr<ID3D11ShaderResourceView> Srv;
    ComPtr<ID3D11UnorderedAccessView> Uav;
};

int wmain(int argc, wchar_t** paths)
{
    if (argc != 5) return 1;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &device, nullptr, &context));
    auto compile = [&](const wchar_t* path, const char* entry) {
        ComPtr<ID3DBlob> bytes, errors;
        HRESULT hr = D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, "cs_5_0",
                                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytes, &errors);
        if (errors)
            std::fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
        CHECK(hr);
        ComPtr<ID3D11ComputeShader> shader;
        CHECK(device->CreateComputeShader(bytes->GetBufferPointer(), bytes->GetBufferSize(), nullptr, &shader));
        return shader;
    };
    auto ray = compile(paths[1], "main");
    auto trace = compile(paths[2], "main");
    auto resolve = compile(paths[3], "main");
    auto fused = compile(paths[4], "main");
    D3D11_BUFFER_DESC constantDesc{};
    constantDesc.ByteWidth = sizeof(Constants);
    constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> cb;
    CHECK(device->CreateBuffer(&constantDesc, nullptr, &cb));
    context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());

    auto texture = [&](UINT w, UINT h, UINT slices, DXGI_FORMAT format, bool output, const void* pixels = nullptr,
                       UINT bytesPerPixel = 0) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.ArraySize = slices;
        desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (output ? D3D11_BIND_UNORDERED_ACCESS : 0);
        std::vector<D3D11_SUBRESOURCE_DATA> input(slices);
        if (pixels)
        {
            input[0].SysMemPitch = w * bytesPerPixel;
            input[0].SysMemSlicePitch = input[0].SysMemPitch * h;
            for (UINT i = 0; i < slices; ++i)
            {
                input[i] = input[0];
                input[i].pSysMem = static_cast<const char*>(pixels) + i * input[0].SysMemSlicePitch;
            }
        }
        Texture result;
        CHECK(device->CreateTexture2D(&desc, pixels ? input.data() : nullptr, &result.Resource));
        CHECK(device->CreateShaderResourceView(result.Resource.Get(), nullptr, &result.Srv));
        if (output)
            CHECK(device->CreateUnorderedAccessView(result.Resource.Get(), nullptr, &result.Uav));
        return result;
    };
    auto run = [&](ID3D11ComputeShader* shader, const std::array<ID3D11ShaderResourceView*, 4>& srvs,
                   ID3D11UnorderedAccessView* uav, UINT x, UINT y) {
        context->CSSetShader(shader, nullptr, 0);
        context->CSSetShaderResources(0, static_cast<UINT>(srvs.size()), srvs.data());
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->Dispatch(x, y, 1);
        const std::array<ID3D11ShaderResourceView*, 4> clear{};
        uav = nullptr;
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->CSSetShaderResources(0, static_cast<UINT>(clear.size()), clear.data());
    };
    auto readback = [&](ID3D11Texture2D* tex, UINT bytesPerPixel) {
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
        context->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE map{};
        CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        const UINT row = desc.Width * bytesPerPixel;
        std::vector<uint8_t> pixels(row * desc.Height);
        for (UINT y = 0; y < desc.Height; ++y)
            std::memcpy(pixels.data() + y * row, static_cast<const char*>(map.pData) + y * map.RowPitch, row);
        context->Unmap(staging.Get(), 0);
        return pixels;
    };
    UINT cases = 0;
    for (const bool hdr : {false, true})
    {
        const DXGI_FORMAT format = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        const UINT bpp = hdr ? 8u : 4u;
        for (const std::array<UINT, 2> dimensions : {std::array<UINT, 2>{1, 1}, {17, 9}, {64, 32}, {73, 47}})
        {
            const UINT w = dimensions[0], h = dimensions[1], dw = (w + 3) / 4, dh = (h + 3) / 4;
            const UINT tx = (w + 7) / 8, ty = (h + 7) / 8;
            auto cell = [&](UINT x, UINT y, UINT slice) { return (slice * dh + y) * dw + x; };
            std::vector<float> depth(dw * dh * 16);
            std::vector<std::array<float, 4>> normal(depth.size(), {0.5f, 0.5f, 1.0f, 1.0f});
            std::vector<std::array<float, 4>> light(depth.size());
            for (UINT s = 0; s < 16; ++s)
                for (UINT y = 0; y < dh; ++y)
                    for (UINT x = 0; x < dw; ++x)
                    {
                        const UINT i = cell(x, y, s), px = x * 4 + (s & 3), py = y * 4 + (s >> 2);
                        if (px >= w || py >= h || (w != 1 && (px + py * 3) % 7 == 0)) continue;
                        depth[i] = 0.4f + float((px + py) % 11) * 0.001f;
                        normal[i][0] += 0.015f * float(px % 3);
                        light[i] = {float((x + s) % 11) / 10, float((y + s) % 7) / 7,
                                    float((x + y + s + 1) % 13) / 13, 1.0f};
                    }
            if (w == 1) light[0] = {0.37f, 0.72f, 0.19f, 1.0f};
            std::vector<uint16_t> half(light.size() * 4);
            std::vector<uint8_t> unorm(light.size() * 4);
            for (size_t i = 0; i < light.size(); ++i)
                for (size_t c = 0; c < 4; ++c)
                {
                    half[i*4+c] = DirectX::PackedVector::XMConvertFloatToHalf(light[i][c] * (c == 3 ? 1.0f : 167.3f));
                    unorm[i*4+c] = static_cast<uint8_t>(light[i][c] * 255.0f);
                }
            const void* colors = hdr ? static_cast<const void*>(half.data()) : static_cast<const void*>(unorm.data());
            auto depthTex = texture(dw, dh, 16, DXGI_FORMAT_R32_FLOAT, false, depth.data(), 4);
            auto normalTex = texture(dw, dh, 16, DXGI_FORMAT_R32G32B32A32_FLOAT, false, normal.data(), 16);
            auto lightTex = texture(dw, dh, 16, format, false, colors, bpp);
            auto partial = texture(dw, dh, 16, format, true);
            auto old = texture(w, h, 1, format, true);
            auto direct = texture(w, h, 1, format, true);

            const UINT rayCount = tx * ty * 64;
            D3D11_BUFFER_DESC rayDesc{};
            rayDesc.ByteWidth = rayCount * sizeof(uint32_t);
            rayDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            rayDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            rayDesc.StructureByteStride = sizeof(uint32_t);
            ComPtr<ID3D11Buffer> order;
            CHECK(device->CreateBuffer(&rayDesc, nullptr, &order));
            D3D11_SHADER_RESOURCE_VIEW_DESC raySrvDesc{};
            raySrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            raySrvDesc.Buffer.NumElements = rayCount;
            D3D11_UNORDERED_ACCESS_VIEW_DESC rayUavDesc{};
            rayUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            rayUavDesc.Buffer.NumElements = rayCount;
            ComPtr<ID3D11ShaderResourceView> orderSrv;
            ComPtr<ID3D11UnorderedAccessView> orderUav;
            CHECK(device->CreateShaderResourceView(order.Get(), &raySrvDesc, &orderSrv));
            CHECK(device->CreateUnorderedAccessView(order.Get(), &rayUavDesc, &orderUav));

            for (bool tiled : {false, true})
                for (UINT bin : {0u, 1u})
                    for (float intensity : {0.0f, 0.743f, 4.0f})
                    {
                        Constants params{};
                        params.FullExtent[0] = w;
                        params.FullExtent[1] = h;
                        params.DeinterleavedExtent[0] = dw;
                        params.DeinterleavedExtent[1] = dh;
                        params.EffectParams[2] = intensity;
                        params.FeatureFlags[0] = bin;
                        context->UpdateSubresource(cb.Get(), 0, nullptr, &params, 0, 0);
                        const UINT gx = tiled ? tx : tx * ty, gy = tiled ? ty : 1;
                        const float poison[4]{0.3125f, 0.625f, 0.8125f, 0.0f};
                        context->ClearUnorderedAccessViewFloat(direct.Uav.Get(), poison);
                        run(ray.Get(), {depthTex.Srv.Get(), normalTex.Srv.Get()}, orderUav.Get(), gx, gy);
                        const std::array<ID3D11ShaderResourceView*, 4> inputs{
                            depthTex.Srv.Get(), normalTex.Srv.Get(), lightTex.Srv.Get(), orderSrv.Get()};
                        run(trace.Get(), inputs, partial.Uav.Get(), gx, gy);
                        run(resolve.Get(), {partial.Srv.Get()}, old.Uav.Get(), tx, ty);
                        run(fused.Get(), inputs, direct.Uav.Get(), gx, gy);
                        const auto expected = readback(old.Resource.Get(), bpp);
                        const auto actual = readback(direct.Resource.Get(), bpp);
                        if (expected != actual)
                        {
                            std::fprintf(stderr, "%s %ux%u, tiled %d, bins %u, intensity %g: unequal\n",
                                         hdr ? "FP16" : "UNORM8", w, h, tiled, bin, intensity);
                            return 1;
                        }
                        bool nonzero = false;
                        for (UINT p = 0; p < w * h; ++p)
                        {
                            const auto* c = actual.data() + p * bpp;
                            if (hdr ? (c[6] != 0 || c[7] != 0x3c) : c[3] != 0xff)
                                return 1;
                            for (UINT i = 0; i < bpp * 3 / 4; ++i)
                                nonzero |= c[i] != 0;
                        }
                        if (nonzero != (intensity > 0.0f))
                        {
                            std::fprintf(stderr, "unexpected all-black/ambient leakage: %ux%u %.2f\n", w, h, intensity);
                            return 1;
                        }
                        ++cases;
                    }
        }
    }
    std::printf("PASS: %u bitwise-equal WARP cases (UNORM8 and FP16, 1D/2D, binned/unbinned)\n", cases);
}

// From repo root (x64 MSVC): cl /nologo /std:c++17 /EHsc /O2 tools\taa_extent_warp.cpp d3d11.lib d3dcompiler.lib
// Draw the real fullscreen shaders on software WARP. No game assets, UI or discrete GPU required.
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

static void Check(HRESULT hr)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "TAA WARP: %08x\n", unsigned(hr));
        std::exit(2);
    }
}

// The two shaders only need the fullscreen varying. common.hlsl also imports
// unrelated SM5.1 register spaces, which D3D11's SM5.0 compiler cannot parse.
struct FullscreenInput final : ID3DInclude
{
    HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* size) override
    {
        static constexpr char input[] =
            "struct PSInputPostProcess { float4 Position : SV_POSITION; float2 TexCoord : TEXCOORD0; };";
        if (std::strcmp(name, "common.hlsl") != 0)
            return E_FAIL;
        *data = input;
        *size = sizeof(input) - 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Close(LPCVOID) override { return S_OK; }
};

static ComPtr<ID3DBlob> Compile(const wchar_t* path, const char* target)
{
    FullscreenInput input;
    ComPtr<ID3DBlob> code, errors;
    HRESULT hr = D3DCompileFromFile(path, nullptr, &input, "main", target,
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
    if (errors)
        std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
    Check(hr);
    return code;
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                            nullptr, &ctx));
    auto vs = Compile(L"shader/hlsl/postProcessVS.hlsl", "vs_5_0");
    auto ps = Compile(L"shader/hlsl/TAA_BlendPS.hlsl", "ps_5_0");
    // FXC counts SampleLevel here too: 9 color + 9 depth + motion + optional mask + 5 history.
    ComPtr<ID3D11ShaderReflection> reflection;
    Check(D3DReflect(ps->GetBufferPointer(), ps->GetBufferSize(), IID_PPV_ARGS(&reflection)));
    D3D11_SHADER_DESC desc{};
    Check(reflection->GetDesc(&desc));
    if (desc.TextureLoadInstructions > 25)
    {
        std::fprintf(stderr, "TAA: %u texture loads, expected at most 25\n", desc.TextureLoadInstructions);
        return 1;
    }
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    Check(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vertex));
    Check(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &pixel));
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vertex.Get(), nullptr, 0);
    ctx->PSSetShader(pixel.Get(), nullptr, 0);
    ComPtr<ID3D11SamplerState> sampler;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    Check(device->CreateSamplerState(&sd, &sampler));
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    ComPtr<ID3D11Buffer> cb;
    D3D11_BUFFER_DESC bd{24 * sizeof(float), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    Check(device->CreateBuffer(&bd, nullptr, &cb));
    ctx->PSSetConstantBuffers(4, 1, cb.GetAddressOf());

    using Pixel = std::array<float, 4>;
    constexpr Pixel white{1, 1, 1, 1};
    UINT cases = 0, failures = 0;
    auto run = [&](UINT w, UINT h, bool moving) {
        const UINT n = w * h;
        std::vector<Pixel> current(n), history(n, white), velocity(n);
        std::vector<float> depth(n, .125f);
        // Mirrored ends of a one-pixel strip. For a static edge, the white border must
        // widen the variance box at its black neighbor, allowing white history through.
        current.front() = current.back() = white;
        depth.front() = depth.back() = .875f;
        if (moving)
        {
            // With white also on the opposite side, only the closer border's velocity
            // can reject the history. Losing it would leave a bright trail instead.
            current[2] = current[n - 3] = white;
            const UINT channel = w > 1 ? 2 : 3;
            velocity.front()[channel] = 1;
            velocity.back()[channel] = -1;
        }
        auto srv = [&](const void* data, DXGI_FORMAT format, UINT stride) {
            D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, format, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE};
            D3D11_SUBRESOURCE_DATA init{data, w * stride};
            ComPtr<ID3D11Texture2D> texture;
            ComPtr<ID3D11ShaderResourceView> view;
            Check(device->CreateTexture2D(&desc, &init, &texture));
            Check(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
            return view;
        };
        constexpr auto rgba = DXGI_FORMAT_R32G32B32A32_FLOAT;
        auto color = srv(current.data(), rgba, sizeof(Pixel));
        auto previous = srv(history.data(), rgba, sizeof(Pixel));
        auto z = srv(depth.data(), DXGI_FORMAT_R32_FLOAT, sizeof(float));
        auto motion = srv(velocity.data(), rgba, sizeof(Pixel));
        ID3D11ShaderResourceView* views[]{color.Get(), previous.Get(), z.Get(), motion.Get(), previous.Get()};
        ctx->PSSetShaderResources(0, 5, views);
        float params[24]{};
        params[16] = .9f;
        params[17] = 1.f / w;
        params[18] = 1.f / h;
        params[19] = 1.f;
        ctx->UpdateSubresource(cb.Get(), 0, nullptr, params, 0, 0);

        ComPtr<ID3D11Texture2D> output, staging;
        ComPtr<ID3D11RenderTargetView> rtv;
        D3D11_TEXTURE2D_DESC td{w, h, 1, 1, rgba, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        Check(device->CreateTexture2D(&td, nullptr, &output));
        Check(device->CreateRenderTargetView(output.Get(), nullptr, &rtv));
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Check(device->CreateTexture2D(&td, nullptr, &staging));
        const D3D11_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->CopyResource(staging.Get(), output.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        Check(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        auto read = [&](UINT i) {
            auto row = static_cast<const unsigned char*>(map.pData) + (i / w) * map.RowPitch;
            return reinterpret_cast<const float*>(row)[4 * (i % w)];
        };
        const float first = read(1), last = read(n - 2);
        ctx->Unmap(staging.Get(), 0);
        ++cases;
        if (!(std::abs(first - last) < .001f && (moving ? std::abs(first) < .001f : first > .8f)))
        {
            std::fprintf(stderr, "%ux%u moving=%d: first=%.6f last=%.6f\n", w, h, moving, first, last);
            ++failures;
        }
    };
    for (UINT n : {7u, 11u, 32u, 240u, 480u, 720u, 960u, 1080u, 1280u, 1366u, 1920u, 2160u, 3840u, 7680u, 16384u})
        for (bool moving : {false, true})
        {
            run(n, 1, moving);
            run(1, n, moving);
        }
    std::printf("TAA border color and velocity: %u cases, %u failures\n", cases, failures);
    return failures != 0;
}

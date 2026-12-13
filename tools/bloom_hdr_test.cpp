// Run from the repo root in an x64 MSVC developer prompt:
// cl /nologo /std:c++20 /EHsc /O2 tools\bloom_hdr_test.cpp d3d11.lib d3dcompiler.lib
// bloom_hdr_test.exe shader/hlsl/BloomCS.hlsl normalized
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <iterator>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using DirectX::PackedVector::XMConvertHalfToFloat;
static void Check(HRESULT hr)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "D3D11 WARP: %08x\n", unsigned(hr));
        std::exit(2);
    }
}

struct Includes final : ID3DInclude
{
    HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR file, LPCVOID, LPCVOID* data, UINT* bytes) override
    {
        std::ifstream input(std::string("shader/hlsl/") + file, std::ios::binary);
        if (!input)
            return E_FAIL;
        const std::string s{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        auto* memory = new char[s.size()];
        std::memcpy(memory, s.data(), s.size());
        *data = memory;
        *bytes = static_cast<UINT>(s.size());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Close(LPCVOID data) override
    {
        delete[] static_cast<const char*>(data);
        return S_OK;
    }
};

struct Effect
{
    UINT w, h, sourceW, sourceH;
    float Threshold = 0, Radius = 1, Intensity = .3f, Normalization = 1;
    float Flare = 0, Halo = 0, Rain = 0, Snow = 0, Time = 0, Wind = 0;
    UINT First = 0, Flags = 0;
    float Diffusion = .33f, DiffusionRadius = 10.4f, Padding[2]{};
};
static_assert(sizeof(Effect) == 80);
struct Surface
{
    ComPtr<ID3D11Texture2D> Texture;
    ComPtr<ID3D11ShaderResourceView> Srv;
    ComPtr<ID3D11UnorderedAccessView> Uav;
    UINT w, h;
};

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3)
        return 2;
    const bool normalized = argv[2][0] == L'n';
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &device, nullptr, &context));
    Includes includes;
    auto compile = [&](const char* entry) {
        ComPtr<ID3DBlob> cs, errors;
        HRESULT hr = D3DCompileFromFile(argv[1], nullptr, &includes, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                       0, &cs, &errors);
        if (errors)
            std::fprintf(stderr, "%s", static_cast<const char*>(errors->GetBufferPointer()));
        Check(hr);
        ComPtr<ID3D11ComputeShader> shader;
        Check(device->CreateComputeShader(cs->GetBufferPointer(), cs->GetBufferSize(), nullptr, &shader));
        return shader;
    };
    auto down = compile("BloomDownsample"), up = compile("BloomUpsample"), combine = compile("BloomCombine");

    ComPtr<ID3D11Buffer> cb;
    D3D11_BUFFER_DESC cbDesc{sizeof(Effect), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    Check(device->CreateBuffer(&cbDesc, nullptr, &cb));
    context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());

    ComPtr<ID3D11SamplerState> sampler;
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    Check(device->CreateSamplerState(&s, &sampler));
    context->CSSetSamplers(0, 1, sampler.GetAddressOf());

    auto surface = [&](UINT w, UINT h, const float* input = nullptr) {
        Surface color{};
        color.w = w;
        color.h = h;
        const DXGI_FORMAT format = input ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
        const D3D11_SUBRESOURCE_DATA data{input, w * 16};
        Check(device->CreateTexture2D(&desc, input ? &data : nullptr, &color.Texture));
        Check(device->CreateShaderResourceView(color.Texture.Get(), nullptr, &color.Srv));
        Check(device->CreateUnorderedAccessView(color.Texture.Get(), nullptr, &color.Uav));
        return color;
    };
    auto dispatch = [&](ID3D11ComputeShader* shader, Effect effects, Surface& output, const Surface& a,
                        const Surface* b = nullptr) {
        effects.w = output.w;
        effects.h = output.h;
        context->UpdateSubresource(cb.Get(), 0, nullptr, &effects, 0, 0);
        context->CSSetShader(shader, nullptr, 0);
        ID3D11ShaderResourceView* srvs[]{a.Srv.Get(), b ? b->Srv.Get() : nullptr};
        context->CSSetShaderResources(0, 2, srvs);
        context->CSSetUnorderedAccessViews(0, 1, output.Uav.GetAddressOf(), nullptr);
        context->Dispatch((output.w + 7) / 8, (output.h + 7) / 8, 1);
        ID3D11ShaderResourceView* null[2]{};
        ID3D11UnorderedAccessView* nullUav = nullptr;
        context->CSSetShaderResources(0, 2, null);
        context->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
    };
    auto stats = [&](const Surface& source) {
        D3D11_TEXTURE2D_DESC d;
        source.Texture->GetDesc(&d);
        d.BindFlags = 0;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> read;
        Check(device->CreateTexture2D(&d, nullptr, &read));
        context->CopyResource(read.Get(), source.Texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Check(context->Map(read.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        UINT nonfinite = 0;
        double sum = 0;
        float peak = 0;
        for (UINT y = 0; y < source.h; ++y)
        {
            const auto* pixel = reinterpret_cast<const unsigned short*>(static_cast<const char*>(mapped.pData) + y*mapped.RowPitch);
            for (UINT x = 0; x < source.w; ++x, pixel += 4)
            {
                const float rgb = XMConvertHalfToFloat(pixel[0]) + XMConvertHalfToFloat(pixel[1]) + XMConvertHalfToFloat(pixel[2]);
                if (!std::isfinite(rgb))
                    ++nonfinite;
                else
                {
                    sum += rgb / 3;
                    peak = std::max(peak, rgb / 3);
                }
            }
        }
        context->Unmap(read.Get(), 0);
        return std::array<double,3>{double(nonfinite), sum / (source.w * source.h), peak};
    };

    constexpr UINT w = 576, h = 308, count = w * h, levels = 6;
    auto output = surface(w, h);
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    unsigned errors = 0;
    for (int pass = 0; pass != 6; ++pass)
    {
        std::vector<float> color(count * 4, 1.0f);
        for (UINT i = 0; i < count; ++i)
        {
            const float base = pass == 3 || pass == 5 ? 50000.0f : pass == 4 ? .25f + float(i % w) / w : .5f;
            for (UINT j = 0; j < 3; ++j)
                color[i*4+j] = base * (pass == 4 ? (1.0f - .25f*j) : pass == 5 ? (j == 0 ? 1.0f : .03f) : 1.0f);
        }
        if (pass <= 2)
        {
            for (UINT y = h/2-2; y <= h/2+2; ++y)
                for (UINT x = w/2-2; x <= w/2+2; ++x)
                    for (UINT j = 0; j < 3; ++j)
                        color[(y*w+x)*4+j] = pass == 0 ? inf : pass == 1 ? nan : 60000.0f;
        }
        auto scene = surface(w, h, color.data());
        std::array<Surface, levels> low, high;
        for (UINT l=0;l<levels;++l)
        {
            low[l]=surface(w>>(l+1),h>>(l+1));
            if (l+1<levels)
                high[l]=surface(low[l].w,low[l].h);
            const auto& src=l?low[l-1]:scene;
            Effect constants{0,0,src.w,src.h};
            constants.First=l==0;
            dispatch(down.Get(),constants,low[l],src);
        }
        float weight=1;
        for (int l=levels-2;l>=0;--l)
        {
            const auto& coarse=l==levels-2?low[l+1]:high[l+1];
            Effect constants{0,0,coarse.w,coarse.h};
            float contribution=weight*constants.Radius;
            weight=1+contribution;
            constants.Normalization=contribution/weight;
            dispatch(up.Get(),constants,high[l],low[l],&coarse);
        }
        Effect constants{0,0,high[0].w,high[0].h};
        constants.Flags=33;
        constants.Normalization=normalized?1.0f:1.0f/weight;
        dispatch(combine.Get(),constants,output,scene,&high[0]);
        const auto lowStat=stats(low[levels-1]), highStat=stats(high[0]), out=stats(output);
        std::printf("input=%d coarseNonfinite=%.0f bloomNonfinite=%.0f outputNonfinite=%.0f avg=%.6f max=%g\n",
                    pass, lowStat[0], highStat[0],out[0],out[1],out[2]);
        if (normalized && (lowStat[0]>0 || highStat[0]>0 || out[0]>0 || out[1]<.45 ||
                           (pass==3 && std::abs(out[1]-50000)>50) ||
                           (pass==4 && std::abs(out[1]-.561269)>.001) ||
                           (pass==5 && std::abs(out[1]-(50000+2*1500)/3.0)>40)))
            ++errors;
    }
    return errors != 0;
}

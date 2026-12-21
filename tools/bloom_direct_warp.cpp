// Built by: python tools/bloom_direct_test.py --warp
// The generated production.inl contains the renderer's actual bloom dispatch, descriptor
// writes, input barriers and copyback. This harness only substitutes the game environment.
// Compare the two identity passes against direct input byte for byte, including alpha.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <DirectXPackedVector.h>
#include <d3dx12.h>
#include <cstdio>
#include <algorithm>
#include <vector>
#include <iterator>
#include <fstream>
#include <array>
#include <string>
#include <cmath>
#include <cassert>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
#include "d3d12bufferstate.h"
#include "arena.inl"
using namespace std;
using namespace DirectX::PackedVector;
#define OK(call)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        HRESULT rs = (call);                                                                                           \
        if (FAILED(rs))                                                                                                \
        {                                                                                                              \
            printf("FAIL line %d: 0x%08x\n", __LINE__, unsigned(rs));                                                  \
            exit(9);                                                                                                   \
        }                                                                                                              \
    } while (0)
constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto shader = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto dest = D3D12_RESOURCE_STATE_COPY_DEST;
constexpr auto src = D3D12_RESOURCE_STATE_COPY_SOURCE;
ComPtr<ID3D12Device> s_Device;
ComPtr<ID3D12Resource> cloudTex, zeroConstants;
ComPtr<ID3D12DescriptorHeap> s_EngineHeap;
ComPtr<ID3D12Resource> s_PostA, s_PostB;
UINT s_Width, s_Height, s_Increment;

struct Quality
{
    int BloomLevels = 6;
    bool WeatherEnabled = false, LensFlare = false, Diffusion = false, DualBloom = true;
    float BloomThreshold = .4f, BloomRadius = .87f, BloomIntensity = .4f, LensFlareIntensity = .5f, LensFlareHalo = .6f;
    float RainIntensity = .4f, SnowFall = .4f, WindX = .1f, DiffusionAmount = .4f, DiffusionRadius = 8;
};

namespace RenderQuality
{
    Quality value;
    float GetScreenRain() { return value.RainIntensity; }
    float GetScreenSnow() { return value.SnowFall; }
    float GetEffectiveWindX() { return value.WindX; }

    const Quality& Get()
    {
        return value;
    }
}

namespace World
{
    float GetRawDeltaTime()
    {
        return 0;
    }
}

namespace GraphicsDevice
{
    bool WaitForGpuIdle()
    {
        return true;
    }
}

namespace CloudRenderer
{
    ID3D12Resource* GetRenderedCloudResource(UINT)
    {
        return cloudTex.Get();
    }
}

bool CreateTexture(ComPtr<ID3D12Resource>& texture, D3D12_RESOURCE_DESC d, const wchar_t*)
{
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    OK(s_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, shader, nullptr,
                                         IID_PPV_ARGS(texture.ReleaseAndGetAddressOf())));
    return true;
}

struct Effects
{
    static inline bool s_Available = true;
#include "production.inl"
    static UINT BindWeatherBloom(ID3D12GraphicsCommandList* cmd, UINT)
    {
        cmd->SetComputeRootConstantBufferView(4, zeroConstants->GetGPUVirtualAddress());
        return 0;
    }

    static FlareSourceConstants ComputeSunFlare(const Quality& q)
    {
        if (!q.LensFlare)
        {
            return {};
        }
        return {.43f, .55f, 1, 1.8f, 1, .85f, .74f, 1, .43f, .3f, .2f, .1f, .1f, 6, .1f, .04f};
    }

    static FlareSourceConstants ComputeMoonFlare(const Quality& q)
    {
        auto f = ComputeSunFlare(q);
        f.U = .25f;
        f.V = .36f;
        return f;
    }
};

using E = Effects;

ComPtr<ID3D12RootSignature> root(bool bloom)
{
    CD3DX12_ROOT_PARAMETER p[5]{};
    CD3DX12_DESCRIPTOR_RANGE range[3];
    if (bloom)
    {
        p[0].InitAsConstants(20, 0);
        p[2].InitAsConstants(16, 1);
        p[3].InitAsConstants(16, 2);
        p[4].InitAsConstantBufferView(3);
    }
    else
    {
        p[0].InitAsConstantBufferView(0);
        p[2].InitAsConstantBufferView(9); // CloudMedium (disabled) in Composite.
        range[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 34, 0, 13);
    }
    range[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, bloom ? E::kBloomSrvCount : 7, 0, 0, 0);
    range[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, bloom ? 1 : 6, 0, 0, bloom ? E::kBloomSrvCount : 7);
    p[1].InitAsDescriptorTable(bloom ? 2 : 3, range);
    CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    CD3DX12_ROOT_SIGNATURE_DESC d(bloom ? 5 : 3, p, 1, &sampler);
    ComPtr<ID3DBlob> b, err;
    OK(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &b, &err));
    ComPtr<ID3D12RootSignature> r;
    OK(s_Device->CreateRootSignature(0, b->GetBufferPointer(), b->GetBufferSize(), IID_PPV_ARGS(&r)));
    return r;
}

ComPtr<ID3D12PipelineState> pipeline(ID3D12RootSignature* root, const string& file)
{
    ifstream f(file + ".dxil", ios::binary);
    vector<char> b{istreambuf_iterator<char>(f), istreambuf_iterator<char>()};
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root;
    d.CS = {b.data(), b.size()};
    ComPtr<ID3D12PipelineState> p;
    OK(s_Device->CreateComputePipelineState(&d, IID_PPV_ARGS(&p)));
    return p;
}

ComPtr<ID3D12DescriptorHeap> heap(UINT count)
{
    D3D12_DESCRIPTOR_HEAP_DESC d{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, count,
                                 D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> h;
    OK(s_Device->CreateDescriptorHeap(&d, IID_PPV_ARGS(&h)));
    return h;
}

ComPtr<ID3D12Resource> buffer(UINT64 bytes, bool read = false)
{
    auto d = CD3DX12_RESOURCE_DESC::Buffer(bytes);
    auto h = CD3DX12_HEAP_PROPERTIES(read ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD);
    ComPtr<ID3D12Resource> b;
    OK(s_Device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, read ? dest : D3D12_RESOURCE_STATE_GENERIC_READ,
                                         nullptr, IID_PPV_ARGS(&b)));
    return b;
}

ComPtr<ID3D12Resource> image(DXGI_FORMAT format)
{
    auto d = CD3DX12_RESOURCE_DESC::Tex2D(format, s_Width, s_Height, 1, 1);
    auto h = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> r;
    OK(s_Device->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, pixel, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

int main()
{
    ComPtr<ID3D12Debug> debug;
    OK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> factory;
    OK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> warp;
    OK(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    OK(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&s_Device)));
    ComPtr<ID3D12InfoQueue> info;
    OK(s_Device.As(&info));
    D3D12_COMMAND_QUEUE_DESC qdesc{};
    ComPtr<ID3D12CommandQueue> q;
    OK(s_Device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&q)));
    ComPtr<ID3D12Fence> fence;
    OK(s_Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    UINT64 signal = 0;
    ComPtr<ID3D12CommandAllocator> alloc;
    OK(s_Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    ComPtr<ID3D12GraphicsCommandList> list;
    OK(s_Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)));
    OK(list->Close());
    s_Increment = s_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    s_EngineHeap = heap(15);
    zeroConstants = buffer(4096);
    void* zero = nullptr;
    OK(zeroConstants->Map(0, nullptr, &zero));
    memset(zero, 0, 4096);
    zeroConstants->Unmap(0, nullptr);
    auto r = root(false);
    auto composite = pipeline(r.Get(), "Composite"), resolve = pipeline(r.Get(), "Resolve");
    E::s_BloomRoot = root(true);
    E::s_BloomDownPso = pipeline(E::s_BloomRoot.Get(), "BloomDownsample");
    E::s_BloomUpPso = pipeline(E::s_BloomRoot.Get(), "BloomUpsample");
    E::s_BloomCombinePso = pipeline(E::s_BloomRoot.Get(), "BloomCombine");
    E::s_BloomVisibilityPso = pipeline(E::s_BloomRoot.Get(), "BloomVisibility");
    E::s_BloomCombineCachedPso = pipeline(E::s_BloomRoot.Get(), "BloomCombineCached");
    CreateTexture(E::s_FlareVisibility,
                  CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 1, 1, 1), L"view visibility");
    E::s_BloomHeap = heap(E::kBloomTablesPerFrame * E::kBloomTableSize);
    E::s_BloomAvailable = E::s_BloomRequested = true;
    // The advance constants are zero except the full-resolution extent: disabled
    // fog, exposure (including local exposure), motion blur, and depth of field.
    UINT cases = 0, mismatches = 0, nonfinite = 0, zero = 0;
    UINT tinyCases = 0, tinyFailures = 0;
    UINT64 pixels = 0, regularDigest = 14695981039346656037ull;
    struct Extent
    {
        UINT width, height;
        bool singleLevel;
    };
    const Extent extents[] = {{192, 96, false}, {128, 72, false}, {127, 65, false}, {1, 1, true}, {15, 19, true}, {19, 15, true}};
    for (bool alias : {false, true})
    {
        for (bool hdr : {false, true})
        {
            for (const auto& extent : extents)
            {
                s_Width = extent.width;
                s_Height = extent.height;
                const auto fmt = hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
                const UINT bpp = hdr ? 8 : 4;
                auto scene = image(fmt), depth = image(DXGI_FORMAT_R32_FLOAT), velocity = image(fmt);
                cloudTex = image(fmt);
                auto desc = scene->GetDesc();
                CreateTexture(s_PostA, desc, L"A");
                TransientArena arena;
                auto histogramDesc =
                    CD3DX12_RESOURCE_DESC::Buffer(64 * sizeof(UINT), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                auto aliasDesc = desc;
                aliasDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                if (alias)
                {
                    if (!arena.Build(s_Device.Get(), {{histogramDesc, ua, 0, 1}, {aliasDesc, shader, 2, 2}}) ||
                        !arena.SavedBytes())
                    {
                        fprintf(stderr, "Expected WARP to support placed-resource aliasing.\n");
                        return 3;
                    }
                    s_PostB = arena.Get(1);
                }
                else
                {
                    CreateTexture(s_PostB, desc, L"B");
                }
                if (!E::EnsureBloomTargets())
                {
                    return 4;
                }
                assert((E::s_BloomLevels == 1) == extent.singleLevel);
                auto* expectedPreview = extent.singleLevel ? E::s_BloomDown.Get() : E::s_BloomUp.Get();
                if (E::GetBloomPreviewResource() != expectedPreview)
                {
                    printf("Wrong bloom preview at %ux%u, mips=%u\n", s_Width, s_Height, E::s_BloomLevels);
                    tinyFailures++;
                }
                E::s_BloomRequested = false;
                assert(E::GetBloomPreviewResource() == nullptr);
                E::s_BloomRequested = true;

                auto cb = buffer(1536);
                // AdvancedConstants.Extent is at byte offset 160.
                UINT* constants = nullptr;
                OK(cb->Map(0, nullptr, (void**)&constants));
                memset(constants, 0, 1536);
                constants[40] = s_Width;
                constants[41] = s_Height;
                cb->Unmap(0, nullptr);
                auto handle = [&](UINT i) {
                    return CD3DX12_CPU_DESCRIPTOR_HANDLE(s_EngineHeap->GetCPUDescriptorHandleForHeapStart(), i,
                                                         s_Increment);
                };
                auto srv = [&](UINT i, ID3D12Resource* res) {
                    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
                    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                    d.Format = res ? res->GetDesc().Format : fmt;
                    d.ViewDimension = i == 5 ? D3D12_SRV_DIMENSION_TEXTURE3D : D3D12_SRV_DIMENSION_TEXTURE2D;
                    d.Texture2D.MipLevels = 1;
                    s_Device->CreateShaderResourceView(res, &d, handle(i));
                };
                srv(0, scene.Get());
                srv(1, depth.Get());
                srv(2, velocity.Get());
                srv(3, nullptr);
                srv(4, nullptr);
                srv(5, nullptr);
                srv(6, s_PostA.Get());
                srv(13, nullptr);
                srv(14, nullptr);
                for (UINT i = 0; i < 6; i++)
                {
                    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
                    d.Format = fmt;
                    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                    if (i == 5)
                    {
                        d.Format = DXGI_FORMAT_UNKNOWN;
                        d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                        d.Buffer.NumElements = 64;
                        d.Buffer.StructureByteStride = 4;
                    }
                    s_Device->CreateUnorderedAccessView(i == 2   ? s_PostA.Get()
                                                        : i == 3 ? s_PostB.Get()
                                                                 : nullptr,
                                                        nullptr, &d, handle(7 + i));
                }
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{}, dp{};
                UINT64 size = 0, depthSize = 0;
                s_Device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, &size);
                auto dd = depth->GetDesc();
                s_Device->GetCopyableFootprints(&dd, 0, 1, 0, &dp, nullptr, nullptr, &depthSize);
                auto upload = buffer(size), zeroDepth = buffer(depthSize), readback = buffer(size, true);
                char* ptr;
                OK(zeroDepth->Map(0, nullptr, (void**)&ptr));
                memset(ptr, 0, depthSize);
                zeroDepth->Unmap(0, nullptr);
                // Make the unwritten upsample texture deterministic for the one-mip test.
                // The valid result must stay bright regardless of this black sentinel.
                ComPtr<ID3D12Resource> zeroUpsample;
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT upFp{};
                const UINT16 expectedHdr[] = {XMConvertFloatToHalf(.25f), XMConvertFloatToHalf(.5f),
                                             XMConvertFloatToHalf(2.f), XMConvertFloatToHalf(1.f)};
                const unsigned char expectedSdr[] = {64, 128, 192, 255};
                const auto* expected = hdr ? reinterpret_cast<const unsigned char*>(expectedHdr) : expectedSdr;
                if (extent.singleLevel)
                {
                    UINT64 upSize = 0;
                    const auto upDesc = E::s_BloomUp->GetDesc();
                    s_Device->GetCopyableFootprints(&upDesc, 0, 1, 0, &upFp, nullptr, nullptr, &upSize);
                    zeroUpsample = buffer(upSize);
                    OK(zeroUpsample->Map(0, nullptr, (void**)&ptr));
                    memset(ptr, 0, upSize);
                    zeroUpsample->Unmap(0, nullptr);
                }
                // Plain, diffusion, cloud-occluded sun and moon flares, weather-only, and non-finite HDR.
                for (int t = 0; t < (extent.singleLevel ? 1 : 8); t++)
                {
                    int mode = t % 5;
                    Quality& options = RenderQuality::value;
                    options = {};
                    if (extent.singleLevel)
                    {
                        options.BloomThreshold = 0;
                        options.BloomIntensity = 1;
                    }
                    options.LensFlare = mode == 2;
                    options.Diffusion = mode == 1;
                    options.WeatherEnabled = mode == 3;
                    OK(upload->Map(0, nullptr, (void**)&ptr));
                    memset(ptr, 0, size);
                    for (UINT y = 0; y < s_Height; y++)
                    {
                        for (UINT x = 0; x < s_Width; x++)
                        {
                            auto* p = ptr + y * fp.Footprint.RowPitch + x * bpp;
                            if (extent.singleLevel)
                            {
                                memcpy(p, expected, bpp);
                                continue;
                            }
                            for (UINT channel = 0; channel < 4; channel++)
                            {
                                const float value =
                                    channel == 3 ? .4f
                                                 : (.125f + ((x * 3 + y * 7 + channel * 13 + t * 17) % 113) / 132.f);
                                if (hdr)
                                {
                                    ((UINT16*)p)[channel] =
                                        (mode == 4 && x == 8 && y == 7)
                                            ? (channel == 0 ? 0x7c00 : 0x7e00)
                                            : XMConvertFloatToHalf(
                                                  value * (channel == 3 ? 1.f : ((x + y) % 17 ? 2.f : 59000.f)));
                                }
                                else
                                {
                                    reinterpret_cast<unsigned char*>(p)[channel] =
                                        static_cast<unsigned char>(value * 255);
                                }
                            }
                        }
                    }
                    upload->Unmap(0, nullptr);
                    vector<unsigned char> previous;

                    for (bool direct : {false, true})
                    {
                        OK(alloc->Reset());
                        OK(list->Reset(alloc.Get(), nullptr));
                        auto* cmd = list.Get();
                        auto put = [&](ID3D12Resource* tex, ID3D12Resource* buf,
                                       const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& shape,
                                       D3D12_RESOURCE_STATES state = pixel) {
                            E::Barrier(cmd, tex, state, dest);
                            CD3DX12_TEXTURE_COPY_LOCATION dst(tex, 0), source(buf, shape);
                            cmd->CopyTextureRegion(&dst, 0, 0, 0, &source, nullptr);
                            E::Barrier(cmd, tex, dest, state);
                        };
                        put(scene.Get(), upload.Get(), fp);
                        put(depth.Get(), zeroDepth.Get(), dp);
                        put(velocity.Get(), upload.Get(), fp);
                        put(cloudTex.Get(), upload.Get(), fp);
                        if (zeroUpsample)
                        {
                            put(E::s_BloomUp.Get(), zeroUpsample.Get(), upFp, shader);
                        }
                        auto* vel = direct ? nullptr : velocity.Get();
                        E::BeginEffectRead(cmd, scene.Get(), depth.Get(), vel);
                        // Baseline only: run the original Composite and Resolve, using the real scene format.
                        if (!direct)
                        {
                            cmd->SetDescriptorHeaps(1, s_EngineHeap.GetAddressOf());
                            cmd->SetComputeRootSignature(r.Get());
                            cmd->SetComputeRootConstantBufferView(0, cb->GetGPUVirtualAddress());
                            cmd->SetComputeRootConstantBufferView(2, zeroConstants->GetGPUVirtualAddress());
                            cmd->SetComputeRootDescriptorTable(1, s_EngineHeap->GetGPUDescriptorHandleForHeapStart());
                            for (int pass = 0; pass < 2; pass++)
                            {
                                // Reacquire the histogram/PostB alias after a frame that didn't use either.
                                if (alias && pass == 1)
                                {
                                    arena.Activate(0, cmd);
                                    arena.Activate(1, cmd);
                                }
                                auto* out = pass ? s_PostB.Get() : s_PostA.Get();
                                E::Barrier(cmd, out, shader, ua);
                                cmd->SetPipelineState(pass ? resolve.Get() : composite.Get());
                                cmd->Dispatch((s_Width + 7) / 8, (s_Height + 7) / 8, 1);
                                E::Barrier(cmd, out, ua, shader);
                            }
                        }
                        auto* result = E::ExecuteBloom(cmd, 0, direct ? scene.Get() : s_PostB.Get(), depth.Get(),
                                                       mode != 3, mode != 3);
                        assert(result == s_PostA.Get());
                        E::CopyEffectResult(cmd, scene.Get(), depth.Get(), vel, result);
                        E::Barrier(cmd, scene.Get(), pixel, src);
                        CD3DX12_TEXTURE_COPY_LOCATION source(scene.Get(), 0), target(readback.Get(), fp);
                        cmd->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
                        E::Barrier(cmd, scene.Get(), src, pixel);
                        OK(cmd->Close());
                        ID3D12CommandList* batch[] = {cmd};
                        q->ExecuteCommandLists(1, batch);
                        OK(q->Signal(fence.Get(), ++signal));
                        OK(fence->SetEventOnCompletion(signal, nullptr));
                        unsigned char* mapped;
                        OK(readback->Map(0, nullptr, (void**)&mapped));
                        vector<unsigned char> data;
                        for (UINT y = 0; y < s_Height; y++)
                        {
                            auto* row = mapped + fp.Footprint.RowPitch * y;
                            data.insert(data.end(), row, row + s_Width * bpp);
                        }
                        readback->Unmap(0, nullptr);
                        if (extent.singleLevel)
                        {
                            tinyCases++;
                            for (size_t i = 0; i < data.size(); i += bpp)
                            {
                                if (memcmp(&data[i], expected, bpp) != 0)
                                {
                                    printf("Wrong one-mip bloom color at %ux%u HDR=%d direct=%d\n", s_Width, s_Height,
                                           hdr, direct);
                                    tinyFailures++;
                                    break;
                                }
                            }
                            continue;
                        }
                        if (!direct)
                        {
                            previous = std::move(data);
                            continue;
                        }
                        cases++;
                        pixels += s_Width * s_Height;
                        for (auto byte : data)
                        {
                            regularDigest = (regularDigest ^ byte) * 1099511628211ull;
                        }
                        bool someColor = false;
                        if (data != previous)
                        {
                            printf("Mismatch #%u hdr %d extent %ux%u mode %d\n", cases, hdr, s_Width, s_Height, mode);
                            mismatches++;
                        }
                        for (UINT i = 0; i < data.size(); i += bpp)
                        {
                            for (UINT c = 0; c < 3; c++)
                            {
                                float v =
                                    hdr ? XMConvertHalfToFloat(((unsigned short*)&data[i])[c]) : data[i + c] / 255.f;
                                if (!isfinite(v))
                                {
                                    nonfinite++;
                                }
                                someColor = someColor || v > 0;
                            }
                        }
                        if (!someColor)
                        {
                            zero++;
                        }
                    }
                }
            }
        }
    }
    UINT issues = 0;
    for (UINT64 i = 0; i < info->GetNumStoredMessages(); i++)
    {
        SIZE_T length = 0;
        info->GetMessage(i, nullptr, &length);
        vector<char> b(length);
        auto* m = (D3D12_MESSAGE*)b.data();
        OK(info->GetMessage(i, m, &length));
        if (m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
        {
            if (issues < 4)
            {
                printf("message %u: %s\n", m->ID, m->pDescription);
            }
            issues++;
        }
    }
    printf("WARP debug: %u comparisons %llu pixels mismatches=%u nonfinite=%u black=%u debugIssue=%u\n", cases, pixels,
           mismatches, nonfinite, zero, issues);
    printf("One-mip bloom: %u render cases, %u render/preview failures; regular digest=%016llx\n", tinyCases,
           tinyFailures, regularDigest);
    return mismatches || nonfinite || zero || issues || tinyFailures;
}

// Run via python tools/test_nrd_material_ids.py --warp from an x64 MSVC developer prompt.
// Exercise the actual renderer integration and restored NRD DXIL on WARP.
// No DXR hardware or temporal caches are needed. Only the application PSO cache,
// profiler and logging are replaced; all denoiser resources and dispatches are real.
#define NOMINMAX
#define RENDERINGPROJECT_USE_NRD 1
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>
#include <d3dx12.h>
#include <d3d12bufferstate.h>
#include <wrl/client.h>
#include <DirectXMath.h>
#include <DirectXPackedVector.h>
#include <cstdio>
#include <cstdarg>
#include <algorithm>
#include <vector>
#include <map>
#include <memory>
#include <array>
#include <string>
#include <string_view>
#include <cmath>
#include <cassert>
using Microsoft::WRL::ComPtr;
using namespace DirectX;
using namespace DirectX::PackedVector;
using namespace std;

namespace RenderProfiler
{
    struct ScopedEvent
    {
        ScopedEvent(const char*, void*) {}
    };
}

namespace PersistentPsoCache
{
    HRESULT Compute(ID3D12Device* d, const D3D12_COMPUTE_PIPELINE_STATE_DESC& p, ComPtr<ID3D12PipelineState>& out)
    {
        return d->CreateComputePipelineState(&p, IID_PPV_ARGS(&out));
    }

    HRESULT CreateRootSignature(ComPtr<ID3D12Device> d, UINT node, const void* data, SIZE_T size, REFIID iid,
                                void** out)
    {
        return d->CreateRootSignature(node, data, size, iid, out);
    }
}

bool IsStartupTimingEnabled()
{
    return false;
}

void WriteGraphicsLog(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
}

#include "nrddenoiser.cpp"
#define OK(x)                                                                                                          \
    do                                                                                                                 \
    {                                                                                                                  \
        HRESULT r = (x);                                                                                               \
        if (FAILED(r))                                                                                                 \
        {                                                                                                              \
            printf("FAIL %d %08x\n", __LINE__, unsigned(r));                                                           \
            exit(7);                                                                                                   \
        }                                                                                                              \
    } while (0)

int main()
{
    ComPtr<ID3D12Debug> debug;
    OK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
    debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> f;
    OK(CreateDXGIFactory1(IID_PPV_ARGS(&f)));
    ComPtr<IDXGIAdapter> a;
    OK(f->EnumWarpAdapter(IID_PPV_ARGS(&a)));
    ComPtr<ID3D12Device> d;
    OK(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d)));
    ComPtr<ID3D12InfoQueue> info;
    OK(d.As(&info));
    auto messages = [&]() {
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
        printf("WARP NRD debug issues: %u\n", issues);
        return issues;
    };
    const auto& lib = *nrd::GetLibraryDesc();
    printf("NRD %d.%d.%d normal=%d roughness=%d\n", lib.versionMajor, lib.versionMinor, lib.versionBuild,
           int(lib.normalEncoding), int(lib.roughnessEncoding));
    constexpr unsigned W = 96, H = 64;

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    ComPtr<ID3D12CommandQueue> q;
    OK(d->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&q)));
    ComPtr<ID3D12Fence> fence;
    OK(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    UINT64 signal = 0;
    ComPtr<ID3D12CommandAllocator> alloc;
    OK(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    ComPtr<ID3D12GraphicsCommandList> list;
    OK(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)));
    OK(list->Close());
    auto cmd = list.Get();
    constexpr auto pixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, dst = D3D12_RESOURCE_STATE_COPY_DEST,
                   src = D3D12_RESOURCE_STATE_COPY_SOURCE;
    auto barrier = [&](ID3D12Resource* resource, auto before, auto after) {
        auto tr = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        cmd->ResourceBarrier(1, &tr);
    };

    struct Slot
    {
        ComPtr<ID3D12Resource> image, transfer;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    };

    auto surface = [&](DXGI_FORMAT fmt, UINT width, bool get = false) {
        auto td = CD3DX12_RESOURCE_DESC::Tex2D(fmt, width, H, 1, 1);
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        Slot t;
        if (!get)
        {
            OK(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &td, pixel, nullptr, IID_PPV_ARGS(&t.image)));
        }
        UINT64 bytes = 0;
        d->GetCopyableFootprints(&td, 0, 1, 0, &t.fp, nullptr, nullptr, &bytes);
        auto bd = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        auto up = CD3DX12_HEAP_PROPERTIES(get ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_UPLOAD);
        OK(d->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, get ? dst : D3D12_RESOURCE_STATE_GENERIC_READ,
                                      nullptr, IID_PPV_ARGS(&t.transfer)));
        return t;
    };
    auto put = [&](Slot& t, auto fn) {
        char* ptr;
        OK(t.transfer->Map(0, nullptr, (void**)&ptr));
        for (UINT y = 0; y < H; y++)
        {
            for (UINT x = 0; x < t.fp.Footprint.Width; x++)
            {
                fn(ptr + y * t.fp.Footprint.RowPitch, x, y);
            }
        }
        t.transfer->Unmap(0, nullptr);
        barrier(t.image.Get(), pixel, dst);
        CD3DX12_TEXTURE_COPY_LOCATION target(t.image.Get(), 0), source(t.transfer.Get(), t.fp);
        cmd->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
        barrier(t.image.Get(), dst, pixel);
    };
    auto mv = surface(DXGI_FORMAT_R16G16_FLOAT, W), normal = surface(DXGI_FORMAT_R10G10B10A2_UNORM, W),
         viewz = surface(DXGI_FORMAT_R32_FLOAT, W);
    auto read = surface(DXGI_FORMAT_R16G16B16A16_FLOAT, W, true);
    unsigned invalid = 0;
    for (bool cb : {false, true})
    {
        auto noisy = surface(DXGI_FORMAT_R16G16B16A16_FLOAT, cb ? W / 2 : W);
        NrdInputs inputs = {{mv.image.Get()}, {normal.image.Get()}, {viewz.image.Get()}, {noisy.image.Get()}};
        NrdDenoiser den;
        if (!den.Initialize(d.Get(), cb ? NrdSignal::SpecularCheckerboard : NrdSignal::Specular, W, H))
        {
            messages();
            return 5;
        }
        NrdFrame frame;
        frame.StableProfile = true;
        XMStoreFloat4x4(&frame.View, XMMatrixIdentity());
        XMStoreFloat4x4(&frame.Projection, XMMatrixPerspectiveFovLH(XM_PI / 3.f, float(W) / H, .1f, 1000.f));
        frame.PreviousView = frame.View;
        frame.PreviousProjection = frame.Projection;
        // 0 = static coincident edge, 1 = moving coincident edge, 2 = uniform signal
        // with a receiver boundary, 3 = moving reflection on a single receiver (negative control).
        for (int mode = 0; mode < 4; mode++)
        {
            const bool on = NrdDenoiser::UseSpecularMaterialIds();
            uint64_t hash = 14695981039346656037ull;
            double edge = 0, interior = 0, jitter = 0, bias = 0;
            unsigned edgeCount = 0, flatCount = 0;
            vector<float> history(W * H);
            for (unsigned t = 0; t < 32; t++)
            {
                frame.Sequence = t;
                frame.FrameIndex = t % 3;
                frame.ResetHistory = (t == 0);
                OK(alloc->Reset());
                OK(cmd->Reset(alloc.Get(), nullptr));
                bool moving = mode == 1 || mode == 3;
                unsigned split = moving ? 40 + (t % 16) : 48;
                auto truth = [&](unsigned x) {
                    return mode == 2 ? 1.f : (x < split ? .18f : 3.5f);
                };
                auto noisyY = [&](unsigned x, unsigned y) {
                    unsigned h = (x + y * W + t * W * H + 37) * 0x85ebca6bu;
                    h ^= h >> 13;
                    h *= 0xc2b2ae35u;
                    h ^= h >> 16;
                    return truth(x) * (.5f + float(h & 65535u) / 65535.f);
                };
                put(mv, [&](char* p, UINT x, UINT) {
                    ((UINT*)p)[x] = 0;
                });
                put(viewz, [&](char* p, UINT x, UINT) {
                    ((float*)p)[x] = 5.f;
                });
                put(normal, [&](char* p, UINT x, UINT) {
                    UINT id = on && mode != 3 && x >= split ? 1 : 0;
                    // N=(0,0,-1), roughness=.35; SDK NRD_NORMAL_ENCODING=2, linear roughness.
                    ((UINT*)p)[x] = 512u | 512u << 10 | 332u << 20 | (id << 30);
                });
                put(noisy, [&](char* p, UINT x, UINT y) {
                    // Match ReflectionColumnParity and REBLUR's specular WHITE checkerboard.
                    const unsigned sx = cb ? x * 2 + ((y + t) & 1) : x;
                    // Grayscale inputs give YCoCg = (Y, 0, 0); normalized hit distance remains fixed.
                    auto* px = (unsigned short*)p + x * 4;
                    px[0] = XMConvertFloatToHalf(noisyY(sx, y));
                    px[1] = px[2] = 0;
                    px[3] = XMConvertFloatToHalf(.4f);
                });
                if (!den.Execute(cmd, inputs, frame))
                {
                    messages();
                    return 6;
                }
                auto* out = den.GetOutput();
                barrier(out, pixel, src);
                CD3DX12_TEXTURE_COPY_LOCATION from(out, 0), to(read.transfer.Get(), read.fp);
                cmd->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
                barrier(out, src, pixel);
                if (FAILED(cmd->Close()))
                {
                    messages();
                    return 8;
                };
                ID3D12CommandList* batch[] = {cmd};
                q->ExecuteCommandLists(1, batch);
                OK(q->Signal(fence.Get(), ++signal));
                OK(fence->SetEventOnCompletion(signal, nullptr));
                char* data;
                OK(read.transfer->Map(0, nullptr, (void**)&data));
                for (UINT y = 0; y < H; y++)
                {
                    for (UINT byte = 0; byte < W * 8; byte++)
                    {
                        hash ^= (unsigned char)data[y * read.fp.Footprint.RowPitch + byte];
                        hash *= 1099511628211ull;
                    }
                }
                // Exclude border effects. Discard the first eight frames, then measure
                // a six-pixel strip around the edge and far-interior temporal variation.
                for (UINT y = 8; y < H - 8; y++)
                {
                    for (UINT x = 8; x < W - 8; x++)
                    {
                        auto* px = (unsigned short*)(data + read.fp.Footprint.RowPitch * y) + x * 4;
                        float yval = XMConvertHalfToFloat(px[0]);
                        if (!isfinite(yval) || yval < 0)
                        {
                            ++invalid;
                        }
                        if (t >= 8)
                        {
                            float diff = yval - truth(x);
                            if (x + 3 >= split && x < split + 3)
                            {
                                edge += abs(diff);
                                bias += diff * (x < split ? 1 : -1);
                                edgeCount++;
                            }
                            if (x + 11 < split || x >= split + 11)
                            {
                                interior += diff * diff;
                                jitter += abs(yval - history[y * W + x]);
                                flatCount++;
                            }
                        }
                        history[y * W + x] = yval;
                    }
                }
                read.transfer->Unmap(0, nullptr);
            }
            printf("hash=%llx ", hash);
            printf("cb=%d mode=%d ids=%d mae=%.6f signed=%.6f interiorRMSE=%.6f temporalMAE=%.6f\n", cb, mode, on,
                   edge / edgeCount, bias / edgeCount, sqrt(interior / flatCount), jitter / flatCount);
            fflush(stdout);
        }
    }
    printf("invalid=%u\n", invalid);
    return messages() || invalid;
}

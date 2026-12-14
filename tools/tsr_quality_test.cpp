// Standalone Custom TSR test (VS x64 developer prompt, DXC on PATH):
//   dxc -E main -T cs_6_5 -O3 shader/hlsl/TemporalUpscaleCS.hlsl -Fo tsr.cso
//   cl /O2 /EHsc /std:c++20 tools/tsr_quality_test.cpp d3d12.lib dxgi.lib
//   tsr_quality_test.exe tsr.cso
// Runs the production resolve on software D3D12 WARP. Not a performance benchmark.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>
using Microsoft::WRL::ComPtr;
using Texture = ComPtr<ID3D12Resource>;

static void Check(HRESULT hr, int line)
{
    if (FAILED(hr))
    {
        std::fprintf(stderr, "Line %d: HRESULT %08x\n", line, unsigned(hr));
        std::exit(2);
    }
}

#define CHECK(call) Check((call), __LINE__)

struct Pixel
{
    float r, g, b, a;
};

struct Constants
{
    Pixel extent, jitter, parameters;
    float current[16], previous[16];
    Pixel reconstruction;
};

struct Warp
{
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    ComPtr<ID3D12Fence> fence;
    UINT64 serial = 0;
    HANDLE done = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    explicit Warp(const char* path)
    {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        CHECK(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)));
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&list)));
        CHECK(list->Close());
        CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));

        D3D12_DESCRIPTOR_RANGE ranges[] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 8, 0, 0, 0},
                                           {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 0, 0, 8}};
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, sizeof(Constants) / 4};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {2, ranges};
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxAnisotropy = 1;
        D3D12_ROOT_SIGNATURE_DESC desc{2, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob;
        CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
        CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
        std::ifstream file(path, std::ios::binary);
        std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
        if (bytes.empty())
        {
            std::exit(3);
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = root.Get();
        pipeline.CS = {bytes.data(), bytes.size()};
        CHECK(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&pso)));
    }

    ~Warp()
    {
        CloseHandle(done);
    }

    Texture resource(UINT width, UINT height, DXGI_FORMAT format, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state)
    {
        const bool texture = format != DXGI_FORMAT_UNKNOWN;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = texture ? D3D12_RESOURCE_DIMENSION_TEXTURE2D : D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Layout = texture ? D3D12_TEXTURE_LAYOUT_UNKNOWN : D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        desc.Format = format;
        desc.Flags = texture ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
        Texture result;
        CHECK(
            device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&result)));
        return result;
    }

    void barrier(const Texture& tex, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
    {
        D3D12_RESOURCE_BARRIER transition{};
        transition.Transition = {tex.Get(), 0, from, to};
        list->ResourceBarrier(1, &transition);
    }

    void submit()
    {
        CHECK(list->Close());
        ID3D12CommandList* lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK(queue->Signal(fence.Get(), ++serial));
        CHECK(fence->SetEventOnCompletion(serial, done));
        if (WaitForSingleObject(done, 60000) != WAIT_OBJECT_0)
        {
            std::fprintf(stderr, "Timeout waiting for WARP submission %llu\n", serial);
            std::exit(4);
        }
        CHECK(device->GetDeviceRemovedReason());
    }
};

static float halton(int phase, int base)
{
    float n = 0, f = 1;
    for (; phase; phase /= base)
    {
        f /= base;
        n += f * (phase % base);
    }
    return n - .5f;
}

struct Metrics
{
    double error = 0, flicker = 0, mean = 0, count = 0;
    float overshoot = 0, exposed = 0, stale = 0, maxDepthError = 0;
    std::array<float, 8> ridgeCoverage{};
};

enum Pattern
{
    Edge,
    Line,
    Moving,
    Checker,
    TiltedPlane,
    ThinRidge
};

enum class TestWindow
{
    Standard,
    OddStartup,
    OddSettled
};

static Metrics measure(Warp& gpu, UINT scale, Pattern kind, TestWindow window = TestWindow::Standard)
{
    constexpr UINT iw = 21, ih = 15; // Deliberately include partial dispatch groups.
    // At 50% the engine rounds a 41x29 display up to the same 21x15 inputs as 42x30.
    const bool oddOutput = window != TestWindow::Standard;
    const UINT w = iw * scale - UINT(oddOutput), h = ih * scale - UINT(oddOutput);
    const float sx = float(w) / iw, sy = float(h) / ih;
    constexpr auto srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto rgb = DXGI_FORMAT_R32G32B32A32_FLOAT;
    constexpr auto z = DXGI_FORMAT_R32_FLOAT;
    auto make = [&](DXGI_FORMAT format, bool input = false) {
        return gpu.resource(input ? iw : w, input ? ih : h, format, D3D12_HEAP_TYPE_DEFAULT, srv);
    };
    Texture inputs[]{make(rgb, true), make(z, true), make(rgb, true)};
    Texture history[2][3];
    for (auto& set : history)
    {
        set[0] = make(rgb);
        set[1] = make(z);
        set[2] = make(DXGI_FORMAT_R16G16_FLOAT);
    }
    const UINT stride = ((w * sizeof(Pixel) + 255) / 256) * 256;
    const UINT slice = ((stride * ih + 511) / 512) * 512;
    auto upload =
        gpu.resource(3 * slice, 1, DXGI_FORMAT_UNKNOWN, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto read =
        gpu.resource(stride * h, 1, DXGI_FORMAT_UNKNOWN, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    ComPtr<ID3D12DescriptorHeap> heap;
    D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 22,
                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    CHECK(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)));
    const UINT inc = gpu.device->GetDescriptorHandleIncrementSize(desc.Type);
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    for (int i = 0; i < 2; ++i)
    {
        for (const auto& t :
             {inputs[0], inputs[1], inputs[2], history[i][0], history[i][1], inputs[1], history[i][2], inputs[0]})
        {
            gpu.device->CreateShaderResourceView(t.Get(), nullptr, cpu);
            cpu.ptr += inc;
        }
        for (const auto& t : history[i ^ 1])
        {
            gpu.device->CreateUnorderedAccessView(t.Get(), nullptr, nullptr, cpu);
            cpu.ptr += inc;
        }
    }

    Constants c{};
    c.extent = {float(iw), float(ih), float(w), float(h)};
    c.reconstruction = {1, 1, 0, 0};
    for (int j = 0; j < 16; j += 5)
    {
        c.current[j] = c.previous[j] = 1;
    }
    std::vector<float> previous(w * h);
    Metrics m{};
    const float upscale = std::max(sx, sy);
    const int phaseCount = int(8 * upscale * upscale);
    // Include frames 1..2N-1 in the startup delta, not the first frame against a fictitious black image.
    const int warmup = window == TestWindow::Standard     ? phaseCount
                       : window == TestWindow::OddStartup ? 1
                                                         : 2 * phaseCount;
    const int end = window == TestWindow::OddStartup ? 2 * phaseCount : warmup + 32;
    constexpr float lo = .1f, hi = .9f;
    // Reverse-Z depth is affine over a triangle. Both slopes are below the plane-fit threshold.
    const auto planeDepth = [](float x, float y) { return .01f + .00085f * x + .00068f * y; };
    // After the measured sequence remove the line. The top half changes depth immediately;
    // the bottom half keeps the same plane to catch stale color on a static surface.
    const int lastFrame = kind == ThinRidge ? int(m.ridgeCoverage.size()) - 1
                          : kind == TiltedPlane ? end - 1
                                                : end + 16;
    for (int frame = 0; frame <= lastFrame; ++frame)
    {
        const int phase = frame % phaseCount + 1;
        c.jitter = {halton(phase, 2) / iw, halton(phase, 3) / ih, c.jitter.r, c.jitter.g};
        if (kind == ThinRidge)
        {
            // Isolate a single observation of a one-texel foreground ridge between missed samples.
            c.jitter = {};
        }
        c.parameters = {frame > 0 ? 1.f : 0.f, 0, 1, 1};
        const float speed = kind == Moving ? .75f : 0.f;
        const float offset = speed * (frame - warmup - 16);
        const auto distance = [&](float x, float y) {
            return (x - w * .5f - .61f * (y - h * .5f) - offset) * .8537f;
        };
        const auto covered = [&](float x, float y) {
            if (kind == ThinRidge)
            {
                return frame == 1 && std::abs(x - w * .5f) < .5f;
            }
            if (kind == Checker)
            {
                return ((int(std::floor(x / 3)) + int(std::floor(y / 3))) & 1) != 0;
            }
            const float d = distance(x, y);
            return kind == Edge ? d > 0 : std::abs(d) < .5f;
        };
        char* data;
        CHECK(upload->Map(0, nullptr, (void**)&data));
        for (UINT y = 0; y < ih; ++y)
        {
            for (UINT x = 0; x < iw; ++x)
            {
                const bool hit = frame < end &&
                                 covered((x + .5f) * sx - c.jitter.r * w, (y + .5f) * sy - c.jitter.g * h);
                const float color = hit ? hi : lo;
                reinterpret_cast<Pixel*>(data + y * stride)[x] = {color, color, color, 1};
                reinterpret_cast<float*>(data + slice + y * stride)[x] =
                    frame >= end && y < ih / 2 ? .05f : (hit && (kind == Moving || kind == ThinRidge) ? .7f : .3f);
                if (kind == TiltedPlane)
                {
                    reinterpret_cast<float*>(data + slice + y * stride)[x] =
                        planeDepth(x + .5f - c.jitter.r * iw, y + .5f - c.jitter.g * ih);
                }
                reinterpret_cast<Pixel*>(data + slice * 2 + y * stride)[x] = {
                    0, 0, c.jitter.r - c.jitter.b + (hit ? speed / w : 0.f), c.jitter.g - c.jitter.a};
            }
        }
        upload->Unmap(0, nullptr);
        auto* list = gpu.list.Get();
        CHECK(gpu.allocator->Reset());
        CHECK(list->Reset(gpu.allocator.Get(), gpu.pso.Get()));
        for (UINT j = 0; j < 3; ++j)
        {
            D3D12_TEXTURE_COPY_LOCATION dst{inputs[j].Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
            D3D12_TEXTURE_COPY_LOCATION src{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
            src.PlacedFootprint = {j * slice, {j == 1 ? z : rgb, iw, ih, 1, stride}};
            gpu.barrier(inputs[j], srv, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            gpu.barrier(inputs[j], D3D12_RESOURCE_STATE_COPY_DEST, srv);
        }
        auto& output = history[(frame & 1) ^ 1];
        for (auto& t : output)
        {
            gpu.barrier(t, srv, uav);
        }
        ID3D12DescriptorHeap* heaps[]{heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(gpu.root.Get());
        list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
        auto table = heap->GetGPUDescriptorHandleForHeapStart();
        table.ptr += (frame & 1) * 11 * inc;
        list->SetComputeRootDescriptorTable(1, table);
        list->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        for (auto& t : output)
        {
            gpu.barrier(t, uav, srv);
        }
        if (kind != ThinRidge && frame < warmup - 1)
        {
            gpu.submit();
            continue;
        }
        const auto& result = output[kind == TiltedPlane ? 1 : 0];
        D3D12_TEXTURE_COPY_LOCATION src{result.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
        D3D12_TEXTURE_COPY_LOCATION dst{read.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
        dst.PlacedFootprint = {0, {kind == TiltedPlane ? z : rgb, w, h, 1, stride}};
        gpu.barrier(result, srv, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        gpu.barrier(result, D3D12_RESOURCE_STATE_COPY_SOURCE, srv);
        gpu.submit();

        CHECK(read->Map(0, nullptr, (void**)&data));
        for (UINT y = 0; y < h; ++y)
        {
            for (UINT x = 0; x < w; ++x)
            {
                if (kind == TiltedPlane)
                {
                    // Include all four borders, where jitter can move the address outside the input.
                    const float actual = reinterpret_cast<float*>(data + y * stride)[x];
                    if (!std::isfinite(actual))
                    {
                        std::exit(5);
                    }
                    const float expected = planeDepth((x + .5f) / sx, (y + .5f) / sy);
                    m.maxDepthError = std::max(m.maxDepthError, std::abs(actual - expected));
                    m.count++;
                    continue;
                }
                float value = (reinterpret_cast<Pixel*>(data + y * stride)[x].r - lo) / (hi - lo);
                if (!std::isfinite(value))
                {
                    std::exit(5);
                }
                if (kind == ThinRidge)
                {
                    if (x == w / 2 && y == h / 2)
                    {
                        m.ridgeCoverage[frame] = value;
                        m.count++;
                    }
                    continue;
                }
                if (frame >= end)
                {
                    if (frame == end && y < (ih / 2 - 1) * scale)
                    {
                        m.exposed = std::max(m.exposed, std::abs(value));
                    }
                    if (frame == end + 16)
                    {
                        m.stale = std::max(m.stale, std::abs(value));
                    }
                    continue;
                }
                auto& last = previous[y * w + x];
                const bool inPattern = kind == Checker ? x >= scale && x + scale < w
                                                        : std::abs(distance(x + .5f, y + .5f)) <= 2.5f;
                if (frame >= warmup && inPattern && y >= scale && y + scale < h)
                {
                    // Reference coverage of one display pixel from a 16x16 supersampled grid.
                    float ref = 0;
                    for (int j = 0; j < 16; ++j)
                    {
                        for (int i = 0; i < 16; ++i)
                        {
                            ref += covered(x + (i + .5f) / 16, y + (j + .5f) / 16) ? 1.f / 256 : 0;
                        }
                    }
                    m.error += (value - ref) * (value - ref);
                    m.flicker += (value - last) * (value - last);
                    m.mean += value;
                    m.overshoot = std::max({m.overshoot, -value, value - 1});
                    m.count++;
                }
                last = value;
            }
        }
        read->Unmap(0, nullptr);
    }
    m.error = std::sqrt(m.error / m.count);
    m.flicker = std::sqrt(m.flicker / m.count);
    m.mean /= m.count;
    return m;
}

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 1;
    }
    Warp gpu(argv[1]);
    bool pass = true;
    for (UINT scale : {2, 3, 4, 5})
    {
        for (auto kind : {Edge, Line, Moving})
        {
            Metrics m = measure(gpu, scale, kind);
            printf("x%u %s RMSE %.6f frameDelta %.6f mean %.6f overshoot %.6f exposed %.6f stale %.6f\n", scale,
                   kind == Edge   ? "edge"
                   : kind == Line ? "line"
                                  : "move",
                   m.error, m.flicker, m.mean, m.overshoot, m.exposed, m.stale);
            // Bound both average detail and temporal error: erasing a line would otherwise pass a flicker check.
            // New depth: reject immediately. Same depth: the GI noise allowance is nonzero;
            // after 16 frames the residual must be below one 8-bit level.
            pass &= m.count > 0 && m.exposed < .0001 && m.stale < 1.0 / 255;
            if (kind == Moving)
            {
                pass &= m.error < std::array{.22, .29, .37, .39}[scale - 2];
            }
            else if (kind == Edge)
            {
                pass &= m.error < .070 && m.flicker < .014 && m.overshoot < .015;
            }
            else
            {
                pass &= m.error < std::array{.065, .075, .085, .096}[scale - 2] &&
                        m.flicker < std::array{.006, .0045, .0085, .012}[scale - 2] && m.mean > .17 && m.mean < .23 &&
                        m.overshoot < .020;
            }
        }
    }
    for (auto kind : {Line, Checker})
    {
        const Metrics startup = measure(gpu, 2, kind, TestWindow::OddStartup);
        const Metrics settled = measure(gpu, 2, kind, TestWindow::OddSettled);
        printf("50%% odd %s startup RMSE %.6f delta %.6f settled RMSE %.6f delta %.6f mean %.6f "
               "exposed %.6f stale %.6f\n",
               kind == Line ? "line" : "checker", startup.error, startup.flicker, settled.error, settled.flicker,
               settled.mean, settled.exposed, settled.stale);
        // Convergence after a reset can move faster than the settled reconstruction. Bound both windows.
        pass &= startup.count > 0 && startup.error < (kind == Line ? .14 : .23);
        pass &= startup.flicker < (kind == Line ? .04 : .05);
        pass &= settled.count > 0 && settled.exposed < .0001 && settled.stale < 1.0 / 255;
        pass &= settled.flicker < (kind == Line ? .006 : .007);
        pass &= (kind == Line ? settled.error < .09 && settled.mean > .17 && settled.mean < .23 : settled.error < .2);
    }
    const Metrics plane = measure(gpu, 2, TiltedPlane);
    printf("x2 tilted plane max depth error %.9g\n", plane.maxDepthError);
    pass &= plane.count > 0 && plane.maxDepthError < 2e-7f;
    const auto ridge = measure(gpu, 2, ThinRidge).ridgeCoverage;
    printf("x2 thin foreground observed %.6f retained %.6f expired %.6f\n", ridge[1], ridge[2], ridge.back());
    // A new ridge blends over its old background. Misses retain 80% until the marker expires.
    pass &= std::abs(ridge[0]) < .0001f && ridge[1] > .01f && ridge[1] < .5f;
    for (std::size_t i = 2; i + 1 < ridge.size(); ++i)
    {
        pass &= std::abs(ridge[i] - .8f * ridge[i - 1]) < .0001f;
    }
    pass &= std::abs(ridge.back()) < 1.f / 255;
    return pass ? 0 : 1;
}

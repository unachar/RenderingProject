#pragma once
#include "../cachepaths.h"
#include "../cachefile.h"
#include "graphicslog.h"
#include "pch.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>

// CachedPSO はドライバーが検証するヒント。拒否されたらバイナリなしで再試行する。
class PersistentPsoCache final
{
    // {6F1C4A52-3B7E-4D21-9A0C-5E8B2D7F1A93}：ルートシグネチャのシリアライズ済みバイト列の FNV-1a ハッシュ
    static constexpr GUID kRootSignatureHashGuid = {
        0x6f1c4a52, 0x3b7e, 0x4d21, {0x9a, 0x0c, 0x5e, 0x8b, 0x2d, 0x7f, 0x1a, 0x93}};

    static ID3D12Device* AsDevice(ID3D12Device* device)
    {
        return device;
    }

    template <class T> static ID3D12Device* AsDevice(const ComPtr<T>& device)
    {
        return device.Get();
    }

    struct Key
    {
        uint64_t Value = 1469598103934665603ull;

        void Add(const void* data, size_t size)
        {
            const auto* bytes = static_cast<const unsigned char*>(data);
            if (bytes)
            {
                for (size_t i = 0; i < size; ++i)
                {
                    Value ^= bytes[i];
                    Value *= 1099511628211ull;
                }
            }
            Value ^= size;
        }

        template <class T> void Add(const T& data)
        {
            Add(&data, sizeof(data));
        }

        void Text(const char* text)
        {
            Add(text, text ? strlen(text) : 0);
        }

        // ルートシグネチャはオブジェクトから中身を取り出せないため、作成時に付けた内容ハッシュ
        // （CreateRootSignature 参照）を使う。タグのないものは区別できないので目印だけ混ぜる。
        void Root(ID3D12RootSignature* root)
        {
            uint64_t hash = 0;
            UINT size = sizeof(hash);
            if (root && SUCCEEDED(root->GetPrivateData(kRootSignatureHashGuid, &size, &hash)) && size == sizeof(hash))
            {
                Text("root");
                Add(hash);
            }
            else
            {
                Text(root ? "root-untagged" : "root-none");
            }
        }

        void Blend(const D3D12_BLEND_DESC& state)
        {
            Add(state.AlphaToCoverageEnable);
            Add(state.IndependentBlendEnable);
            for (const auto& target : state.RenderTarget)
            {
                Add(target.BlendEnable);
                Add(target.LogicOpEnable);
                Add(target.SrcBlend);
                Add(target.DestBlend);
                Add(target.BlendOp);
                Add(target.SrcBlendAlpha);
                Add(target.DestBlendAlpha);
                Add(target.BlendOpAlpha);
                Add(target.LogicOp);
                Add(target.RenderTargetWriteMask);
            }
        }

        void DepthStencil(const D3D12_DEPTH_STENCIL_DESC& state)
        {
            Add(state.DepthEnable);
            Add(state.DepthWriteMask);
            Add(state.DepthFunc);
            Add(state.StencilEnable);
            Add(state.StencilReadMask);
            Add(state.StencilWriteMask);
            for (const auto& face : {state.FrontFace, state.BackFace})
            {
                Add(face.StencilFailOp);
                Add(face.StencilDepthFailOp);
                Add(face.StencilPassOp);
                Add(face.StencilFunc);
            }
        }
    };

    static inline ComPtr<ID3D12ShaderCacheSession1> s_PsdbSession;
    static inline ID3D12Device* s_PsdbDevice = nullptr;

    template <typename T, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE SubobjectType>
    struct alignas(void*) StreamSubobject
    {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type = SubobjectType;
        T Value{};
    };

    static D3D12_SHADER_CACHE_SESSION_SUBOBJECT_DESC BuildPsdbSubobject()
    {
        D3D12_SHADER_CACHE_SESSION_SUBOBJECT_DESC desc{};
        desc.pSession = s_PsdbSession.Get();
        desc.Flags = D3D12_SHADER_CACHE_SESSION_SUBOBJECT_FLAG_NONE;
        return desc;
    }

    using PsdbSubobject =
        StreamSubobject<D3D12_SHADER_CACHE_SESSION_SUBOBJECT_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PSDB>;

    using FlagsSubobject = StreamSubobject<D3D12_PIPELINE_STATE_FLAGS, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS>;

    // メッシュシェーダーのストリームはフラグのサブオブジェクトを持たないため、ここで足す（s_ExtraFlags 用）。
    template <class Stream> struct MeshPsdbStream
    {
        Stream Base;
        FlagsSubobject Flags;
        PsdbSubobject Psdb;
    };

    template <class Stream> struct MeshFlagsStream
    {
        Stream Base;
        FlagsSubobject Flags;
    };

    // 全 PSO に付けるフラグ。クラスター化ジオメトリ（RT Clusters）を含む TLAS を SM 6.9 未満の
    // RayQuery でトレースするには、PSO に RAYQUERY_ALLOW_CLUSTERED_GEOMETRY_ON_PRE_SM69_SHADERS が要る。
    // どの PSO がトレースするかを個別に管理せず、有効時は一律に付ける（PSO 生成前に設定すること）。
    static inline D3D12_PIPELINE_STATE_FLAGS s_ExtraFlags = D3D12_PIPELINE_STATE_FLAG_NONE;

    struct GraphicsPsdbStream
    {
        StreamSubobject<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> RootSignature;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS> VS;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS> PS;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS> DS;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS> HS;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS> GS;
        StreamSubobject<D3D12_STREAM_OUTPUT_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT> StreamOutput;
        StreamSubobject<D3D12_BLEND_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND> Blend;
        StreamSubobject<UINT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK> SampleMask;
        StreamSubobject<D3D12_RASTERIZER_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER> Rasterizer;
        StreamSubobject<D3D12_DEPTH_STENCIL_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL> DepthStencil;
        StreamSubobject<D3D12_INPUT_LAYOUT_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT> InputLayout;
        StreamSubobject<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE>
            IbStripCutValue;
        StreamSubobject<D3D12_PRIMITIVE_TOPOLOGY_TYPE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY> Topology;
        StreamSubobject<D3D12_RT_FORMAT_ARRAY, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS> RenderTargets;
        StreamSubobject<DXGI_FORMAT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT> DepthFormat;
        StreamSubobject<DXGI_SAMPLE_DESC, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC> SampleDesc;
        StreamSubobject<UINT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK> NodeMask;
        StreamSubobject<D3D12_PIPELINE_STATE_FLAGS, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS> Flags;
        PsdbSubobject Psdb;
    };

    struct ComputePsdbStream
    {
        StreamSubobject<ID3D12RootSignature*, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE> RootSignature;
        StreamSubobject<D3D12_SHADER_BYTECODE, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS> CS;
        StreamSubobject<UINT, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK> NodeMask;
        StreamSubobject<D3D12_PIPELINE_STATE_FLAGS, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS> Flags;
        PsdbSubobject Psdb;
    };

    // 起動時間の記録（DX12_STARTUP_TIMING=1）用。ドライバーでのコンパイルが起動の待ち時間になりやすい。
    static void LogTiming(const char* outcome, uint64_t key, std::chrono::steady_clock::time_point startTime)
    {
        if (IsStartupTimingEnabled())
        {
            const double milliseconds =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
            WriteGraphicsLog("PSO %s %.1f ms %016llx\n", outcome, milliseconds, static_cast<unsigned long long>(key));
        }
    }

    // 共有する状態はなく、キャッシュファイルの書き込みはスレッドごとの一時ファイル → 置換なので、
    // 複数スレッドから同時に呼べる（ドライバーでのコンパイルを並列に進められるよう、全体のロックは取らない）。
    template <class Fn> static HRESULT Create(ID3D12Device* device, Key key, ComPtr<ID3D12PipelineState>& pso, Fn fn)
    {
        const auto startTime = std::chrono::steady_clock::now();
        key.Add(device->GetAdapterLuid());
        // ルートシグネチャ・固定機能の変更はシェーダーのバイト列から分からず、古いキャッシュが
        // CACHEDBLOBDESCMISMATCH を起こす。実行ファイルの更新時刻をキーに混ぜ、ビルドごとに作り直す
        static const uint64_t buildStamp = [] {
            wchar_t modulePath[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, modulePath, MAX_PATH) == 0)
            {
                return uint64_t{0};
            }
            std::error_code error;
            const auto time = std::filesystem::last_write_time(modulePath, error);
            return error ? uint64_t{0} : static_cast<uint64_t>(time.time_since_epoch().count());
        }();
        //TMP key.Add(buildStamp);
        std::ostringstream name;
        name << std::hex << key.Value << ".pso";
        const auto path = CachePaths::Directory("Pso") / name.str();
        std::vector<char> data;
        CacheFile::Load(path, data, 64 * 1024 * 1024);
        HRESULT hr = fn(data.empty() ? nullptr : data.data(), data.size());
        if (SUCCEEDED(hr) && !data.empty())
        {
            // A driver-accepted cache entry is already complete. Avoid exporting
            // and rewriting the same potentially large blob on every launch.
            LogTiming("cache-hit", key.Value, startTime);
            return hr;
        }
        const bool rejected = FAILED(hr) && !data.empty();
        if (rejected)
        {
            hr = fn(nullptr, 0);
        }
        if (FAILED(hr))
        {
            LogTiming("failed", key.Value, startTime);
            return hr;
        }
        try
        {
            ComPtr<ID3DBlob> blob;
            if (SUCCEEDED(pso->GetCachedBlob(&blob)) && blob)
            {
                CacheFile::Store(path, {static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize()});
            }
        }
        catch (...)
        {
        }
        if (rejected)
        {
            LogTiming("rejected-compiled", key.Value, startTime);
        }
        else
        {
            LogTiming("compiled", key.Value, startTime);
        }
        return hr;
    }

  public:
    // RT Clusters（D3D12 標準のクラスター化ジオメトリ）を使う場合に、PSO 生成より前に呼ぶ。
    static void SetAllowClusteredRayQuery(bool allow)
    {
        s_ExtraFlags = allow ? D3D12_PIPELINE_STATE_FLAG_RAYQUERY_ALLOW_CLUSTERED_GEOMETRY_ON_PRE_SM69_SHADERS
                             : D3D12_PIPELINE_STATE_FLAG_NONE;
    }

    static bool AllowsClusteredRayQuery()
    {
        return (s_ExtraFlags & D3D12_PIPELINE_STATE_FLAG_RAYQUERY_ALLOW_CLUSTERED_GEOMETRY_ON_PRE_SM69_SHADERS) != 0;
    }

    // ID3D12Device::CreateRootSignature と同じ引数で作成し、内容ハッシュを private data として付ける。
    // PSO キャッシュのキーにルートシグネチャを含め、同じシェーダーで別のルートシグネチャを使う PSO が
    // 互いのキャッシュを読んで拒否される（毎回の再生成になる）のを防ぐ。
    template <class DevicePtr>
    static HRESULT CreateRootSignature(const DevicePtr& devicePtr, UINT nodeMask, const void* blob, SIZE_T size,
                                       REFIID riid, void** output)
    {
        ID3D12Device* device = AsDevice(devicePtr);
        if (!device || !output)
        {
            return E_POINTER;
        }
        const HRESULT hr = device->CreateRootSignature(nodeMask, blob, size, riid, output);
        if (SUCCEEDED(hr) && *output)
        {
            ComPtr<ID3D12RootSignature> root;
            if (SUCCEEDED(static_cast<IUnknown*>(*output)->QueryInterface(IID_PPV_ARGS(&root))))
            {
                Key hash;
                hash.Add(blob, size);
                root->SetPrivateData(kRootSignatureHashGuid, sizeof(hash.Value), &hash.Value);
            }
        }
        return hr;
    }

    // デバイス共通の Explicit PSDB セッションを初期化する（対応環境では全パイプライン生成で自動共有）。
    static bool InitializePsdb(ID3D12Device* device)
    {
        ShutdownPsdb();
        if (!device)
        {
            return false;
        }
        D3D12_FEATURE_DATA_EXPLICIT_PSDBS explicitPsdbs{};
        if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_EXPLICIT_PSDBS, &explicitPsdbs, sizeof(explicitPsdbs))) ||
            !explicitPsdbs.ExplicitPsdbsSupported)
        {
            return false;
        }
        ComPtr<ID3D12Device16> device16;
        if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device16))) || !device16)
        {
            return false;
        }
        const auto cacheDir = CachePaths::Directory("Psdb");
        std::error_code dirError;
        std::filesystem::create_directories(cacheDir, dirError);
        const std::wstring cacheDirWide = cacheDir.wstring();

        // アプリ固有の固定 GUID でディスク上の PSDB データベースを識別する。
        static constexpr GUID kDefaultPsdbGuid = {
            0x6a9d2f41, 0x8e7c, 0x4b32, {0x9d, 0x15, 0x73, 0x4a, 0xc2, 0x1b, 0xe8, 0x09}};
        D3D12_SHADER_CACHE_SESSION_DESC1 desc{};
        desc.Mode = D3D12_SHADER_CACHE_MODE_DISK;
        desc.Disk.Identifier = kDefaultPsdbGuid;
        desc.Disk.Flags = D3D12_SHADER_CACHE_FLAG_DRIVER_VERSIONED | D3D12_SHADER_CACHE_FLAG_TRIM_WHEN_FULL;
        desc.Disk.pDirectory = cacheDirWide.c_str();
        desc.Disk.MaximumInMemoryCacheSizeBytes = 64u * 1024u * 1024u;
        desc.Disk.MaximumInMemoryCacheEntries = 4096u;
        desc.Disk.MaximumValueFileSizeBytes = 256ull * 1024ull * 1024ull;
        desc.Disk.Version = 1;

        ComPtr<ID3D12ShaderCacheSession1> session;
        if (FAILED(device16->CreateShaderCacheSession1(&desc, IID_PPV_ARGS(&session))) || !session)
        {
            return false;
        }
        s_PsdbSession = std::move(session);
        s_PsdbDevice = device;
        return true;
    }

    static void ShutdownPsdb()
    {
        s_PsdbSession.Reset();
        s_PsdbDevice = nullptr;
    }

    static ID3D12ShaderCacheSession1* GetSharedPsdbSession(ID3D12Device* device = nullptr)
    {
        if (!s_PsdbSession)
        {
            return nullptr;
        }
        if (device && s_PsdbDevice && device != s_PsdbDevice)
        {
            return nullptr;
        }
        return s_PsdbSession.Get();
    }

    // Mesh streams contain shader/root-signature pointers, so hash the shader
    // bytes and fixed state rather than the addresses in the stream itself.
    template <class Stream>
    static HRESULT Mesh(ID3D12Device2* device, Stream& stream, ComPtr<ID3D12PipelineState>& pso,
                        D3D12_SHADER_BYTECODE amplificationShader = {})
    {
        if (!device)
        {
            return E_POINTER;
        }
        static_assert(!requires { stream.Flags; }, "Mesh stream already has a flags subobject");
        if (GetSharedPsdbSession(device))
        {
            MeshPsdbStream<Stream> psdbStream{};
            psdbStream.Base = stream;
            psdbStream.Base.CachedPso.Value = D3D12_CACHED_PIPELINE_STATE{};
            psdbStream.Flags.Value = s_ExtraFlags;
            psdbStream.Psdb.Value = BuildPsdbSubobject();
            const D3D12_PIPELINE_STATE_STREAM_DESC description{sizeof(psdbStream), &psdbStream};
            const HRESULT psdbHr =
                device->CreatePipelineState(&description, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
            if (SUCCEEDED(psdbHr))
            {
                return psdbHr;
            }
        }
        Key key;
        key.Text("mesh-v2");
        key.Add(s_ExtraFlags);
        if constexpr (requires { stream.RootSignature.Value; })
        {
            key.Root(stream.RootSignature.Value);
        }
        else if constexpr (requires { stream.Root.Value; })
        {
            key.Root(stream.Root.Value);
        }
        for (auto shader : {amplificationShader, stream.MeshShader.Value, stream.PixelShader.Value})
        {
            key.Add(shader.pShaderBytecode, shader.BytecodeLength);
        }
        // Hash named members: blend/depth descriptors contain padding that
        // CD3DX12 default constructors do not initialize.
        key.Blend(stream.Blend.Value);
        key.Add(stream.SampleMask.Value);
        key.Add(stream.Rasterizer.Value);
        key.DepthStencil(stream.DepthStencil.Value);
        key.Add(stream.Topology.Value);
        key.Add(stream.RenderTargets.Value);
        key.Add(stream.DepthFormat.Value);
        key.Add(stream.SampleDescription.Value);
        return Create(device, key, pso, [&](const void* bytes, size_t size) {
            MeshFlagsStream<Stream> flagged{};
            flagged.Base = stream;
            flagged.Base.CachedPso.Value = D3D12_CACHED_PIPELINE_STATE{bytes, size};
            flagged.Flags.Value = s_ExtraFlags;
            const D3D12_PIPELINE_STATE_STREAM_DESC description{sizeof(flagged), &flagged};
            return device->CreatePipelineState(&description, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
        });
    }

    static HRESULT Graphics(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& original,
                            ComPtr<ID3D12PipelineState>& pso)
    {
        auto source = original;
        source.Flags |= s_ExtraFlags;
        if (!device)
        {
            return E_POINTER;
        }
        if (GetSharedPsdbSession(device))
        {
            ComPtr<ID3D12Device2> device2;
            if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device2))) && device2)
            {
                GraphicsPsdbStream psdbStream{};
                psdbStream.RootSignature.Value = source.pRootSignature;
                psdbStream.VS.Value = source.VS;
                psdbStream.PS.Value = source.PS;
                psdbStream.DS.Value = source.DS;
                psdbStream.HS.Value = source.HS;
                psdbStream.GS.Value = source.GS;
                psdbStream.StreamOutput.Value = source.StreamOutput;
                psdbStream.Blend.Value = source.BlendState;
                psdbStream.SampleMask.Value = source.SampleMask;
                psdbStream.Rasterizer.Value = source.RasterizerState;
                psdbStream.DepthStencil.Value = source.DepthStencilState;
                psdbStream.InputLayout.Value = source.InputLayout;
                psdbStream.IbStripCutValue.Value = source.IBStripCutValue;
                psdbStream.Topology.Value = source.PrimitiveTopologyType;
                psdbStream.RenderTargets.Value.NumRenderTargets = source.NumRenderTargets;
                memcpy(psdbStream.RenderTargets.Value.RTFormats, source.RTVFormats, sizeof(source.RTVFormats));
                psdbStream.DepthFormat.Value = source.DSVFormat;
                psdbStream.SampleDesc.Value = source.SampleDesc;
                psdbStream.NodeMask.Value = source.NodeMask;
                psdbStream.Flags.Value = source.Flags;
                psdbStream.Psdb.Value = BuildPsdbSubobject();
                const D3D12_PIPELINE_STATE_STREAM_DESC description{sizeof(psdbStream), &psdbStream};
                const HRESULT psdbHr =
                    device2->CreatePipelineState(&description, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
                if (SUCCEEDED(psdbHr))
                {
                    return psdbHr;
                }
            }
        }
        Key key;
        key.Text("graphics-v4");
        key.Root(source.pRootSignature);
        for (auto shader : {source.VS, source.PS, source.DS, source.HS, source.GS})
        {
            key.Add(shader.pShaderBytecode, shader.BytecodeLength);
        }
        key.Blend(source.BlendState);
        key.Add(source.SampleMask);
        key.Add(source.RasterizerState);
        key.DepthStencil(source.DepthStencilState);
        key.Add(source.IBStripCutValue);
        key.Add(source.PrimitiveTopologyType);
        key.Add(source.NumRenderTargets);
        key.Add(source.RTVFormats);
        key.Add(source.DSVFormat);
        key.Add(source.SampleDesc);
        key.Add(source.NodeMask);
        key.Add(source.Flags);
        key.Add(source.InputLayout.NumElements);
        for (UINT i = 0; i < source.InputLayout.NumElements; ++i)
        {
            const auto& e = source.InputLayout.pInputElementDescs[i];
            key.Text(e.SemanticName);
            key.Add(e.SemanticIndex);
            key.Add(e.Format);
            key.Add(e.InputSlot);
            key.Add(e.AlignedByteOffset);
            key.Add(e.InputSlotClass);
            key.Add(e.InstanceDataStepRate);
        }
        key.Add(source.StreamOutput.NumEntries);
        key.Add(source.StreamOutput.RasterizedStream);
        for (UINT i = 0; i < source.StreamOutput.NumEntries; ++i)
        {
            const auto& e = source.StreamOutput.pSODeclaration[i];
            key.Text(e.SemanticName);
            key.Add(e.Stream);
            key.Add(e.SemanticIndex);
            key.Add(e.StartComponent);
            key.Add(e.ComponentCount);
            key.Add(e.OutputSlot);
        }
        key.Add(source.StreamOutput.pBufferStrides, source.StreamOutput.NumStrides * sizeof(UINT));
        auto desc = source;
        return Create(device, key, pso, [&](const void* bytes, size_t size) {
            desc.CachedPSO = {bytes, size};
            return device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
        });
    }

    static HRESULT Compute(ID3D12Device* device, const D3D12_COMPUTE_PIPELINE_STATE_DESC& original,
                           ComPtr<ID3D12PipelineState>& pso)
    {
        auto source = original;
        source.Flags |= s_ExtraFlags;
        if (!device)
        {
            return E_POINTER;
        }
        if (GetSharedPsdbSession(device))
        {
            ComPtr<ID3D12Device2> device2;
            if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device2))) && device2)
            {
                ComputePsdbStream psdbStream{};
                psdbStream.RootSignature.Value = source.pRootSignature;
                psdbStream.CS.Value = source.CS;
                psdbStream.NodeMask.Value = source.NodeMask;
                psdbStream.Flags.Value = source.Flags;
                psdbStream.Psdb.Value = BuildPsdbSubobject();
                const D3D12_PIPELINE_STATE_STREAM_DESC description{sizeof(psdbStream), &psdbStream};
                const HRESULT psdbHr =
                    device2->CreatePipelineState(&description, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
                if (SUCCEEDED(psdbHr))
                {
                    return psdbHr;
                }
            }
        }
        Key key;
        key.Text("compute-v3");
        key.Root(source.pRootSignature);
        key.Add(source.CS.pShaderBytecode, source.CS.BytecodeLength);
        key.Add(source.NodeMask);
        key.Add(source.Flags);
        auto desc = source;
        return Create(device, key, pso, [&](const void* bytes, size_t size) {
            desc.CachedPSO = {bytes, size};
            return device->CreateComputePipelineState(&desc, IID_PPV_ARGS(pso.ReleaseAndGetAddressOf()));
        });
    }
};

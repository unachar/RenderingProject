#include "pch.h"
#include "../cachepaths.h"
#include "materialgraphshader.h"
#include "materialgraphpriority.h"
#include "dxccompiler.h"
#include "persistentpsocache.h"
#include <atomic>
#include <mutex>

namespace
{
    std::mutex graphCompilerMutex;

    std::string PreviewSource(const MaterialGraphProgram& program)
    {
        std::string source = program.Hlsl;
        source += R"hlsl(
#line 1 "material_preview"
cbuffer GraphPreviewView : register(b1) { float PreviewTime; uint PreviewResolution; uint PreviewShape; uint PreviewNormal; };
struct GraphPreviewInput { float4 Position : SV_Position; float2 UV : TEXCOORD0; };
GraphPreviewInput GraphPreviewVS(uint vertex : SV_VertexID)
{
    GraphPreviewInput result;
    result.UV = float2((vertex << 1) & 2, vertex & 2);
    result.Position = float4(result.UV * float2(2,-2) + float2(-1,1),0,1);
    return result;
}
float4 GraphPreviewPS(GraphPreviewInput input) : SV_Target
{
    MaterialGraphContext context;
    context.UV = input.UV;
    context.WorldPosition = float3(input.UV * float2(2,-2) + float2(-1,1),0);
    context.WorldNormal = float3(0,0,1);
    context.CameraVector = float3(0,0,1);
    context.Time = PreviewTime;
    context.FaceSign = 1;
    if (PreviewShape != 0)
    {
        float radius = dot(context.WorldPosition.xy,context.WorldPosition.xy);
        if (radius > 1) return float4(0,0,0,0);
        context.WorldPosition.z = sqrt(saturate(1-radius));
        context.WorldNormal = normalize(context.WorldPosition);
    }
    context.Tangent = normalize(cross(abs(context.WorldNormal.y) < 0.99 ? float3(0,1,0) : float3(1,0,0), context.WorldNormal));
    context.Bitangent = -cross(context.WorldNormal, context.Tangent);
)hlsl";
        if (program.MaterialOutput)
        {
            source += R"hlsl(
    GeneratedMaterial material = EvaluateMaterialGraph(context);
    float3 normal = context.WorldNormal;
    float3 tangent = normalize(cross(abs(normal.y) < 0.99 ? float3(0,1,0) : float3(1,0,0),normal));
    float3 bitangent = cross(normal,tangent);
    float2 scaledNormal = material.Normal.xy * max(material.NormalIntensity, 0.0);
    normal = normalize(tangent * scaledNormal.x + bitangent * scaledNormal.y + normal * material.Normal.z);
    float3 light = normalize(float3(-0.4,0.6,0.8));
    float3 view = float3(0,0,1);
    float3 halfVector = normalize(light + view);
    float nDotL = saturate(dot(normal,light));
    float nDotV = max(saturate(dot(normal,view)),0.001);
    float nDotH = saturate(dot(normal,halfVector));
    float vDotH = saturate(dot(view,halfVector));
    float roughness = clamp(material.Roughness,0.04,1);
    float alpha = roughness * roughness;
    float alpha2 = alpha * alpha;
    float denominator = nDotH*nDotH*(alpha2-1)+1;
    float distribution = alpha2 / max(3.14159265*denominator*denominator,0.0001);
    float k = (roughness+1)*(roughness+1)/8;
    float geometry = (nDotV / (nDotV*(1-k)+k)) * (nDotL / max(nDotL*(1-k)+k,0.001));
    float metallic = saturate(material.Metallic);
    float3 f0 = lerp(0.04.xxx,material.BaseColor.rgb,metallic);
    float3 fresnel = f0 + (1-f0)*pow(1-vDotH,5);
    float3 specular = distribution * geometry * fresnel / max(4*nDotL*nDotV,0.001);
    float3 diffuse = (1-fresnel)*(1-metallic)*material.BaseColor.rgb/3.14159265;
    float3 color = (diffuse+specular)*nDotL*3 + material.BaseColor.rgb*0.08*saturate(material.AO)+material.Emissive;
    color = pow(saturate(color/(1+max(color,0))),1.0/2.2);
    float opacity = saturate(material.BaseColor.a * material.Opacity);
    opacity *= step(0.5,material.OpacityMask);
    float checker = fmod(floor(input.UV.x*12)+floor(input.UV.y*12),2);
    return float4(lerp(lerp(0.12.xxx,0.25.xxx,checker),color,opacity),1);
)hlsl";
        }
        else
        {
            source += R"hlsl(
    float4 color = EvaluateMaterialNode(context);
    if (PreviewNormal != 0) color.rgb = color.rgb * 0.5 + 0.5;
    float checker = fmod(floor(input.UV.x*12)+floor(input.UV.y*12),2);
    color.rgb = lerp(lerp(0.12.xxx,0.25.xxx,checker),color.rgb,saturate(color.a));
    return float4(color.rgb,1);
)hlsl";
        }
        source += "}\n";
        return source;
    }
}

MaterialGraphShader MaterialGraphShaderCompiler::Compile(const MaterialGraphProgram& program)
{
    // Keep the existing atomic cache writers single-owner for identical graph variants.
    std::lock_guard lock(graphCompilerMutex);
    MaterialGraphShader shader;
    if (!program.Success)
    {
        shader.Error = program.Error;
        return shader;
    }
    const auto source = PreviewSource(program);
    shader.Hash = 14695981039346656037ull;
    for (const unsigned char value : source)
    {
        shader.Hash = (shader.Hash ^ value) * 1099511628211ull;
    }
    const auto directory = CachePaths::Directory("MaterialGraphs/Shaders");
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
    {
        shader.Error = error.message();
        return shader;
    }
    const auto path = directory / (std::to_string(shader.Hash) + ".hlsl");
    if (!WriteAssetFile(path, source, shader.Error))
    {
        return shader;
    }
    const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& output) {
        ComPtr<ID3DBlob> diagnostics;
        const auto result = DxcCompileFromFileCompat(
            path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, profile,
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &output, &diagnostics);
        if (FAILED(result))
        {
            if (diagnostics)
            {
                shader.Error.assign(static_cast<const char*>(diagnostics->GetBufferPointer()),
                                    diagnostics->GetBufferSize());
            }
            else
            {
                shader.Error = "DXC failed (HRESULT " + std::to_string(static_cast<unsigned>(result)) + ").";
            }
            return false;
        }
        return true;
    };
    if (compile("GraphPreviewVS", "vs_6_0", shader.Vertex))
    {
        compile("GraphPreviewPS", "ps_6_0", shader.Pixel);
    }
    return shader;
}



// =====================================================================================================
// MaterialGraphGpu
// =====================================================================================================
#include "graphicsdevice.h"
#include "frameconstants.h"
#include "editordescriptors.h"
#include <algorithm>
#include <chrono>
#include <thread>
#include <unordered_map>

struct MaterialGraphGpu::Job
{
    BakeDesc Desc;
    static constexpr int Discarded = 3; // 所有者の破棄（CPU フォールバック不要）
    std::atomic<int> State{0}; // 0 未記録, 1 記録済み（Fence 待ち）, 2 失敗, 3 取り消し
    std::atomic<uint64_t> Fence{0};
    int Row = -1;
    ComPtr<ID3D12Resource> Output;
    ComPtr<ID3D12Resource> Readback;
    ComPtr<ID3D12QueryHeap> FieldQueries;
    uint64_t QueryOffset = 0;
    uint64_t Frequency = 0;
    FieldMetrics Metrics;
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 6> Footprints{};
    uint32_t Slices = 0; // コピーしたスライス（bit）
};

namespace MaterialGraphGpu
{
    namespace
    {
        constexpr int kProgramWidth = MaterialGraphVm::kMaxTexels; // 1024
        constexpr int kPreviewSlots = 256;
        constexpr int kJobRows = 32;
        constexpr int kDynamicRows = 32; // 発光の動的ベイク（同時に焼けるオブジェクト数）
        constexpr int kDynamicRowStart = kPreviewSlots + kJobRows;
        constexpr int kProgramRows = kPreviewSlots + kJobRows + kDynamicRows;
        constexpr UINT kDynamicResolution = 128;      // 発光の動的ベイクの解像度（GI の光源なので低解像度で十分）
        constexpr UINT kDynamicOpacityResolution = 256; // 不透明度マスクの動的ベイク（影の輪郭になるので発光より細かく）
        constexpr uint64_t kDynamicKeepFrames = 240;  // 要求されなくなってから解放するまでのフレーム数
        constexpr int kCell = 96;
        constexpr int kCellsPerRow = 16;
        constexpr int kAtlasSize = kCell * kCellsPerRow; // 1536
        constexpr UINT64 kRowPitch = kProgramWidth * 16ull;
        constexpr UINT kRingCount = 3;
        constexpr double kRefreshSeconds = 0.5; // 動かないプレビューも、テクスチャの読み込み完了を拾うため時々描き直す

        struct GpuConstants
        {
            uint32_t Mode = 0;
            uint32_t ProgramRow = 0;
            uint32_t CellX = 0;
            uint32_t CellY = 0;
            uint32_t Resolution = 0;
            float Time = 0.0f;
            uint32_t Flags = 0;
            uint32_t BakeMask = 0;
            float Clip = 0.3333f;
            uint32_t OutputPins = 0;
            float Yaw = 0.6f;
            float Pitch = 0.25f;
            float ViewCamera[3] = {0.0f, 0.0f, 0.0f}; // 5：実カメラ
            float ViewDistance = 0.0f;                // 5：カメラ → オブジェクトの距離
            float ViewDepth = 0.0f;                   // 5：ビュー深度
            float ViewPadding[3] = {0.0f, 0.0f, 0.0f};
        };
        static_assert(sizeof(GpuConstants) == 80, "MaterialGraphGpuCS.hlsl の GraphGpuConstants と揃える");

        // 発光の動的ベイク（オブジェクトごと）
        struct DynamicEntry
        {
            uint64_t Key = 0;
            int Row = -1;
            Texels Program;
            uint64_t ProgramHash = 0;
            uint64_t InputHash = 0;  // 焼いた時の入力（プログラム / カメラ / 距離 / 時刻）
            uint64_t PendingHash = 0;
            GpuConstants Constants;
            ComPtr<ID3D12Resource> Texture; // RGBA16F、焼いていない間は PIXEL_SHADER_RESOURCE
            std::shared_ptr<EditorDescriptorLease> Uav;
            uint64_t Revision = 0;
            uint64_t LastFrame = 0;
            std::chrono::steady_clock::time_point LastBake{};
            bool Upload = true;
            bool Ready = false;
        };
        struct RetiredTexture
        {
            ComPtr<ID3D12Resource> Texture;
            std::shared_ptr<EditorDescriptorLease> Uav;
            uint64_t Fence = 0;
        };

        struct Preview
        {
            const void* Owner = nullptr;
            uint64_t Node = 0;
            uint64_t Hash = 0;
            Texels Program;
            Pipeline Custom;
            GpuConstants Constants;
            bool Animated = false;
            bool Upload = true;
            bool Dirty = true;
            bool Ready = false;
            bool Used = false;
            uint64_t LastFrame = 0;
            std::chrono::steady_clock::time_point LastDraw{};
        };

        struct State
        {
            bool Initialized = false;
            bool Failed = false;
            std::string Error;
            ComPtr<ID3D12RootSignature> Root;
            ComPtr<ID3D12PipelineState> Pipeline;
            ComPtr<ID3D12Resource> Programs;
            ComPtr<ID3D12Resource> Atlas;
            std::array<ComPtr<ID3D12Resource>, kRingCount> Upload;
            std::array<uint64_t, kRingCount> UploadFence{};
            std::shared_ptr<EditorDescriptorLease> ProgramSrv, AtlasUav, AtlasSrv, NullBakeUav;
            std::array<Preview, kPreviewSlots> Previews;
            std::array<std::shared_ptr<Job>, kJobRows> JobRows; // 行を使っている（記録済み / 待ち）ジョブ
            std::vector<std::shared_ptr<Job>> Pending;
            std::unordered_map<uint64_t, DynamicEntry> Dynamic;
            std::array<bool, kDynamicRows> DynamicRowUsed{};
            std::vector<RetiredTexture> Retired;
            std::vector<std::pair<uint64_t, MaterialGraphGpu::Pipeline>> InFlightCustom;
            uint64_t Frame = 1;
        };

        std::mutex g_Mutex;
        std::atomic<bool> g_Cancelled{false}; // 終了処理中（CancelAll 済み）
        State g_State;

        uint64_t HashParams(const PreviewRequest& request)
        {
            uint64_t hash = request.ProgramHash ^ 0x9E3779B97F4A7C15ull;
            const uint32_t values[] = {static_cast<uint32_t>(request.PreviewMode), request.Flags, request.OutputPins,
                                       static_cast<uint32_t>(request.Resolution)};
            for (const auto value : values)
            {
                hash = (hash ^ value) * 1099511628211ull;
            }
            uint32_t clip = 0;
            memcpy(&clip, &request.Clip, sizeof(clip));
            return (hash ^ clip) * 1099511628211ull;
        }

        bool Initialize()
        {
            auto& s = g_State;
            if (s.Initialized || s.Failed)
            {
                return s.Initialized;
            }
            ID3D12Device* device = GraphicsDevice::GetDevice();
            const auto fail = [&](const std::string& message) {
                s.Failed = true;
                s.Error = message;
                return false;
            };
            if (!device)
            {
                return fail("GPU デバイスがありません");
            }
            // ---- ルートシグネチャ：定数 / プログラム / プレビュー表 / ベイク出力 / マテリアルのテクスチャ表
            CD3DX12_DESCRIPTOR_RANGE programRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0);
            CD3DX12_DESCRIPTOR_RANGE previewRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0);
            CD3DX12_DESCRIPTOR_RANGE bakeRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1, 0);
            CD3DX12_DESCRIPTOR_RANGE textureRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 512, 0, 1);
            CD3DX12_ROOT_PARAMETER parameters[5];
            parameters[0].InitAsConstants(sizeof(GpuConstants) / 4, 0);
            parameters[1].InitAsDescriptorTable(1, &programRange);
            parameters[2].InitAsDescriptorTable(1, &previewRange);
            parameters[3].InitAsDescriptorTable(1, &bakeRange);
            parameters[4].InitAsDescriptorTable(1, &textureRange);
            CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR);
            const CD3DX12_ROOT_SIGNATURE_DESC description(5, parameters, 1, &sampler);
            ComPtr<ID3DBlob> signature, diagnostics;
            if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &diagnostics)) ||
                FAILED(PersistentPsoCache::CreateRootSignature(device, 0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                   IID_PPV_ARGS(&s.Root))))
            {
                return fail("ルートシグネチャを作れません");
            }
            ComPtr<ID3DBlob> shader;
            diagnostics.Reset();
            const HRESULT compiled = DxcCompileFromFileCompat(
                L"shader/hlsl/MaterialGraphGpuCS.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_6_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &diagnostics);
            if (FAILED(compiled))
            {
                return fail(diagnostics ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                                                      diagnostics->GetBufferSize())
                                        : std::string("MaterialGraphGpuCS.hlsl のコンパイルに失敗しました"));
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
            pipeline.pRootSignature = s.Root.Get();
            pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
            if (FAILED(PersistentPsoCache::Compute(device, pipeline, s.Pipeline)))
            {
                return fail("パイプラインを作れません");
            }
            // ---- リソース
            const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto programDesc =
                CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, kProgramWidth, kProgramRows, 1, 1);
            auto atlasDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, kAtlasSize, kAtlasSize, 1, 1);
            atlasDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            const auto uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(kRowPitch * kProgramRows);
            if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &programDesc,
                                                       D3D12FixBufferState(&defaultHeap, &programDesc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), nullptr,
                                                       IID_PPV_ARGS(&s.Programs))) ||
                FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &atlasDesc,
                                                       D3D12FixBufferState(&defaultHeap, &atlasDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), nullptr,
                                                       IID_PPV_ARGS(&s.Atlas))))
            {
                return fail("プレビュー用のテクスチャを作れません");
            }
            for (auto& upload : s.Upload)
            {
                if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &uploadDesc,
                                                           D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                           IID_PPV_ARGS(&upload))))
                {
                    return fail("アップロード用のバッファを作れません");
                }
            }
            s.Programs->SetName(L"MaterialGraphGpuPrograms");
            s.Atlas->SetName(L"MaterialGraphGpuPreviews");
            s.ProgramSrv = EditorDescriptors::Allocate();
            s.AtlasUav = EditorDescriptors::Allocate();
            s.AtlasSrv = EditorDescriptors::Allocate();
            s.NullBakeUav = EditorDescriptors::Allocate();
            if (!s.ProgramSrv || !s.AtlasUav || !s.AtlasSrv || !s.NullBakeUav)
            {
                return fail("ディスクリプタが足りません");
            }
            device->CreateShaderResourceView(s.Programs.Get(), nullptr, s.ProgramSrv->Cpu);
            device->CreateUnorderedAccessView(s.Atlas.Get(), nullptr, nullptr, s.AtlasUav->Cpu);
            device->CreateShaderResourceView(s.Atlas.Get(), nullptr, s.AtlasSrv->Cpu);
            D3D12_UNORDERED_ACCESS_VIEW_DESC nullUav{};
            nullUav.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            nullUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            nullUav.Texture2DArray.ArraySize = 1;
            device->CreateUnorderedAccessView(nullptr, nullptr, &nullUav, s.NullBakeUav->Cpu);
            s.Initialized = true;
            return true;
        }

        void WriteRow(uint8_t* mapped, int row, const Texels& program)
        {
            const size_t count = (std::min)(program.size(), static_cast<size_t>(kProgramWidth));
            memcpy(mapped + kRowPitch * row, program.data(), count * sizeof(program[0]));
        }

        void CopyRow(ID3D12GraphicsCommandList* commands, ID3D12Resource* upload, int row, size_t texels)
        {
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            footprint.Offset = kRowPitch * row;
            footprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT,
                                   static_cast<UINT>(std::clamp<size_t>(texels, 1, kProgramWidth)), 1, 1,
                                   static_cast<UINT>(kRowPitch)};
            const CD3DX12_TEXTURE_COPY_LOCATION destination(g_State.Programs.Get(), 0);
            const CD3DX12_TEXTURE_COPY_LOCATION source(upload, footprint);
            commands->CopyTextureRegion(&destination, 0, static_cast<UINT>(row), 0, &source, nullptr);
        }
    } // namespace

    bool IsAvailable()
    {
        std::lock_guard lock(g_Mutex);
        return !g_State.Failed;
    }

    bool PrepareStartupAssets()
    {
        std::lock_guard lock(g_Mutex);
        return Initialize();
    }

    const char* LastError()
    {
        std::lock_guard lock(g_Mutex);
        return g_State.Error.c_str();
    }

    Pipeline CompileCustom(const MaterialGraphProgram& program, std::string& error)
    {
        error = program.Error;
        if (!program.Success || !program.UsesCustomHlsl || !PrepareStartupAssets())
        {
            if (error.empty())
            {
                error = "CustomHLSL requires the material graph GPU pipeline.";
            }
            return {};
        }

        std::lock_guard lock(graphCompilerMutex);
        auto* device = GraphicsDevice::GetDevice();
        std::error_code fileError;
        const auto directory = std::filesystem::absolute(CachePaths::Directory("MaterialGraphs/Shaders"), fileError);
        if (!fileError)
        {
            std::filesystem::create_directories(directory, fileError);
        }
        if (fileError)
        {
            error = fileError.message();
            return {};
        }
        const auto kernel = std::filesystem::absolute("shader/hlsl/MaterialGraphGpuCS.hlsl", fileError);
        if (fileError)
        {
            error = fileError.message();
            return {};
        }
        const auto source = directory / ("custom_" + std::to_string(program.ShaderHash) + ".hlsli");
        const auto entry = source.parent_path() / (source.stem().string() + ".hlsl");
        std::string driver = "#define MG_CUSTOM_SOURCE \"" + source.generic_string() + "\"\n";
        if (program.MaterialOutput)
        {
            driver += "#define MG_CUSTOM_MATERIAL\n";
        }
        if (program.PixelDiscard)
        {
            driver += "#define MG_CUSTOM_PIXEL_DISCARD\n";
        }
        driver += "#include \"" + kernel.generic_string() + "\"\n";
        if (!WriteAssetFile(source, program.Hlsl, error) || !WriteAssetFile(entry, driver, error))
        {
            return {};
        }
        ComPtr<ID3DBlob> shader, diagnostics;
        if (FAILED(DxcCompileFromFileCompat(entry.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                          "main", "cs_6_6", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &diagnostics)))
        {
            error = diagnostics ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                                              diagnostics->GetBufferSize()) : "CustomHLSL DXC compilation failed.";
            return {};
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = g_State.Root.Get();
        desc.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        Pipeline pipeline;
        if (FAILED(PersistentPsoCache::Compute(device, desc, pipeline)))
        {
            error = "Unable to create a Shader Model 6.6 CustomHLSL pipeline.";
        }
        return pipeline;
    }

    bool RequestPreview(const PreviewRequest& request, PreviewImage& image)
    {
        std::lock_guard lock(g_Mutex);
        auto& s = g_State;
        if (s.Failed || !request.Program || (!request.Custom && request.Program->empty()) ||
            request.Program->size() > static_cast<size_t>(kProgramWidth))
        {
            return false;
        }
        // スロットを探す（無ければ空き、さらに無ければ最も長く使っていないもの）
        int slot = -1;
        int freeSlot = -1;
        int oldest = -1;
        for (int i = 0; i < kPreviewSlots; ++i)
        {
            const auto& preview = s.Previews[i];
            if (preview.Used && preview.Owner == request.Owner && preview.Node == request.Node)
            {
                slot = i;
                break;
            }
            if (!preview.Used && freeSlot < 0)
            {
                freeSlot = i;
            }
            if (preview.Used && preview.LastFrame + 1 < s.Frame &&
                (oldest < 0 || preview.LastFrame < s.Previews[oldest].LastFrame))
            {
                oldest = i;
            }
        }
        if (slot < 0)
        {
            slot = freeSlot >= 0 ? freeSlot : oldest;
            if (slot < 0)
            {
                return false;
            }
            s.Previews[slot] = Preview{};
            s.Previews[slot].Used = true;
            s.Previews[slot].Owner = request.Owner;
            s.Previews[slot].Node = request.Node;
            s.Previews[slot].Hash = ~0ull;
        }
        auto& preview = s.Previews[slot];
        const uint64_t hash = HashParams(request);
        const int resolution = std::clamp(request.Resolution, 8, kCell);
        if (hash != preview.Hash)
        {
            preview.Hash = hash;
            preview.Program = *request.Program;
            preview.Custom = request.Custom;
            preview.Upload = !preview.Custom;
            preview.Dirty = true;
        }
        auto& constants = preview.Constants;
        constants.Mode = static_cast<uint32_t>(request.PreviewMode);
        constants.ProgramRow = static_cast<uint32_t>(slot);
        constants.CellX = static_cast<uint32_t>((slot % kCellsPerRow) * kCell);
        constants.CellY = static_cast<uint32_t>((slot / kCellsPerRow) * kCell);
        constants.Resolution = static_cast<uint32_t>(resolution);
        constants.Time = request.Time;
        constants.Flags = request.Flags;
        constants.Clip = request.Clip;
        constants.OutputPins = request.OutputPins;
        preview.Animated = request.Animated;
        preview.LastFrame = s.Frame;
        image.TextureId = s.AtlasSrv ? s.AtlasSrv->Gpu.ptr : 0;
        image.U0 = static_cast<float>(constants.CellX) / kAtlasSize;
        image.V0 = static_cast<float>(constants.CellY) / kAtlasSize;
        image.U1 = static_cast<float>(constants.CellX + resolution) / kAtlasSize;
        image.V1 = static_cast<float>(constants.CellY + resolution) / kAtlasSize;
        image.Ready = preview.Ready && image.TextureId != 0;
        return true;
    }

    void ForgetOwner(const void* owner)
    {
        std::lock_guard lock(g_Mutex);
        for (auto& preview : g_State.Previews)
        {
            if (preview.Used && preview.Owner == owner)
            {
                preview = Preview{};
            }
        }
    }

    bool RequestDynamicEmission(const DynamicEmissionRequest& request, DynamicEmissionTexture& result)
    {
        std::lock_guard lock(g_Mutex);
        auto& s = g_State;
        if (s.Failed || request.Key == 0 || !request.Program || request.Program->empty() ||
            request.Program->size() > static_cast<size_t>(kProgramWidth))
        {
            return false;
        }
        auto found = s.Dynamic.find(request.Key);
        if (found == s.Dynamic.end())
        {
            // 行が空いていなければ動的にしない（従来のベイク値のまま）
            int row = -1;
            for (int i = 0; i < kDynamicRows; ++i)
            {
                if (!s.DynamicRowUsed[i])
                {
                    row = i;
                    break;
                }
            }
            if (row < 0)
            {
                return false;
            }
            s.DynamicRowUsed[row] = true;
            DynamicEntry entry;
            entry.Key = request.Key;
            entry.Row = kDynamicRowStart + row;
            found = s.Dynamic.emplace(request.Key, std::move(entry)).first;
        }
        auto& entry = found->second;
        if (entry.ProgramHash != request.ProgramHash || entry.Program.empty())
        {
            entry.Program = *request.Program;
            entry.ProgramHash = request.ProgramHash;
            entry.Upload = true;
        }
        // 入力のハッシュ：変わったときだけ焼き直す（静止したカメラ・Time 不使用なら GPU の仕事は無い）
        uint64_t hash = request.ProgramHash ^ 0xC2B2AE3D27D4EB4Full;
        const auto mix = [&hash](const void* data, size_t bytes) {
            const auto* p = static_cast<const unsigned char*>(data);
            for (size_t i = 0; i < bytes; ++i)
            {
                hash = (hash ^ p[i]) * 1099511628211ull;
            }
        };
        if (request.UsesView)
        {
            mix(request.Camera.data(), sizeof(float) * 3);
            mix(&request.Distance, sizeof(float));
            mix(&request.Depth, sizeof(float));
        }
        if (request.UsesTime)
        {
            mix(&request.Time, sizeof(float));
        }
        auto& constants = entry.Constants;
        constants = GpuConstants{};
        constants.Mode = static_cast<uint32_t>(request.BakeMode);
        constants.ProgramRow = static_cast<uint32_t>(entry.Row);
        constants.Resolution = kDynamicResolution;
        if (request.BakeMode == Mode::DynamicOpacity)
        {
            constants.Resolution = kDynamicOpacityResolution;
        }
        constants.Time = request.Time;
        constants.ViewCamera[0] = request.Camera[0];
        constants.ViewCamera[1] = request.Camera[1];
        constants.ViewCamera[2] = request.Camera[2];
        constants.ViewDistance = request.Distance;
        constants.ViewDepth = request.Depth;
        // 焼き直しは最大 30 回/秒：カメラを回し続けても GI / Lumen のキャッシュを毎フレーム作り直さない
        const auto now = std::chrono::steady_clock::now();
        if (!entry.Ready || entry.Upload || now - entry.LastBake >= std::chrono::milliseconds(33))
        {
            entry.PendingHash = hash;
            if (hash != entry.InputHash)
            {
                entry.LastBake = now;
            }
        }
        entry.LastFrame = s.Frame;
        if (!entry.Ready || !entry.Texture)
        {
            return false;
        }
        result.Texture = entry.Texture;
        result.Revision = entry.Revision;
        return true;
    }

    std::shared_ptr<Job> Submit(BakeDesc desc)
    {
        std::lock_guard lock(g_Mutex);
        if (g_Cancelled.load(std::memory_order_acquire))
        {
            return nullptr;
        }
        if (g_State.Failed || (!desc.Custom && desc.Program.empty()) || desc.Program.size() > static_cast<size_t>(kProgramWidth))
        {
            return nullptr;
        }
        desc.Resolution = std::clamp(desc.Resolution, 16, 4096);
        auto job = std::make_shared<Job>();
        job->Desc = std::move(desc);
        g_State.Pending.push_back(job);
        return job;
    }

    void DiscardPending(const std::shared_ptr<Job>& job)
    {
        if (!job)
        {
            return;
        }
        // Execute moves jobs out of Pending under this lock before recording.
        // A timeout can still win the state transition on the worker.
        std::lock_guard lock(g_Mutex);
        auto& pending = g_State.Pending;
        const auto it = std::find(pending.begin(), pending.end(), job);
        int expected = 0;
        if (it != pending.end() && job->State.compare_exchange_strong(expected, Job::Discarded))
        {
            pending.erase(it);
        }
    }

    bool WasDiscarded(const std::shared_ptr<Job>& job)
    {
        return job && job->State.load() == Job::Discarded;
    }

    FieldMetrics CompletedFieldMetrics(const std::shared_ptr<Job>& job)
    {
        return job ? job->Metrics : FieldMetrics{};
    }

    bool Wait(const std::shared_ptr<Job>& job, double timeoutSeconds, std::array<Texels, 6>& slices)
    {
        if (!job)
        {
            return false;
        }
        const auto start = std::chrono::steady_clock::now();
        while (true)
        {
            const int state = job->State.load();
            if (state == 2 || state == Job::Discarded)
            {
                return false;
            }
            if (state == 1 && GraphicsDevice::GetCompletedFence() >= job->Fence.load())
            {
                break;
            }
            if (g_Cancelled.load(std::memory_order_acquire))
            {
                // 終了処理中：未記録のジョブはもう記録されない（Execute が呼ばれない）ので即座に失敗にする。
                // 記録済みのジョブは GPU の完了（終了処理の WaitForGpuIdle）を待つだけなので、そのまま待つ。
                int expected = 0;
                if (job->State.compare_exchange_strong(expected, 2) || job->State.load() == 2)
                {
                    return false;
                }
            }
            if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > timeoutSeconds)
            {
                // まだ記録されていなければ取り消す（記録済みなら GPU の完了後に Execute が片付ける）
                int expected = 0;
                job->State.compare_exchange_strong(expected, 2);
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        uint8_t* data = nullptr;
        const CD3DX12_RANGE range(0, static_cast<SIZE_T>(job->Readback->GetDesc().Width));
        if (FAILED(job->Readback->Map(0, &range, reinterpret_cast<void**>(&data))) || !data)
        {
            return false;
        }
        if (job->FieldQueries)
        {
            UINT64 ticks[2];
            memcpy(ticks, data + job->QueryOffset, sizeof(ticks));
            if (ticks[1] >= ticks[0])
                job->Metrics.DispatchMs = double(ticks[1] - ticks[0]) * 1000.0 / job->Frequency;
        }
        const int resolution = job->Desc.Resolution;
        for (int slice = 0; slice < 6; ++slice)
        {
            slices[slice].clear();
            if (!(job->Slices & (1u << slice)))
            {
                continue;
            }
            const auto& footprint = job->Footprints[slice];
            auto& pixels = slices[slice];
            pixels.resize(static_cast<size_t>(resolution) * resolution);
            for (int y = 0; y < resolution; ++y)
            {
                memcpy(&pixels[static_cast<size_t>(y) * resolution],
                       data + footprint.Offset + static_cast<size_t>(footprint.Footprint.RowPitch) * y,
                       static_cast<size_t>(resolution) * 16u);
            }
        }
        const CD3DX12_RANGE noWrite(0, 0);
        job->Readback->Unmap(0, &noWrite);
        return true;
    }

    void Execute(ID3D12GraphicsCommandList* commands)
    {
        std::lock_guard lock(g_Mutex);
        auto& s = g_State;
        const uint64_t frame = s.Frame++;
        const uint64_t completed = GraphicsDevice::GetCompletedFence();
        // ---- 発光の動的ベイク：要求されなくなったものを片付ける（GPU の完了後に解放）
        for (auto it = s.Dynamic.begin(); it != s.Dynamic.end();)
        {
            auto& entry = it->second;
            if (entry.LastFrame + kDynamicKeepFrames < frame)
            {
                s.DynamicRowUsed[entry.Row - kDynamicRowStart] = false;
                if (entry.Texture)
                {
                    s.Retired.push_back({entry.Texture, entry.Uav, GraphicsDevice::GetPendingSubmissionFence()});
                }
                it = s.Dynamic.erase(it);
                continue;
            }
            ++it;
        }
        std::erase_if(s.Retired, [&](const RetiredTexture& retired) { return completed >= retired.Fence; });
        std::erase_if(s.InFlightCustom, [&](const auto& item) { return completed >= item.first; });
        const bool dynamicWork = std::any_of(s.Dynamic.begin(), s.Dynamic.end(), [&](const auto& item) {
            const auto& entry = item.second;
            return entry.LastFrame == frame && (!entry.Ready || entry.Upload || entry.PendingHash != entry.InputHash);
        });
        const bool hasWork = !s.Pending.empty() || dynamicWork ||
                             std::any_of(s.Previews.begin(), s.Previews.end(), [&](const Preview& preview) {
                                 return preview.Used && preview.LastFrame == frame;
                             });
        // ---- 完了したジョブの行を返す（出力テクスチャも解放。読み戻しバッファはワーカーが持つ）
        for (auto& row : s.JobRows)
        {
            if (row && (row->State.load() != 0 && completed >= row->Fence.load()))
            {
                row->Output.Reset();
                row.reset();
            }
        }
        if (!commands || !hasWork)
        {
            return;
        }
        if (!Initialize())
        {
            for (auto& job : s.Pending)
            {
                job->State = 2;
            }
            s.Pending.clear();
            return;
        }
        const UINT ring = static_cast<UINT>(frame % kRingCount);
        if (s.UploadFence[ring] > completed)
        {
            return; // アップロード用バッファがまだ GPU で使われている（次のフレームで行う）
        }
        ID3D12Device* device = GraphicsDevice::GetDevice();
        const auto now = std::chrono::steady_clock::now();

        // ---- 今回描くプレビューとジョブを決める
        std::vector<int> draws;
        for (int i = 0; i < kPreviewSlots; ++i)
        {
            auto& preview = s.Previews[i];
            if (!preview.Used || preview.LastFrame != frame)
            {
                continue;
            }
            if (preview.Dirty || preview.Animated ||
                std::chrono::duration<double>(now - preview.LastDraw).count() >= kRefreshSeconds)
            {
                draws.push_back(i);
            }
        }
        std::vector<std::shared_ptr<Job>> jobs;
        for (auto it = s.Pending.begin(); it != s.Pending.end();)
        {
            auto& job = *it;
            if (job->State.load() == 2)
            {
                it = s.Pending.erase(it);
                continue;
            }
            const auto free = std::find_if(s.JobRows.begin(), s.JobRows.end(), [](const auto& row) { return !row; });
            if (free == s.JobRows.end())
            {
                break; // 行が空くまで待つ
            }
            *free = job;
            job->Row = kPreviewSlots + static_cast<int>(free - s.JobRows.begin());
            jobs.push_back(job);
            it = s.Pending.erase(it);
        }
        std::vector<DynamicEntry*> dynamics;
        DynamicEntry* deferredRefresh = nullptr;
        for (auto& [key, entry] : s.Dynamic)
        {
            if (entry.LastFrame != frame)
            {
                continue;
            }
            if (!entry.Ready || entry.Upload)
            {
                dynamics.push_back(&entry);
            }
            else if (entry.PendingHash != entry.InputHash)
            {
                // 定常更新は 1 フレームあたり最も古い 1 件だけに分散し、同フレーム集中スパイクを抑える。
                if (!deferredRefresh || entry.LastBake < deferredRefresh->LastBake)
                {
                    deferredRefresh = &entry;
                }
            }
        }
        if (deferredRefresh)
        {
            dynamics.push_back(deferredRefresh);
        }
        if (draws.empty() && jobs.empty() && dynamics.empty())
        {
            return;
        }

        // ---- プログラムのアップロード
        bool uploads = false;
        for (const int i : draws)
        {
            uploads |= s.Previews[i].Upload;
        }
        for (const auto& job : jobs)
        {
            uploads |= !job->Desc.Custom;
        }
        for (const auto* entry : dynamics)
        {
            uploads |= entry->Upload;
        }
        ID3D12DescriptorHeap* heaps[] = {FrameConstants::GetCbvHeap()};
        commands->SetDescriptorHeaps(1, heaps);
        if (uploads)
        {
            uint8_t* mapped = nullptr;
            const CD3DX12_RANGE noRead(0, 0);
            if (FAILED(s.Upload[ring]->Map(0, &noRead, reinterpret_cast<void**>(&mapped))) || !mapped)
            {
                return;
            }
            for (const int i : draws)
            {
                if (s.Previews[i].Upload)
                {
                    WriteRow(mapped, i, s.Previews[i].Program);
                }
            }
            for (const auto& job : jobs)
            {
                if (!job->Desc.Custom)
                {
                    WriteRow(mapped, job->Row, job->Desc.Program);
                }
            }
            for (const auto* entry : dynamics)
            {
                if (entry->Upload)
                {
                    WriteRow(mapped, entry->Row, entry->Program);
                }
            }
            s.Upload[ring]->Unmap(0, nullptr);
            auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(
                s.Programs.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
            commands->ResourceBarrier(1, &barrier);
            for (const int i : draws)
            {
                if (s.Previews[i].Upload)
                {
                    CopyRow(commands, s.Upload[ring].Get(), i, s.Previews[i].Program.size());
                    s.Previews[i].Upload = false;
                }
            }
            for (const auto& job : jobs)
            {
                if (!job->Desc.Custom)
                {
                    CopyRow(commands, s.Upload[ring].Get(), job->Row, job->Desc.Program.size());
                }
            }
            for (auto* entry : dynamics)
            {
                if (entry->Upload)
                {
                    CopyRow(commands, s.Upload[ring].Get(), entry->Row, entry->Program.size());
                    entry->Upload = false;
                }
            }
            barrier = CD3DX12_RESOURCE_BARRIER::Transition(s.Programs.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &barrier);
            s.UploadFence[ring] = GraphicsDevice::GetPendingSubmissionFence();
        }

        commands->SetComputeRootSignature(s.Root.Get());
        commands->SetPipelineState(s.Pipeline.Get());
        commands->SetComputeRootDescriptorTable(1, s.ProgramSrv->Gpu);
        commands->SetComputeRootDescriptorTable(2, s.AtlasUav->Gpu);
        commands->SetComputeRootDescriptorTable(
            4, CD3DX12_GPU_DESCRIPTOR_HANDLE(FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart(),
                                             FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                             FrameConstants::GetCbvIncrementSize()));

        // ---- プレビュー
        if (!draws.empty())
        {
            commands->SetComputeRootDescriptorTable(3, s.NullBakeUav->Gpu);
            auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(s.Atlas.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commands->ResourceBarrier(1, &barrier);
            for (const int i : draws)
            {
                auto& preview = s.Previews[i];
                if (preview.Custom)
                {
                    s.InFlightCustom.emplace_back(GraphicsDevice::GetPendingSubmissionFence(), preview.Custom);
                }
                commands->SetPipelineState(preview.Custom ? preview.Custom.Get() : s.Pipeline.Get());
                commands->SetComputeRoot32BitConstants(0, sizeof(GpuConstants) / 4, &preview.Constants, 0);
                const UINT groups = (preview.Constants.Resolution + 7u) / 8u;
                commands->Dispatch(groups, groups, 1);
                preview.Dirty = false;
                preview.Ready = true;
                preview.LastDraw = now;
            }
            barrier = CD3DX12_RESOURCE_BARRIER::Transition(s.Atlas.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &barrier);
        }

        commands->SetPipelineState(s.Pipeline.Get());

        // ---- 発光の動的ベイク（GI / 反射 / Lumen が読む発光テクスチャを焼き直す）
        if (!dynamics.empty())
        {
            struct DynamicBakeTarget
            {
                DynamicEntry* Entry = nullptr;
                D3D12_RESOURCE_STATES ReadState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            };
            std::vector<DynamicBakeTarget> targets;
            targets.reserve(dynamics.size());
            std::vector<D3D12_RESOURCE_BARRIER> enterBarriers;
            enterBarriers.reserve(dynamics.size());
            std::vector<D3D12_RESOURCE_BARRIER> exitBarriers;
            exitBarriers.reserve(dynamics.size());

            for (auto* entry : dynamics)
            {
                // 焼いていない間の状態。発光は PIXEL_SHADER_RESOURCE（RayReflections の前提）。
                // 不透明度マスクは MegaLights / DXR の影（コンピュート）でも読むので、マテリアルのテクスチャと同じ両方の状態
                D3D12_RESOURCE_STATES readState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                if (entry->Constants.Mode == static_cast<uint32_t>(Mode::DynamicOpacity))
                {
                    readState =
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                }
                bool created = false;
                if (!entry->Texture)
                {
                    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
                    const UINT resolution = entry->Constants.Resolution;
                    auto desc =
                        CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, resolution, resolution, 1, 1);
                    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                    entry->Uav = EditorDescriptors::Allocate();
                    if (!entry->Uav ||
                        FAILED(device->CreateCommittedResource(
                            &heap, D3D12_HEAP_FLAG_NONE, &desc,
                            D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                            IID_PPV_ARGS(&entry->Texture))))
                    {
                        entry->Texture.Reset();
                        entry->Uav.reset();
                        continue;
                    }
                    entry->Texture->SetName(L"MaterialGraphDynamicEmission");
                    D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
                    uavDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                    uavDesc.Texture2DArray.ArraySize = 1;
                    device->CreateUnorderedAccessView(entry->Texture.Get(), nullptr, &uavDesc, entry->Uav->Cpu);
                    created = true;
                }
                if (!created)
                {
                    enterBarriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(
                        entry->Texture.Get(), readState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                }
                exitBarriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(
                    entry->Texture.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, readState));
                targets.push_back({entry, readState});
            }

            if (!enterBarriers.empty())
            {
                commands->ResourceBarrier(static_cast<UINT>(enterBarriers.size()), enterBarriers.data());
            }
            for (const auto& target : targets)
            {
                auto* entry = target.Entry;
                commands->SetComputeRootDescriptorTable(3, entry->Uav->Gpu);
                commands->SetComputeRoot32BitConstants(0, sizeof(GpuConstants) / 4, &entry->Constants, 0);
                const UINT groups = (entry->Constants.Resolution + 7u) / 8u;
                commands->Dispatch(groups, groups, 1);
                entry->InputHash = entry->PendingHash;
                entry->Ready = true;
                ++entry->Revision;
            }
            if (!exitBarriers.empty())
            {
                commands->ResourceBarrier(static_cast<UINT>(exitBarriers.size()), exitBarriers.data());
            }
        }

        // ---- ベイク / ノードを焼く
        for (const auto& job : jobs)
        {
            const auto& desc = job->Desc;
            commands->SetPipelineState(desc.Custom ? desc.Custom.Get() : s.Pipeline.Get());
            const UINT resolution = static_cast<UINT>(desc.Resolution);
            const bool nodeMode = desc.JobMode == Mode::BakeNode || desc.JobMode == Mode::FieldLattice;
            const bool splats = desc.JobMode == Mode::FieldSplats;
            const UINT slices = splats ? 2u : nodeMode ? 1u : 6u;
            const uint32_t sliceMask = splats ? 3u : nodeMode ? 1u : (desc.SlotMask & 63u);
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            auto outputDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, resolution, resolution,
                                                           static_cast<UINT16>(slices), 1);
            outputDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, 6> footprints{};
            UINT64 readbackBytes = 0;
            device->GetCopyableFootprints(&outputDesc, 0, slices, 0, footprints.data(), nullptr, nullptr, &readbackBytes);
            const auto readbackHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
            if (splats || desc.JobMode == Mode::FieldLattice)
            {
                job->Metrics.OutputBytes = device->GetResourceAllocationInfo(0, 1, &outputDesc).SizeInBytes;
                const D3D12_QUERY_HEAP_DESC queryDesc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
                auto* queue = GraphicsDevice::GetCommandQueue();
                if (queue && SUCCEEDED(queue->GetTimestampFrequency(&job->Frequency)) && job->Frequency &&
                    SUCCEEDED(device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&job->FieldQueries))))
                {
                    job->QueryOffset = (readbackBytes + 7ull) & ~7ull;
                    readbackBytes = job->QueryOffset + 2 * sizeof(UINT64);
                }
            }
            const auto readbackDesc = CD3DX12_RESOURCE_DESC::Buffer(readbackBytes);
            auto uav = EditorDescriptors::Allocate();
            if (!uav ||
                FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &outputDesc,
                                                       D3D12FixBufferState(&heap, &outputDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                                                       IID_PPV_ARGS(&job->Output))) ||
                FAILED(device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &readbackDesc,
                                                       D3D12FixBufferState(&readbackHeap, &readbackDesc, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                       IID_PPV_ARGS(&job->Readback))))
            {
                job->State = 2;
                continue;
            }
            D3D12_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
            uavDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            uavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            uavDesc.Texture2DArray.ArraySize = slices;
            device->CreateUnorderedAccessView(job->Output.Get(), nullptr, &uavDesc, uav->Cpu);
            commands->SetComputeRootDescriptorTable(3, uav->Gpu);
            GpuConstants constants;
            constants.Mode = static_cast<uint32_t>(desc.JobMode);
            constants.ProgramRow = static_cast<uint32_t>(job->Row);
            constants.Resolution = resolution;
            constants.Time = desc.Time;
            constants.Flags = desc.Flags;
            constants.BakeMask = desc.SlotMask;
            if (desc.JobMode == Mode::FieldLattice || splats)
                std::copy(desc.FieldBounds.begin(), desc.FieldBounds.end(), constants.ViewCamera);
            commands->SetComputeRoot32BitConstants(0, sizeof(GpuConstants) / 4, &constants, 0);
            const UINT groups = (resolution + 7u) / 8u;
            if (job->FieldQueries)
                commands->EndQuery(job->FieldQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
            commands->Dispatch(groups, groups, 1);
            if (job->FieldQueries)
            {
                commands->EndQuery(job->FieldQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
                commands->ResolveQueryData(job->FieldQueries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                                           job->Readback.Get(), job->QueryOffset);
            }
            auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(job->Output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                D3D12_RESOURCE_STATE_COPY_SOURCE);
            commands->ResourceBarrier(1, &barrier);
            for (UINT slice = 0; slice < slices; ++slice)
            {
                if (!(sliceMask & (1u << slice)))
                {
                    continue;
                }
                const CD3DX12_TEXTURE_COPY_LOCATION destination(job->Readback.Get(), footprints[slice]);
                const CD3DX12_TEXTURE_COPY_LOCATION source(job->Output.Get(), slice);
                commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
            }
            job->Footprints = footprints;
            job->Slices = sliceMask;
            job->Fence = GraphicsDevice::GetPendingSubmissionFence();
            job->State = 1;
            // uav のディスクリプタはここで返しても、このフレームの完了までは再利用されない（EditorDescriptors）
        }
    }

    void CancelAll()
    {
        // 終了処理の最初：専用シェーダーのワーカーも止める（コンパイル中でも待たない）
        MaterialGraphSpecialization::Shutdown();
        g_Cancelled.store(true, std::memory_order_release);
        std::lock_guard lock(g_Mutex);
        for (auto& job : g_State.Pending)
        {
            int expected = 0;
            job->State.compare_exchange_strong(expected, 2);
        }
        g_State.Pending.clear();
    }

    bool IsCancelled()
    {
        return g_Cancelled.load(std::memory_order_acquire);
    }

    void Shutdown()
    {
        g_Cancelled.store(true, std::memory_order_release);
        std::lock_guard lock(g_Mutex);
        for (auto& job : g_State.Pending)
        {
            job->State = 2;
        }
        g_State = State{};
    }
} // namespace MaterialGraphGpu


// =====================================================================================================
// MaterialGraphSpecialization（マテリアルごとの専用シェーダー / PSO）
// =====================================================================================================
#include "raytracing.h"
#include "materialmanager.h"
#include "psomanager.h"
#include "graphicslog.h"
#include "backgroundtasks.h"
#include "shaderpaths.h"
#include "gpuscene/gpuscene.h"
#include <cmath>
#include <condition_variable>
#include <functional>
#include <unordered_set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <thread>
#include <unordered_map>

namespace MaterialGraphSpecialization
{
    namespace
    {
        using Float4 = std::array<float, 4>;
        using Microsoft::WRL::ComPtr;

        constexpr uint32_t kFormatVersion = 3;            // 生成コードの形式を変えたら上げる
        constexpr uint32_t kRegisters = MaterialGraphVm::kMaxRegisters; // MG_VM_REGS
        constexpr uint32_t kMaxSteps = 512;               // MG_VM_MAX_STEPS
        constexpr uint32_t kMaxTexels = MaterialGraphVm::kMaxTexels;
        constexpr int kOpConst = 1;                       // MG_OP_CONST
        constexpr int kLastOp = 63;                       // MG_OP_MOTE_STONE
        constexpr uint64_t kIdleFrames = 3600;            // 使われなくなったプログラムの PSO を捨てるまで
        constexpr uint64_t kRetireFrames = 8;             // GPU が使い終わるまで PSO を保持するフレーム数
        constexpr size_t kMaxPrograms = 96;

        // ピクセルシェーダーの種類（経路ごと）
        enum ShaderKind : uint32_t
        {
            ShaderDeferred = 0,  // CPU 経路：DeferredPS
            ShaderGpuDriven = 1, // GPU 駆動 / メッシュレット：GPUDrivenOpaquePS（= MeshletOpaquePS）
            ShaderNanite = 2,    // ネイティブ階層：VirtualGeometryOpaquePS
            ShaderDisplayDetail = 3, // 表示解像度のマテリアル再評価：GPUDrivenDisplayDetailCS（コンピュート）
            ShaderKindCount = 4,
        };

        uint32_t ShaderFor(Pipeline pipeline)
        {
            switch (pipeline)
            {
                case Pipeline::Nanite:
                    return ShaderNanite;
                case Pipeline::DisplayDetail:
                    return ShaderDisplayDetail;
                default:
                    return ShaderGpuDriven;
            }
        }

        enum State : int
        {
            Idle = 0,
            Queued = 1,
            Ready = 2,
            Failed = 3,
            Compiling = 4, // ワーカーがコンパイル中（同じシェーダーを別のワーカーが待つ）
        };

        struct ShaderRecord
        {
            int Status = Idle;
            ComPtr<ID3DBlob> Blob;
            std::string VirtualPath;
        };

        struct PipelineRecord
        {
            int Status = Idle;
            uint64_t Generation = 0;
            ComPtr<ID3D12PipelineState> Pso;
        };

        struct ProgramRecord
        {
            std::string Source;          // EvaluateMaterialGraphVmSpecialized を定義する HLSL（コンパイル時に生成）
            std::vector<Float4> Texels;  // 登録時のプログラム（照合用テクセルを足す前。空 = 表面グラフなし）
            std::vector<uint8_t> Dims;   // 命令ごとの結果の成分数（空 = 不明）
            bool Baked = false;          // パラメーターの値も定数にした版（2 段目）
            std::string DetailSource;    // EvaluateMaterialGraphDetailSpecialized を定義する HLSL
            std::vector<Float4> DetailTexels; // リアルタイム変位細部プログラム（照合用テクセルを足す前）
            std::vector<uint8_t> DetailDims;
            bool DetailBaked = false;
            uint32_t Features = 0xffffffffu; // 使う機能（MG_SPEC_FEATURES。全ビット 1 = 機能では専用化しない）
            uint32_t InstructionCount = 0; // 登録した元プログラムの VM 命令数
            uint64_t LastUsed = 0;
            std::array<ShaderRecord, ShaderKindCount> Shaders;
            std::array<PipelineRecord, static_cast<size_t>(Pipeline::Count)> Pipelines;
        };

        struct Job
        {
            uint64_t Key = 0;          // 0 = 汎用パスの PSO
            int Target = 0;            // 0 = Deferred のピクセルシェーダーだけ、1 = 経路の PSO
            Pipeline Path = Pipeline::GpuDriven;
            uint64_t Generation = 0;
        };

        struct Shared
        {
            std::mutex Mutex;
            std::condition_variable Wake;
            std::deque<Job> Queue;
            std::condition_variable Done; // コンパイル中のシェーダーを待つワーカー用
            bool Stop = false;
            uint32_t Workers = 0;
            std::unordered_map<uint64_t, ProgramRecord> Programs;
            std::array<PipelineFactory, static_cast<size_t>(Pipeline::Count)> Factories;
            std::array<uint64_t, static_cast<size_t>(Pipeline::Count)> Generations{};
            std::array<ShaderRecord, 2> Filters;   // [0] GPU 駆動の頂点シェーダー、[1] メッシュレットのメッシュシェーダー
            std::array<PipelineRecord, 2> Generic; // 同上の汎用 PSO
            std::vector<std::pair<uint64_t, ComPtr<ID3D12PipelineState>>> Retired;
            bool Raytracing = false;
            uint64_t Frame = 1;
            Statistics Stats;
        };

        std::shared_ptr<Shared>& SharedState()
        {
            static std::shared_ptr<Shared> state = std::make_shared<Shared>();
            return state;
        }

        Settings& SettingsData()
        {
            static Settings settings;
            return settings;
        }

        // ---------------------------------------------------------------- パス
        std::string Slashes(std::filesystem::path path)
        {
            std::error_code error;
            auto absolute = std::filesystem::absolute(path, error);
            return (error ? path : absolute).lexically_normal().generic_string();
        }

        std::filesystem::path OutputDirectory()
        {
            return CachePaths::Directory("MaterialGraphs/Specialized");
        }

        const char* ShaderSource(uint32_t kind)
        {
            switch (kind)
            {
                case ShaderDeferred:
                    return "shader/hlsl/DeferredPS.hlsl";
                case ShaderNanite:
                    return "shader/hlsl/VirtualGeometryOpaquePS.hlsl";
                case ShaderDisplayDetail:
                    return "shader/hlsl/GPUDrivenDisplayDetailCS.hlsl";
                default:
                    return "shader/hlsl/GPUDrivenOpaquePS.hlsl";
            }
        }

        const char* ShaderName(uint32_t kind)
        {
            switch (kind)
            {
                case ShaderDeferred:
                    return "DeferredPS";
                case ShaderNanite:
                    return "NativePS";
                case ShaderDisplayDetail:
                    return "DisplayDetailCS";
                default:
                    return "GpuDrivenPS";
            }
        }

        std::string KeyText(uint64_t key)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(key));
            return text;
        }

        // ---------------------------------------------------------------- HLSL の生成
        uint32_t Bits(float value)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }

        std::string FloatLiteral(const Float4& value)
        {
            char text[96];
            std::snprintf(text, sizeof(text), "asfloat(uint4(0x%08xu, 0x%08xu, 0x%08xu, 0x%08xu))", Bits(value[0]),
                          Bits(value[1]), Bits(value[2]), Bits(value[3]));
            return text;
        }

        // HLSL の (uint)x（0 以上の有限値）
        uint32_t ToUint(float value)
        {
            if (!std::isfinite(value) || value <= 0.0f)
            {
                return 0;
            }
            return value >= 4294967040.0f ? 0xffffffffu : static_cast<uint32_t>(value);
        }

        // (uint4)clamp(x, 0, MG_VM_REGS - 1) の 1 成分
        uint32_t RegisterIndex(float value)
        {
            if (!std::isfinite(value))
            {
                return 0;
            }
            return static_cast<uint32_t>(std::clamp(value, 0.0f, static_cast<float>(kRegisters - 1)));
        }

        std::string RegisterLiteral(const Float4& value)
        {
            char text[64];
            std::snprintf(text, sizeof(text), "uint4(%uu, %uu, %uu, %uu)", RegisterIndex(value[0]),
                          RegisterIndex(value[1]), RegisterIndex(value[2]), RegisterIndex(value[3]));
            return text;
        }

        struct Instruction
        {
            uint32_t Pc = 0;
            uint32_t Op = 0;
            uint32_t Dst = 0;
            uint32_t Length = 1;
            uint32_t ArgTexels = 0;
        };

        // インタープリター（EvaluateMaterialGraphVmInterpreter）と同じ順に命令をたどる。未対応の形は false
        bool Decode(const std::vector<Float4>& texels, std::vector<Instruction>& code, uint32_t& end)
        {
            if (texels.size() < static_cast<size_t>(MaterialGraphVm::kHeaderTexels) || texels.size() + 2 > kMaxTexels)
            {
                return false; // 照合用のテクセル（構造キー・値キー）を置く場所が無い
            }
            const auto& header = texels[0];
            uint32_t pc = ToUint((std::max)(header[1], 0.0f));
            end = (std::min)(ToUint((std::max)(header[2], 0.0f)), kMaxTexels);
            if (end != texels.size() || pc < static_cast<uint32_t>(MaterialGraphVm::kHeaderTexels))
            {
                return false;
            }
            for (uint32_t step = 0; step < kMaxSteps && pc < end; ++step)
            {
                const auto& head = texels[pc];
                Instruction instruction;
                instruction.Pc = pc;
                instruction.Op = ToUint(head[0]);
                instruction.Dst = (std::min)(ToUint((std::max)(head[1], 0.0f)), kRegisters - 1);
                instruction.Length = (std::max)(ToUint(head[2]), 1u);
                instruction.ArgTexels = ToUint(head[3]);
                // 命令がプログラムの外を読むなら（壊れたプログラム）専用化しない
                if (instruction.ArgTexels >= instruction.Length || pc + instruction.Length > end ||
                    pc + 1 + instruction.ArgTexels > end)
                {
                    return false;
                }
                code.push_back(instruction);
                pc += instruction.Length;
            }
            return true;
        }

        uint64_t Fnv(uint64_t hash, const void* data, size_t size)
        {
            const auto* bytes = static_cast<const unsigned char*>(data);
            for (size_t i = 0; i < size; ++i)
            {
                hash = (hash ^ bytes[i]) * 1099511628211ull;
            }
            return hash;
        }

        // 構造キー：時刻と Const 命令の値以外のすべて（命令・レジスタ・即値・出力・フラグ）
        uint64_t StructureKey(const std::vector<Float4>& texels, const std::vector<Instruction>& code,
                              const std::vector<uint8_t>& dims = {})
        {
            std::vector<bool> excluded(texels.size(), false);
            for (const auto& instruction : code)
            {
                if (instruction.Op == kOpConst && instruction.Length > 1 + instruction.ArgTexels)
                {
                    excluded[instruction.Pc + 1 + instruction.ArgTexels] = true;
                }
            }
            uint64_t hash = 14695981039346656037ull;
            hash = Fnv(hash, &kFormatVersion, sizeof(kFormatVersion));
            const uint64_t size = texels.size();
            hash = Fnv(hash, &size, sizeof(size));
            for (size_t i = 0; i < texels.size(); ++i)
            {
                if (excluded[i])
                {
                    continue;
                }
                if (i == 0)
                {
                    hash = Fnv(hash, &texels[0][1], sizeof(float) * 3); // [0].x は時刻
                    continue;
                }
                hash = Fnv(hash, texels[i].data(), sizeof(Float4));
            }
            if (!dims.empty())
            {
                hash = Fnv(hash, dims.data(), dims.size()); // 型が違えば生成コードも違う
            }
            return hash == 0 ? 1 : hash;
        }

        // 照合用テクセル：キーを 16 ビットずつ整数値の float にする（非正規化数や NaN にならない）
        Float4 KeyTexel(uint64_t key)
        {
            return {static_cast<float>(key & 0xffff), static_cast<float>((key >> 16) & 0xffff),
                    static_cast<float>((key >> 32) & 0xffff), static_cast<float>((key >> 48) & 0xffff)};
        }

        // 追加の引数テクセルを読む命令（MaterialGraphVMOps.hlsli で MGVM_ARGS1 / ARGS2 / IMM1 を使うもの）。
        // 命令を足したときはここも合わせる（漏れると不要命令の削除・共通化が誤る）
        //  ARGS1 = pc+2 をレジスタ番号、ARGS2 = pc+3 をレジスタ番号、IMM1 = pc+2+引数テクセル数 を即値として読む
        uint32_t ExtraReads(uint32_t op)
        {
            switch (op)
            {
                case 19: // MG_OP_IF
                case 23: // MG_OP_REMAP
                case 38: // MG_OP_CONVERTNORMAL
                case 57: // MG_OP_TERRAIN_BIOME_COLOR
                case 61: // MG_OP_FLOW_MAP
                    return 1u;
                case 28: // MG_OP_NOISE
                    return 1u | 2u | 4u;
                default:
                    return 0u;
            }
        }

        // 値キー：構造キー + Const 命令の値（2 段目の専用シェーダー用）
        uint64_t ValueKey(uint64_t structure, const std::vector<Float4>& texels, const std::vector<Instruction>& code)
        {
            uint64_t hash = Fnv(14695981039346656037ull, &structure, sizeof(structure));
            const char tag[] = "values";
            hash = Fnv(hash, tag, sizeof(tag));
            for (const auto& instruction : code)
            {
                if (instruction.Op == kOpConst && instruction.Length > 1 + instruction.ArgTexels)
                {
                    hash = Fnv(hash, texels[instruction.Pc + 1 + instruction.ArgTexels].data(), sizeof(Float4));
                }
            }
            return hash == 0 || hash == structure ? hash + 2 : hash;
        }

        // 不要な命令の削除：出力に届かない命令を生成しない。レジスタは使い回されるので、後ろから生存を追う。
        // 読むレジスタは引数テクセル（pc+1 〜 pc+引数テクセル数）の全成分とみなす（多めに残すだけで結果は変わらない）
        std::vector<bool> LiveInstructions(const std::vector<Float4>& texels, const std::vector<Instruction>& code,
                                           const int (&outputs)[12])
        {
            std::vector<bool> keep(code.size(), false);
            std::array<bool, kRegisters> live{};
            for (const int output : outputs)
            {
                if (output >= 0)
                {
                    live[(std::min)(static_cast<uint32_t>(output), kRegisters - 1)] = true;
                }
            }
            for (size_t index = code.size(); index-- > 0;)
            {
                const auto& instruction = code[index];
                if (!live[instruction.Dst])
                {
                    continue;
                }
                keep[index] = true;
                live[instruction.Dst] = false;
                if (instruction.ArgTexels == 0)
                {
                    live[0] = true; // 引数なしでも a〜d は R0 を読む（インタープリターと同じ）
                }
                // 本体は pc+1（a〜d）と、命令によって pc+2（MGVM_ARGS1）/ pc+3（MGVM_ARGS2）をレジスタ番号として読む。
                // 引数テクセルの全成分を読むものとみなす（多めに残すだけで安全）
                const uint32_t extra = ExtraReads(instruction.Op);
                const uint32_t last = (std::max)({instruction.ArgTexels, 1u, (extra & 1u) ? 2u : 0u,
                                                  (extra & 2u) ? 3u : 0u});
                for (uint32_t t = 1; t <= last; ++t)
                {
                    const size_t at = static_cast<size_t>(instruction.Pc) + t;
                    if (at >= texels.size())
                    {
                        // 末尾の先は照合用テクセル（大きな整数 → 最後のレジスタ）か 0
                        live[0] = true;
                        live[kRegisters - 1] = true;
                        continue;
                    }
                    for (const float value : texels[at])
                    {
                        live[RegisterIndex(value)] = true;
                    }
                }
            }
            return keep;
        }

        // シーンのシェーダー（ApplyMaterialGraphSurface / ApplyMaterialGraphNormal）が実際に読む出力。
        // 出力の並び：0 BaseColor 1 Metallic 2 Roughness 3 Normal 4 Emissive 5 Opacity 6 OpacityMask 7 AO
        //             8 Height 9 NormalIntensity 10 Transmission（Height 以降はプレビュー / ベイク専用）
        // Opacity は半透明、OpacityMask はマスクのときだけ読む（サーフェスが分からなければ両方）
        std::array<bool, 12> ConsumedOutputs(uint32_t features)
        {
            std::array<bool, 12> consumed{};
            for (int i = 0; i <= 7; ++i)
            {
                consumed[i] = true;
            }
            if (features != 0xffffffffu)
            {
                const uint32_t surface = (features >> 8u) & 3u;
                consumed[5] = surface == 2u;
                consumed[6] = surface == 1u;
            }
            return consumed;
        }

        // ---------------------------------------------------------------- 生成コードの解析（SSA）
        // レジスタは使い回されるので、命令ごとに「どの値（SSA）を読むか」を求め、値ごとに変数 vN を 1 つ作る。
        // 配列 R[24] を使わないので、動的添字・メモリへの退避が起きない（D3）
        constexpr int kZeroValue = -1; // 初期状態のレジスタ（全成分 0）

        // 分岐の中で実行してはいけない命令（暗黙微分・ddx / ddy / fwidth を使う）
        bool UsesDerivatives(uint32_t op, bool noiseLod)
        {
            switch (op)
            {
                case 36: // TEXSAMPLE
                case 40: // TRIPLANAR（クアッド単位の判定を含む）
                case 49: // SOLIDSTOCHASTIC
                case 50: // ANTIALIASED_MASK
                case 51: // PARALLAX_UV
                case 61: // FLOW_MAP
                    return true;
                case 28: // NOISE：オクターブ LOD の微分は分岐の外で求めて渡す（下の Pinned）
                    (void)noiseLod;
                    return false;
                default:
                    return false;
            }
        }

        // 分岐で省く価値のある重い命令
        bool IsHeavy(uint32_t op)
        {
            switch (op)
            {
                case 22: case 28: case 29: case 31: case 37: case 38: case 39:
                case 52: case 53: case 54: case 55: case 56: case 57: case 58: case 59: case 60:
                case 62: case 63:
                    return true;
                default:
                    return false;
            }
        }

        struct SsaNode
        {
            size_t Index = 0;                 // code の番号（変数名 v<Index>）
            std::array<int, 4> Args{kZeroValue, kZeroValue, kZeroValue, kZeroValue}; // a〜d
            std::vector<std::pair<uint32_t, int>> Extra; // 追加の読み込み（レジスタ番号, 値）
            std::vector<int> Reads;           // 読む値（重複あり）
            int Owner = 0;                    // 0 = 最上位、それ以外 = 遅延評価の枠（番号 + 1）
        };

        // 遅延評価の枠：命令 Root の operand（値 Value）を、条件 Condition が成り立つときだけ計算する（C1）
        struct LazySlot
        {
            int Root = 0;
            int Value = 0;
            std::string Condition;
            std::vector<int> Members; // 枠に入る値（index 順）
            int ConditionValue = kZeroValue;
        };

        std::string ValueName(int value)
        {
            return value == kZeroValue ? std::string("float4(0, 0, 0, 0)") : "v" + std::to_string(value);
        }

        std::string GenerateEmptySurfaceStub()
        {
            return "// MaterialGraphSpecialization が生成（表面グラフなし・変位細部専用）。編集しないこと\n"
                   "#ifndef MATERIAL_GRAPH_SPECIALIZED_INCLUDED\n"
                   "#define MATERIAL_GRAPH_SPECIALIZED_INCLUDED\n"
                   "bool MaterialGraphSpecializedMatches(Texture2D program)\n"
                   "{\n"
                   "    return false;\n"
                   "}\n"
                   "MaterialGraphVmOutput EvaluateMaterialGraphVmSpecialized(uint programSlot, MaterialGraphVmInput input,\n"
                   "                                                         SamplerState materialSampler)\n"
                   "{\n"
                   "    MaterialGraphVmOutput output = (MaterialGraphVmOutput)0;\n"
                   "    output.Out0 = int4(-1, -1, -1, -1);\n"
                   "    output.Out1 = int4(-1, -1, -1, -1);\n"
                   "    output.Out2 = int4(-1, -1, -1, -1);\n"
                   "    return output;\n"
                   "}\n"
                   "#endif\n";
        }

        std::string GenerateSource(const std::vector<Float4>& texels, const std::vector<Instruction>& code,
                                   uint32_t end, uint64_t key, uint64_t valueKey, bool baked,
                                   const std::string& opsPath, uint32_t features = 0xffffffffu,
                                   const std::vector<uint8_t>& dims = {}, bool detailMode = false)
        {
            const auto& header = texels[0];
            const bool worldSolid = (ToUint(header[3]) & 2u) != 0u;
            const bool noiseLod = features != 0xffffffffu && (features & 2048u) != 0u;
            const bool useDerivativeNoiseLod = noiseLod && !detailMode;
            const Float4 keyTexel = KeyTexel(key);
            const Float4 valueTexel = KeyTexel(valueKey);
            const Float4 zero{0, 0, 0, 0};
            // GPU はプログラムの末尾（end）で照合用テクセルを読む。その先は使われない（0 とする）
            auto texel = [&](uint32_t index) -> Float4 {
                return index < end ? texels[index] : (index == end ? keyTexel : (index == end + 1 ? valueTexel : zero));
            };
            int outputs[12];
            for (int i = 0; i < 12; ++i)
            {
                const float value = texels[1 + i / 4][i % 4];
                outputs[i] = std::isfinite(value) ? static_cast<int>(value) : -1;
            }
            // 読まれない出力に届くだけの命令は生成しない（出力の接続 Out0〜2 はそのまま。値だけ既定値にする）
            const auto consumed = ConsumedOutputs(features);
            int liveOutputs[12];
            for (int i = 0; i < 12; ++i)
            {
                if (detailMode)
                {
                    liveOutputs[i] = i == 0 ? outputs[i] : -1;
                }
                else
                {
                    liveOutputs[i] = consumed[i] ? outputs[i] : -1;
                }
            }
            const auto keep = LiveInstructions(texels, code, liveOutputs);

            // ---- 1. SSA 化と共通部分式の削除
            std::array<int, kRegisters> current;
            current.fill(kZeroValue);
            std::vector<SsaNode> nodes;            // 生成する値（index 順）
            std::unordered_map<int, size_t> nodeOf; // 値 → nodes の位置
            std::unordered_map<std::string, int> computed;
            auto appendBytes = [](std::string& keyText, const void* data, size_t size) {
                keyText.append(static_cast<const char*>(data), size);
            };
            for (size_t index = 0; index < code.size(); ++index)
            {
                if (!keep[index])
                {
                    continue; // 出力に届かない命令
                }
                const auto& instruction = code[index];
                const uint32_t pc = instruction.Pc;
                const uint32_t argTexels = instruction.ArgTexels;
                const uint32_t extra = ExtraReads(instruction.Op);
                SsaNode node;
                node.Index = index;
                const Float4 args0 = argTexels > 0 ? texel(pc + 1) : zero;
                // 引数の無い命令（Const / Input / TexCoord）は a〜d を読まない（本体で使わない）。
                // 読むことにすると、定数を先頭へまとめたときに前の値への依存ができてしまう
                if (argTexels > 0)
                {
                    for (int k = 0; k < 4; ++k)
                    {
                        node.Args[k] = current[RegisterIndex(args0[k])];
                        node.Reads.push_back(node.Args[k]);
                    }
                }
                for (uint32_t t = 2; t <= 3; ++t)
                {
                    if ((t == 2 && (extra & 1u)) || (t == 3 && (extra & 2u)))
                    {
                        for (const float component : texel(pc + t))
                        {
                            const uint32_t reg = RegisterIndex(component);
                            node.Extra.emplace_back(reg, current[reg]);
                            node.Reads.push_back(current[reg]);
                        }
                    }
                }
                // 共通部分式：命令・即値・読む値が同じなら同じ値
                std::string keyText;
                appendBytes(keyText, &instruction.Op, sizeof(instruction.Op));
                appendBytes(keyText, &argTexels, sizeof(argTexels));
                appendBytes(keyText, &instruction.Length, sizeof(instruction.Length));
                if (instruction.Op == kOpConst && !baked)
                {
                    appendBytes(keyText, &pc, sizeof(pc)); // 実行時にこの位置から値を読む
                }
                const uint32_t last = (std::max)({instruction.Length - 1, (extra & 4u) ? 2u + argTexels : 0u});
                for (uint32_t t = argTexels + 1; t <= last; ++t)
                {
                    const Float4 value = texel(pc + t);
                    appendBytes(keyText, value.data(), sizeof(Float4)); // 即値（追加の引数テクセルも含む）
                }
                for (const int read : node.Reads)
                {
                    appendBytes(keyText, &read, sizeof(read));
                }
                if (auto found = computed.find(keyText); found != computed.end())
                {
                    current[instruction.Dst] = found->second;
                    continue;
                }
                const int value = static_cast<int>(index);
                computed.emplace(std::move(keyText), value);
                current[instruction.Dst] = value;
                nodeOf[value] = nodes.size();
                nodes.push_back(std::move(node));
            }
            int finalOutputs[12];
            for (int i = 0; i < 12; ++i)
            {
                finalOutputs[i] = liveOutputs[i] >= 0
                                      ? current[(std::min)(static_cast<uint32_t>(liveOutputs[i]), kRegisters - 1)]
                                      : kZeroValue;
            }

            // ---- 2. 使用回数と使う側
            std::unordered_map<int, std::vector<int>> users; // 値 → 読む値（重複あり）
            std::unordered_map<int, int> uses;
            std::unordered_set<int> outputValues;
            for (const auto& node : nodes)
            {
                for (const int read : node.Reads)
                {
                    if (read != kZeroValue)
                    {
                        users[read].push_back(static_cast<int>(node.Index));
                        ++uses[read];
                    }
                }
            }
            for (int i = 0; i < 12; ++i)
            {
                if (finalOutputs[i] != kZeroValue)
                {
                    outputValues.insert(finalOutputs[i]);
                    ++uses[finalOutputs[i]];
                }
            }

            // ---- 3. 遅延評価の枠（C1）：Lerp の b（係数 0 なら不要）、Blend の b（係数 0 なら不要）、If の 3 方向
            std::vector<LazySlot> slots;
            for (const auto& node : nodes)
            {
                const auto& instruction = code[node.Index];
                const uint32_t pc = instruction.Pc;
                const int root = static_cast<int>(node.Index);
                const std::string a = ValueName(node.Args[0]);
                const std::string b = ValueName(node.Args[1]);
                const std::string c = ValueName(node.Args[2]);
                if (instruction.Op == 5 && texel(pc + 1 + instruction.ArgTexels)[0] == 4.0f) // ARITH lerp
                {
                    slots.push_back({root, node.Args[1], "any(" + c + " != 0)", {}, kZeroValue});
                }
                else if (instruction.Op == 5 && texel(pc + 1 + instruction.ArgTexels)[0] == 2.0f &&
                         node.Args[0] != kZeroValue && node.Args[1] != kZeroValue && node.Args[0] != node.Args[1])
                {
                    // ARITH mul：片方が 0 なら、もう片方の重い部分グラフ（ノイズなど）の評価を丸ごと省く。
                    slots.push_back({root, node.Args[1], "any(" + a + " != 0)", {}, node.Args[0]});
                    slots.push_back({root, node.Args[0], "any(" + b + " != 0)", {}, node.Args[1]});
                }
                else if (instruction.Op == 26) // BLEND
                {
                    slots.push_back({root, node.Args[1], c + ".x != 0", {}, kZeroValue});
                }
                else if (instruction.Op == 19 && !node.Extra.empty()) // IF
                {
                    slots.push_back({root, node.Args[2], a + ".x > " + b + ".x", {}, kZeroValue});
                    slots.push_back({root, node.Args[3], a + ".x == " + b + ".x", {}, kZeroValue});
                    slots.push_back({root, node.Extra[0].second,
                                     "!(" + a + ".x > " + b + ".x) && !(" + a + ".x == " + b + ".x)", {}, kZeroValue});
                }
            }
            std::unordered_map<int, int> owner; // 値 → 枠（番号 + 1）
            std::unordered_set<int> pinned;     // 分岐の外で必要（ノイズの微分の入力）
            std::vector<LazySlot> accepted;
            for (auto& slot : slots)
            {
                if (slot.Value == kZeroValue || uses[slot.Value] != 1 || !nodeOf.contains(slot.Value) ||
                    outputValues.contains(slot.Value))
                {
                    continue;
                }
                // 値の番号の大きい順（使う側が先）に、「使う側がすべて枠の中」の値を集める
                std::unordered_set<int> members;
                bool heavy = false;
                std::unordered_set<int> slotPinned;
                for (size_t position = nodeOf[slot.Value] + 1; position-- > 0;)
                {
                    const auto& candidate = nodes[position];
                    const int value = static_cast<int>(candidate.Index);
                    const uint32_t op = code[candidate.Index].Op;
                    bool inside = value == slot.Value;
                    if (!inside && uses[value] > 0 && !outputValues.contains(value))
                    {
                        inside = true;
                        for (const int user : users[value])
                        {
                            inside &= members.contains(user);
                        }
                    }
                    inside = inside && op != static_cast<uint32_t>(kOpConst) &&
                             !UsesDerivatives(op, useDerivativeNoiseLod) && !owner.contains(value) &&
                             !pinned.contains(value) && !slotPinned.contains(value);
                    if (!inside)
                    {
                        continue;
                    }
                    members.insert(value);
                    heavy |= IsHeavy(op);
                    if (op == 28 && useDerivativeNoiseLod)
                    {
                        slotPinned.insert(candidate.Args[0]); // 微分は分岐の外で求めるので、座標は外で計算する
                    }
                }
                if (!heavy || !members.contains(slot.Value))
                {
                    continue;
                }
                // 座標を枠に入れてしまったノイズや、条件値が枠自身・他枠へ入る構成は循環を防ぐため見送る。
                bool valid = true;
                for (const int value : slotPinned)
                {
                    valid &= !members.contains(value);
                }
                if (slot.ConditionValue != kZeroValue &&
                    (members.contains(slot.ConditionValue) || owner.contains(slot.ConditionValue)))
                {
                    valid = false;
                }
                if (!valid)
                {
                    continue;
                }
                const int id = static_cast<int>(accepted.size()) + 1;
                for (const int value : members)
                {
                    owner[value] = id;
                    slot.Members.push_back(value);
                }
                for (const int value : slotPinned)
                {
                    pinned.insert(value);
                }
                std::sort(slot.Members.begin(), slot.Members.end());
                accepted.push_back(slot);
            }
            // 入れ子：内側の枠（Root が小さい）に入った値は、外側の枠の Members に残っていても内側で計算する。
            // 枠は Root の小さい順に確定させたので、owner は内側の枠を指している

            // ---- 4. マスクの早期切り抜き（C2）：マスクに必要な値を先に計算して clip する
            const uint32_t surface = features != 0xffffffffu ? ((features >> 8u) & 3u) : 3u;
            int maskValue = kZeroValue;
            const char* maskSwizzle = ".x";
            if (!detailMode && surface == 1u)
            {
                if (outputs[6] >= 0)
                {
                    maskValue = current[(std::min)(static_cast<uint32_t>(outputs[6]), kRegisters - 1)];
                }
                else if (outputs[0] >= 0)
                {
                    maskValue = current[(std::min)(static_cast<uint32_t>(outputs[0]), kRegisters - 1)];
                    maskSwizzle = ".w";
                }
            }
            std::unordered_set<int> maskSet;
            if (maskValue != kZeroValue)
            {
                std::vector<int> stack{maskValue};
                while (!stack.empty())
                {
                    const int value = stack.back();
                    stack.pop_back();
                    if (value == kZeroValue || !maskSet.insert(value).second)
                    {
                        continue;
                    }
                    for (const int read : nodes[nodeOf[value]].Reads)
                    {
                        stack.push_back(read);
                    }
                    // Root に届いたら、その枠の値（とその入力）も必要（枠の値は Root の直前の分岐で計算する）
                    for (const auto& slot : accepted)
                    {
                        if (slot.Root == value)
                        {
                            for (const int member : slot.Members)
                            {
                                stack.push_back(member);
                            }
                        }
                    }
                }
            }

            // ---- 5. 出力
            std::string s;
            s.reserve(4096 + nodes.size() * 900);
            char line[512];
            s += "// MaterialGraphSpecialization が生成（キー " + KeyText(baked ? valueKey : key) +
                 (baked ? "、値も定数" : "") + (detailMode ? "、変位細部" : "") + "）。編集しないこと\n";
            if (detailMode)
            {
                s += "#ifndef MATERIAL_GRAPH_DETAIL_SPECIALIZED_INCLUDED\n#define MATERIAL_GRAPH_DETAIL_SPECIALIZED_INCLUDED\n";
            }
            else
            {
                s += "#ifndef MATERIAL_GRAPH_SPECIALIZED_INCLUDED\n#define MATERIAL_GRAPH_SPECIALIZED_INCLUDED\n";
            }
            // 構造キー（[end]）。値を定数にした版は値キー（[end + 1]）も照合する
            const char* matchFunction =
                detailMode ? "MaterialGraphDetailSpecializedMatches" : "MaterialGraphSpecializedMatches";
            std::snprintf(line, sizeof(line),
                          "bool %s(Texture2D program)\n{\n"
                          "    bool match = all(program.Load(int3(%u, MG_VM_ROW, 0)) == float4(%.1f, %.1f, %.1f, %.1f));\n",
                          matchFunction, end, keyTexel[0], keyTexel[1], keyTexel[2], keyTexel[3]);
            s += line;
            if (baked)
            {
                std::snprintf(line, sizeof(line),
                              "    match = match && all(program.Load(int3(%u, MG_VM_ROW, 0)) == "
                              "float4(%.1f, %.1f, %.1f, %.1f));\n",
                              end + 1, valueTexel[0], valueTexel[1], valueTexel[2], valueTexel[3]);
                s += line;
            }
            s += "    return match;\n}\n";
            if (detailMode)
            {
                s += "MaterialGraphVmOutput EvaluateMaterialGraphDetailSpecialized(uint programSlot, MaterialGraphVmInput input,\n"
                     "                                                             SamplerState materialSampler,\n"
                     "                                                             float detailNoiseFootprint)\n{\n";
            }
            else
            {
                s += "MaterialGraphVmOutput EvaluateMaterialGraphVmSpecialized(uint programSlot, MaterialGraphVmInput input,\n"
                     "                                                         SamplerState materialSampler)\n{\n";
            }
            s += "    MaterialGraphVmOutput output = (MaterialGraphVmOutput)0;\n"
                 "    Texture2D program = LoadMaterialTexture(programSlot - 1u);\n"
                 "    float time = MGVM_TIME(program.Load(int3(0, MG_VM_ROW, 0)).x);\n";
            s += std::string("    MGVM_DECLARE_CONTEXT(") + (worldSolid ? "true" : "false") + ")\n";
            s += "#define MGVM_INTERPRETER 0\n"
                 "#define MGVM_CASE(x) do {\n"
                 "#define MGVM_END_CASE } while (false);\n"
                 "#define MGVM_DEFAULT do {\n";
            if (detailMode)
            {
                s += "#define MGVM_NOISE_FOOTPRINT detailNoiseFootprint\n";
            }

            std::unordered_set<int> emitted;
            std::unordered_map<int, std::vector<size_t>> slotsOfRoot;
            for (size_t i = 0; i < accepted.size(); ++i)
            {
                slotsOfRoot[accepted[i].Root].push_back(i);
            }
            std::function<void(const SsaNode&, const std::string&)> emitNode;
            std::function<void(int, const std::unordered_set<int>*, const std::string&)> emitScope;

            emitNode = [&](const SsaNode& node, const std::string& indent) {
                const int value = static_cast<int>(node.Index);
                const auto& instruction = code[node.Index];
                const uint32_t pc = instruction.Pc;
                const uint32_t argTexels = instruction.ArgTexels;
                // この命令を Root とする遅延評価の枠を先に出す（値は宣言だけして、条件が成り立つときに計算する）
                if (auto found = slotsOfRoot.find(value); found != slotsOfRoot.end())
                {
                    for (const size_t slotIndex : found->second)
                    {
                        const auto& slot = accepted[slotIndex];
                        s += indent + "float4 " + ValueName(slot.Value) + " = 0; // 使わないときは計算しない\n";
                        s += indent + "[branch] if (" + slot.Condition + ")\n" + indent + "{\n";
                        emitScope(static_cast<int>(slotIndex) + 1, nullptr, indent + "    ");
                        s += indent + "}\n";
                    }
                }
                const bool predeclared = owner.contains(value) && accepted[owner[value] - 1].Value == value;
                std::snprintf(line, sizeof(line), "%s%s%s%s; // [%u] op %u\n", indent.c_str(),
                              predeclared ? "" : "float4 ", ValueName(value).c_str(), predeclared ? "" : " = 0",
                              pc, instruction.Op);
                if (!predeclared)
                {
                    s += line;
                }
                else
                {
                    std::snprintf(line, sizeof(line), "%s// [%u] op %u\n", indent.c_str(), pc, instruction.Op);
                    s += line;
                }
                s += indent + "{\n";
                const std::string inner = indent + "    ";
                const bool hasImmediate = instruction.Length > 1 + argTexels;
                const uint32_t immIndex = pc + 1 + argTexels;
                if (instruction.Op == static_cast<uint32_t>(kOpConst) && hasImmediate && !baked)
                {
                    // パラメーターの値は実行時にプログラムから読む（値の編集で再コンパイルしない）。
                    // スカラーは全成分が同じなので 1 成分だけ読む（後の計算も 1 成分で済む：A1）
                    const bool scalar = node.Index < dims.size() && dims[node.Index] == 1;
                    std::snprintf(line, sizeof(line), "%sfloat4 imm = program.Load(int3(%u, MG_VM_ROW, 0))%s;\n",
                                  inner.c_str(), immIndex, scalar ? ".xxxx" : "");
                    s += line;
                }
                else
                {
                    s += inner + "float4 imm = " + FloatLiteral(hasImmediate ? texel(immIndex) : zero) + ";\n";
                }
                s += inner + "float4 a = " + ValueName(node.Args[0]) + ";\n";
                s += inner + "float4 b = " + ValueName(node.Args[1]) + ";\n";
                s += inner + "float4 c = " + ValueName(node.Args[2]) + ";\n";
                s += inner + "float4 d = " + ValueName(node.Args[3]) + ";\n";
                if (!node.Extra.empty())
                {
                    // 追加の引数（MGVM_ARGS1 / ARGS2 のレジスタ）。添字は定数なので配列は消える
                    s += inner + "float4 R[MG_VM_REGS];\n";
                    s += inner + "[unroll] for (uint r = 0; r < MG_VM_REGS; ++r)\n" + inner + "{\n" + inner +
                         "    R[r] = 0;\n" + inner + "}\n";
                    std::unordered_set<uint32_t> written;
                    for (const auto& [reg, read] : node.Extra)
                    {
                        if (written.insert(reg).second)
                        {
                            std::snprintf(line, sizeof(line), "%sR[%u] = %s;\n", inner.c_str(), reg,
                                          ValueName(read).c_str());
                            s += line;
                        }
                    }
                }
                if (instruction.Op >= 1 && static_cast<int>(instruction.Op) <= kLastOp)
                {
                    s += inner + "float4 result = 0;\n";
                    std::snprintf(line, sizeof(line), "#undef MGVM_OP\n#define MGVM_OP %u\n", instruction.Op);
                    s += line;
                    s += "#undef MGVM_ARGS1\n#define MGVM_ARGS1 " + RegisterLiteral(texel(pc + 2)) + "\n";
                    s += "#undef MGVM_ARGS2\n#define MGVM_ARGS2 " + RegisterLiteral(texel(pc + 3)) + "\n";
                    s += "#undef MGVM_IMM1\n#define MGVM_IMM1 " + FloatLiteral(texel(pc + 2 + argTexels)) + "\n";
                    const bool footprint = instruction.Op == 28 && useDerivativeNoiseLod && owner.contains(value);
                    if (footprint)
                    {
                        s += "#define MGVM_NOISE_FOOTPRINT fp" + std::to_string(value) + "\n";
                    }
                    s += "#include \"" + opsPath + "\"\n";
                    if (footprint)
                    {
                        s += "#undef MGVM_NOISE_FOOTPRINT\n";
                    }
                }
                else
                {
                    s += inner + "float4 result = a; // 未知の命令（インタープリターの default と同じ）\n";
                }
                s += inner + ValueName(value) + " = result;\n" + indent + "}\n";
            };

            // scope：0 = 最上位、それ以外 = 枠。filter があれば、その集合の値だけ（最上位の 2 段階出力用）
            emitScope = [&](int scope, const std::unordered_set<int>* filter, const std::string& indent) {
                for (const auto& node : nodes)
                {
                    const int value = static_cast<int>(node.Index);
                    const int nodeOwner = owner.contains(value) ? owner[value] : 0;
                    if (nodeOwner != scope || emitted.contains(value) || (filter && !filter->contains(value)))
                    {
                        continue;
                    }
                    emitted.insert(value);
                    emitNode(node, indent);
                }
            };

            // ノイズの LOD の微分：座標は枠の外で計算されている（pinned）ので、座標の直後に求める
            // （座標を計算した位置はどの枠の外でも良い。ここでは単純に、座標の値が出た直後に出す）
            std::unordered_map<int, std::vector<int>> footprintsAfter; // 座標の値 → ノイズの値
            if (useDerivativeNoiseLod)
            {
                for (const auto& node : nodes)
                {
                    const int value = static_cast<int>(node.Index);
                    if (code[node.Index].Op == 28 && owner.contains(value))
                    {
                        footprintsAfter[node.Args[0]].push_back(value);
                    }
                }
            }
            if (!footprintsAfter.empty())
            {
                // emitNode を包み、座標の値を出した直後（同じ有効範囲）に微分を出す
                auto base = emitNode;
                emitNode = [&, base](const SsaNode& node, const std::string& indent) {
                    base(node, indent);
                    if (auto found = footprintsAfter.find(static_cast<int>(node.Index)); found != footprintsAfter.end())
                    {
                        for (const int noise : found->second)
                        {
                            const std::string p =
                                "clamp(" + ValueName(static_cast<int>(node.Index)) + ".xyz, -10000.0f, 10000.0f)";
                            s += indent + "const float fp" + std::to_string(noise) + " = max(length(ddx(" + p +
                                 ")), length(ddy(" + p + ")));\n";
                        }
                    }
                };
                // 座標が初期値（0）のまま、または定数の前に出るノイズ：微分は 0
                if (auto found = footprintsAfter.find(kZeroValue); found != footprintsAfter.end())
                {
                    for (const int noise : found->second)
                    {
                        s += "    const float fp" + std::to_string(noise) + " = 0.0f;\n";
                    }
                }
            }

            // 定数（プログラムからの読み込み）を最初にまとめて出す：互いに依存しないので読み込みの待ちが重なる（D1 / D2）
            std::unordered_set<int> constants;
            for (const auto& node : nodes)
            {
                const int value = static_cast<int>(node.Index);
                if (code[node.Index].Op == static_cast<uint32_t>(kOpConst) && !owner.contains(value))
                {
                    constants.insert(value);
                }
            }
            emitScope(0, &constants, "    ");
            if (maskValue != kZeroValue)
            {
                // マスクに必要な値だけ先に計算して切り抜く（捨てる画素では、残りのグラフを計算しない）
                emitScope(0, &maskSet, "    ");
                s += "#ifndef SHADER_VISIBILITY_RESOLVE\n";
                s += "    clip(" + ValueName(maskValue) + maskSwizzle + " - g_MaterialGraphClipThreshold);\n";
                s += "#endif\n";
            }
            emitScope(0, nullptr, "    ");
            if (detailMode)
            {
                s += "#undef MGVM_NOISE_FOOTPRINT\n";
            }
            s += "#undef MGVM_INTERPRETER\n#undef MGVM_OP\n#undef MGVM_CASE\n#undef MGVM_END_CASE\n#undef MGVM_DEFAULT\n"
                 "#undef MGVM_ARGS1\n#undef MGVM_ARGS2\n#undef MGVM_IMM1\n";
            // 出力（インタープリターと同じ既定値）
            std::snprintf(line, sizeof(line),
                          "    output.Active = true;\n    output.Out0 = int4(%d, %d, %d, %d);\n"
                          "    output.Out1 = int4(%d, %d, %d, %d);\n    output.Out2 = int4(%d, %d, %d, %d);\n",
                          outputs[0], outputs[1], outputs[2], outputs[3], outputs[4], outputs[5], outputs[6], outputs[7],
                          outputs[8], outputs[9], outputs[10], outputs[11]);
            s += line;
            struct Field
            {
                const char* Name;
                const char* Swizzle;
                const char* Default;
            };
            const Field fields[11] = {{"BaseColor", "", "float4(1, 1, 1, 1)"},
                                      {"Metallic", ".x", "0.0f"},
                                      {"Roughness", ".x", "0.5f"},
                                      {"Normal", ".xyz", "float3(0, 0, 1)"},
                                      {"Emissive", ".xyz", "float3(0, 0, 0)"},
                                      {"Opacity", ".x", "1.0f"},
                                      {"OpacityMask", ".x", "1.0f"},
                                      {"AO", ".x", "1.0f"},
                                      {"Height", ".x", "0.0f"},
                                      {"NormalIntensity", ".x", "1.0f"},
                                      {"Transmission", ".x", "0.0f"}};
            for (int i = 0; i < 11; ++i)
            {
                if (liveOutputs[i] >= 0)
                {
                    std::snprintf(line, sizeof(line), "    output.%s = %s%s;\n", fields[i].Name,
                                  ValueName(finalOutputs[i]).c_str(), fields[i].Swizzle);
                }
                else
                {
                    std::snprintf(line, sizeof(line), "    output.%s = %s;\n", fields[i].Name, fields[i].Default);
                }
                s += line;
            }
            s += "    return output;\n}\n#endif\n";
            return s;
        }

        // ---------------------------------------------------------------- ワーカー
        bool WriteText(const std::filesystem::path& path, const std::string& text)
        {
            {
                std::ifstream existing(path, std::ios::binary);
                if (existing)
                {
                    std::string current((std::istreambuf_iterator<char>(existing)), std::istreambuf_iterator<char>());
                    if (current == text)
                    {
                        return true; // 同じ内容（DXC のキャッシュはソースのハッシュで引くので書き直さない）
                    }
                }
            }
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            const auto temporary = path.wstring() + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
            {
                std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
                stream.write(text.data(), static_cast<std::streamsize>(text.size()));
                if (!stream)
                {
                    return false;
                }
            }
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            {
                std::filesystem::remove(temporary, error);
                return false;
            }
            return true;
        }

        ComPtr<ID3DBlob> CompileFile(const std::filesystem::path& file, bool raytracing, bool filter, const char* profile,
                                     std::string& error)
        {
            std::vector<D3D_SHADER_MACRO> defines;
            if (raytracing)
            {
                defines.push_back({"SHADER_RAYTRACING", "1"});
            }
            if (filter)
            {
                defines.push_back({"MG_SPECIALIZED_FILTER", "1"});
            }
            defines.push_back({nullptr, nullptr});
            ComPtr<ID3DBlob> blob, diagnostics;
            const HRESULT result =
                DxcCompileFromFileCompat(file.wstring().c_str(), defines.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE, "main",
                                         profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &diagnostics);
            if (FAILED(result) || !blob)
            {
                error = diagnostics ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                                                  diagnostics->GetBufferSize())
                                    : "DXC failed (HRESULT " + std::to_string(static_cast<unsigned>(result)) + ")";
                return nullptr;
            }
            return blob;
        }

        void ReportFailure(Shared& shared, const std::string& what, const std::string& error)
        {
            WriteGraphicsLog("MaterialGraphSpecialization: %s failed: %s\n", what.c_str(), error.c_str());
            std::lock_guard lock(shared.Mutex);
            ++shared.Stats.FailedShaders;
            shared.Stats.LastError = what + ": " + error.substr(0, 1024);
        }

        // 専用ピクセルシェーダー（ワーカー）。完成済みならそれを返す
        ComPtr<ID3DBlob> EnsureShader(Shared& shared, uint64_t key, uint32_t kind)
        {
            std::string source;
            std::vector<Float4> texels;
            bool baked = false;
            std::string detailSource;
            std::vector<Float4> detailTexels;
            std::vector<uint8_t> detailDims;
            bool detailBaked = false;
            uint32_t features = 0xffffffffu;
            std::vector<uint8_t> dims;
            bool raytracing = false;
            {
                std::unique_lock lock(shared.Mutex);
                for (;;)
                {
                    auto found = shared.Programs.find(key);
                    if (found == shared.Programs.end() || shared.Stop)
                    {
                        return nullptr;
                    }
                    auto& record = found->second.Shaders[kind];
                    if (record.Status == Ready)
                    {
                        return record.Blob;
                    }
                    if (record.Status == Failed)
                    {
                        return nullptr;
                    }
                    if (record.Status != Compiling)
                    {
                        record.Status = Compiling; // 同じシェーダーを別のワーカーが重ねてコンパイルしない
                        source = found->second.Source;
                        texels = found->second.Texels;
                        dims = found->second.Dims;
                        baked = found->second.Baked;
                        detailSource = found->second.DetailSource;
                        detailTexels = found->second.DetailTexels;
                        detailDims = found->second.DetailDims;
                        detailBaked = found->second.DetailBaked;
                        features = found->second.Features;
                        break;
                    }
                    shared.Done.wait(lock);
                }
                raytracing = shared.Raytracing;
            }
            static const std::string opsPath = Slashes("shader/hlsl/MaterialGraphVMOps.hlsli");
            if (source.empty())
            {
                if (!texels.empty())
                {
                    // HLSL は必要になったときに作る（値を変えるたびに登録される 2 段目の版は、多くがコンパイルされない）
                    std::vector<Instruction> code;
                    uint32_t end = 0;
                    if (Decode(texels, code, end) && !code.empty())
                    {
                        const uint64_t structure = StructureKey(texels, code, dims);
                        source = GenerateSource(texels, code, end, structure, ValueKey(structure, texels, code), baked,
                                                opsPath, features, dims, false);
                    }
                }
                else if (!detailTexels.empty())
                {
                    // 変位細部のみを持つマテリアルでは空の表面スタブを出し、汎用 VM インタープリターを除外する。
                    source = GenerateEmptySurfaceStub();
                }
                std::lock_guard lock(shared.Mutex);
                if (auto found = shared.Programs.find(key); found != shared.Programs.end())
                {
                    found->second.Source = source;
                }
            }
            if (detailSource.empty() && !detailTexels.empty())
            {
                std::vector<Instruction> detailCode;
                uint32_t detailEnd = 0;
                if (Decode(detailTexels, detailCode, detailEnd) && !detailCode.empty())
                {
                    const uint64_t detailStructure = StructureKey(detailTexels, detailCode, detailDims);
                    detailSource = GenerateSource(detailTexels, detailCode, detailEnd, detailStructure,
                                                  ValueKey(detailStructure, detailTexels, detailCode), detailBaked,
                                                  opsPath, features, detailDims, true);
                }
                std::lock_guard lock(shared.Mutex);
                if (auto found = shared.Programs.find(key); found != shared.Programs.end())
                {
                    found->second.DetailSource = detailSource;
                }
            }
            const auto start = std::chrono::steady_clock::now();
            const auto directory = OutputDirectory();
            const auto programFile = directory / (KeyText(key) + ".hlsli");
            const auto detailProgramFile = directory / (KeyText(key) + "_detail.hlsli");
            const auto wrapperFile = directory / (KeyText(key) + "_" + ShaderName(kind) + ".hlsl");
            const bool hasDetail = !detailSource.empty();
            std::string wrapper = "// MaterialGraphSpecialization が生成。編集しないこと\n";
            wrapper += "#define MG_SPECIALIZED_PROGRAM_FILE \"" + Slashes(programFile) + "\"\n";
            if (hasDetail)
            {
                wrapper += "#define MG_SPECIALIZED_DETAIL_FILE \"" + Slashes(detailProgramFile) + "\"\n";
            }
            if (baked || detailBaked)
            {
                // 値も定数の版：オクターブ数などが定数になるので、ノイズのループを展開させる
                wrapper += "#define MG_NOISE_OCTAVE_LOOP\n";
            }
            if (features != 0xffffffffu)
            {
                char define[64];
                std::snprintf(define, sizeof(define), "#define MG_SPEC_FEATURES 0x%08xu\n", features);
                wrapper += define;
                if (features & 2048u)
                {
                    wrapper += "#define MG_SPEC_NOISE_LOD 1\n"; // 画素に収まらないノイズのオクターブを省く
                }
                // POM（ビット 0）を使わない Nanite 専用 PS は深度出力を外し、Early-Z と VRS 2x2 を有効にする。
                if (kind == ShaderNanite && (features & 1u) == 0u)
                {
                    wrapper += "#define VIRTUAL_GEOMETRY_NO_DEPTH_EXPORT 1\n";
                }
            }
            const bool compute = kind == ShaderDisplayDetail;
            if (compute)
            {
                // 専用版を使うのはラスター G-buffer のフレーム（マテリアルのあるシーンはコンピュート G-buffer を使わない）
                wrapper += "#define DISPLAY_DETAIL_RASTER_IDS 1\n";
            }
            wrapper += "#include \"" + Slashes(ShaderSource(kind)) + "\"\n";
            std::string error;
            ComPtr<ID3DBlob> blob;
            const bool wroteDetail = !hasDetail || WriteText(detailProgramFile, detailSource);
            if (source.empty() || !WriteText(programFile, source) || !wroteDetail || !WriteText(wrapperFile, wrapper))
            {
                error = "cannot write " + Slashes(wrapperFile);
            }
            else
            {
                // 合成はクアッド演算とコンピュートの微分を使うので SM 6.6。ピクセルシェーダーも SM 6.6 対応 GPU では
                // IsHelperLane() を有効にするため ps_6_6 を使う（レイトレーシングの影は compute では使わない）。
                const char* pixelProfile =
                    GraphicsDevice::GetFeatureCapabilities().BindlessResources ? "ps_6_6" : "ps_6_5";
                blob = CompileFile(wrapperFile, raytracing && !compute, false, compute ? "cs_6_6" : pixelProfile, error);
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (!blob)
            {
                ReportFailure(shared, KeyText(key) + " " + ShaderName(kind), error);
            }
            std::lock_guard lock(shared.Mutex);
            shared.Stats.LastCompileSeconds = seconds;
            shared.Done.notify_all();
            auto found = shared.Programs.find(key);
            if (found == shared.Programs.end())
            {
                return blob; // 途中で捨てられた
            }
            auto& record = found->second.Shaders[kind];
            record.Status = blob ? Ready : Failed;
            record.Blob = blob;
            if (blob && kind == ShaderDeferred)
            {
                record.VirtualPath = "mgspec:" + KeyText(key) + ":DeferredPS";
            }
            return blob;
        }

        // 絞り込み付きの頂点 / メッシュシェーダー（ワーカー）
        ComPtr<ID3DBlob> EnsureFilter(Shared& shared, Pipeline pipeline)
        {
            // GPU 駆動は区画ごとのコマンド列を元の頂点シェーダーで描くので、差し替えは要らない。
            // メッシュレットは区画の先頭から読む版（MG_SPECIALIZED_FILTER = 区画レコードの +8 を足す）
            if (pipeline != Pipeline::Meshlet)
            {
                return nullptr;
            }
            const size_t index = 1;
            bool raytracing = false;
            {
                std::unique_lock lock(shared.Mutex);
                auto& record = shared.Filters[index];
                while (record.Status == Compiling && !shared.Stop)
                {
                    shared.Done.wait(lock);
                }
                if (record.Status == Ready || record.Status == Failed || shared.Stop)
                {
                    return record.Blob;
                }
                record.Status = Compiling;
                raytracing = shared.Raytracing;
            }
            std::string error;
            ComPtr<ID3DBlob> blob;
            (void)raytracing;
            // メッシュシェーダーは LoadShaderBlob でも定義なしでコンパイルされる
            blob = CompileFile("shader/hlsl/MeshletMS.hlsl", false, true, "ms_6_5", error);
            if (!blob)
            {
                ReportFailure(shared, "MeshletMS segmented", error);
            }
            std::lock_guard lock(shared.Mutex);
            shared.Done.notify_all();
            auto& record = shared.Filters[index];
            record.Status = blob ? Ready : Failed;
            record.Blob = blob;
            return blob;
        }

        void Process(Shared& shared, const Job& job)
        {
            if (job.Target == 0)
            {
                EnsureShader(shared, job.Key, ShaderDeferred);
                return;
            }
            const size_t path = static_cast<size_t>(job.Path);
            PipelineFactory factory;
            {
                std::lock_guard lock(shared.Mutex);
                factory = shared.Factories[path];
            }
            ComPtr<ID3DBlob> filter = EnsureFilter(shared, job.Path);
            ComPtr<ID3DBlob> pixel;
            bool ok = factory != nullptr && (job.Path != Pipeline::Meshlet || filter);
            if (ok && job.Key != 0)
            {
                pixel = EnsureShader(shared, job.Key, ShaderFor(job.Path));
                ok = pixel != nullptr;
            }
            ComPtr<ID3D12PipelineState> pso;
            if (ok)
            {
                HRESULT result = E_FAIL;
                try
                {
                    result = factory(filter.Get(), pixel.Get(), pso);
                }
                catch (const std::exception& exception)
                {
                    WriteGraphicsLog("MaterialGraphSpecialization: pipeline exception: %s\n", exception.what());
                }
                if (FAILED(result) || !pso)
                {
                    pso.Reset();
                    ReportFailure(shared, (job.Key ? KeyText(job.Key) : std::string("generic")) + " pipeline",
                                  "CreatePipelineState HRESULT " + std::to_string(static_cast<unsigned>(result)));
                }
            }
            std::lock_guard lock(shared.Mutex);
            PipelineRecord* record = nullptr;
            if (job.Key == 0)
            {
                record = &shared.Generic[job.Path == Pipeline::GpuDriven ? 0 : 1];
            }
            else if (auto found = shared.Programs.find(job.Key); found != shared.Programs.end())
            {
                record = &found->second.Pipelines[path];
            }
            if (!record)
            {
                return;
            }
            if (record->Generation != job.Generation || shared.Generations[path] != job.Generation)
            {
                record->Status = Idle; // 経路が作り直された：次の要求でやり直す
                return;
            }
            record->Status = pso ? Ready : Failed;
            record->Pso = pso;
        }

        void WorkerMain(std::shared_ptr<Shared> shared)
        {
            for (;;)
            {
                Job job;
                {
                    std::unique_lock lock(shared->Mutex);
                    shared->Wake.wait(lock, [&] { return shared->Stop || !shared->Queue.empty(); });
                    if (shared->Stop)
                    {
                        return;
                    }
                    job = shared->Queue.front();
                    shared->Queue.pop_front();
                }
                BackgroundTasks::Scope task("マテリアルの専用シェーダー");
                try
                {
                    Process(*shared, job);
                }
                catch (const std::exception& exception)
                {
                    WriteGraphicsLog("MaterialGraphSpecialization: worker exception: %s\n", exception.what());
                }
            }
        }

        // 呼び出し側が Mutex を持っていること
        void Enqueue(Shared& shared, const Job& job)
        {
            if (shared.Stop)
            {
                return;
            }
            shared.Queue.push_back(job);
            // コンパイルは並列（CPU の 1/4、1〜3 本）。DXC はスレッドごとのインスタンス
            const uint32_t wanted = std::clamp(std::thread::hardware_concurrency() / 4u, 1u, 3u);
            if (shared.Workers < wanted)
            {
                ++shared.Workers;
                std::thread(WorkerMain, SharedState()).detach();
            }
            shared.Wake.notify_one();
        }

        void Retire(Shared& shared, ComPtr<ID3D12PipelineState>& pso)
        {
            if (pso)
            {
                shared.Retired.emplace_back(shared.Frame, std::move(pso));
                pso.Reset();
            }
        }

        // 経路の PSO を返す / 依頼する（呼び出し側が Mutex を持っていること）
        ID3D12PipelineState* Request(Shared& shared, PipelineRecord& record, uint64_t key, Pipeline pipeline)
        {
            const size_t path = static_cast<size_t>(pipeline);
            const uint64_t generation = shared.Generations[path];
            if (record.Generation != generation)
            {
                Retire(shared, record.Pso);
                record.Status = Idle;
                record.Generation = generation;
            }
            if (record.Status == Ready)
            {
                return record.Pso.Get();
            }
            if (record.Status == Idle && shared.Factories[path])
            {
                record.Status = Queued;
                Enqueue(shared, {key, 1, pipeline, generation});
            }
            return nullptr;
        }
    } // namespace

    Settings& GetSettings()
    {
        return SettingsData();
    }

    void SetPipelineFactory(Pipeline pipeline, PipelineFactory factory)
    {
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        const size_t path = static_cast<size_t>(pipeline);
        shared.Factories[path] = std::move(factory);
        ++shared.Generations[path];
        shared.Raytracing = Raytracing::IsAvailable();
    }

    RegisterResult Register(std::vector<std::array<float, 4>>& texels, const std::vector<uint8_t>& dims)
    {
        std::vector<Instruction> code;
        uint32_t end = 0;
        if (!Decode(texels, code, end) || code.empty())
        {
            return {};
        }
        RegisterResult result;
        result.Key = StructureKey(texels, code, dims);
        result.ValueKey = ValueKey(result.Key, texels, code);
        auto& shared = *SharedState();
        {
            std::lock_guard lock(shared.Mutex);
            // 1 段目（構造だけ固定）と 2 段目（値も定数）。HLSL はコンパイルするときに作る
            auto& structure = shared.Programs[result.Key];
            if (structure.Texels.empty())
            {
                structure.Texels = texels;
                structure.Dims = dims;
                structure.InstructionCount = static_cast<uint32_t>(code.size());
            }
            structure.LastUsed = shared.Frame;
            auto& values = shared.Programs[result.ValueKey];
            if (values.Texels.empty())
            {
                values.Texels = texels;
                values.Dims = dims;
                values.Baked = true;
            }
            values.LastUsed = shared.Frame;
            shared.Raytracing = Raytracing::IsAvailable();
        }
        texels.push_back(KeyTexel(result.Key));
        texels.push_back(KeyTexel(result.ValueKey));
        return result;
    }

    namespace
    {
        // 機能・変位細部による専用化の版のキー（呼び出し側が Mutex を持っていること）。元のプログラムの記録を写して作る
        uint64_t VariantKey(Shared& shared, uint64_t key, uint32_t features, uint64_t detailKey = 0)
        {
            if (key == 0 && detailKey == 0)
            {
                return 0;
            }
            if (detailKey == 0 && features == 0xffffffffu)
            {
                return key;
            }
            auto surfaceBase = shared.Programs.end();
            if (key != 0)
            {
                surfaceBase = shared.Programs.find(key);
                if (surfaceBase == shared.Programs.end())
                {
                    return 0;
                }
                surfaceBase->second.LastUsed = shared.Frame; // 版から作り直せるよう、元も使用中にしておく
            }
            auto detailBase = shared.Programs.end();
            if (detailKey != 0)
            {
                detailBase = shared.Programs.find(detailKey);
                if (detailBase == shared.Programs.end())
                {
                    return 0;
                }
                detailBase->second.LastUsed = shared.Frame;
            }
            uint64_t variant = Fnv(14695981039346656037ull, &key, sizeof(key));
            variant = Fnv(variant, &features, sizeof(features));
            if (detailKey != 0)
            {
                variant = Fnv(variant, &detailKey, sizeof(detailKey));
                const char detailTag[] = "detail";
                variant = Fnv(variant, detailTag, sizeof(detailTag));
            }
            const char tag[] = "features";
            variant = Fnv(variant, tag, sizeof(tag));
            while (variant == 0 || variant == key || variant == detailKey)
            {
                variant += 3;
            }
            auto found = shared.Programs.find(variant);
            if (found == shared.Programs.end())
            {
                ProgramRecord record;
                if (surfaceBase != shared.Programs.end())
                {
                    record.Texels = surfaceBase->second.Texels;
                    record.Dims = surfaceBase->second.Dims;
                    record.Baked = surfaceBase->second.Baked;
                }
                if (detailBase != shared.Programs.end())
                {
                    record.DetailTexels = detailBase->second.Texels;
                    record.DetailDims = detailBase->second.Dims;
                    record.DetailBaked = detailBase->second.Baked;
                }
                record.Features = features;
                record.LastUsed = shared.Frame;
                shared.Programs.emplace(variant, std::move(record));
            }
            else
            {
                found->second.LastUsed = shared.Frame;
            }
            return variant;
        }
    } // namespace

    ID3D12PipelineState* SelectPipeline(uint64_t key, uint64_t valueKey, bool valuesStable, uint32_t features,
                                        Pipeline pipeline, uint64_t detailKey, uint64_t detailValueKey,
                                        bool detailValuesStable)
    {
        uint64_t stage1Key = 0;
        uint64_t stage2Key = 0;
        {
            auto& shared = *SharedState();
            std::lock_guard lock(shared.Mutex);
            stage1Key = VariantKey(shared, key, features, detailKey);
            const bool surfaceCanBake = key == 0 || (valuesStable && valueKey != 0);
            const bool detailCanBake = detailKey == 0 || (detailValuesStable && detailValueKey != 0);
            const bool hasBakedPart = (key != 0 && valuesStable && valueKey != 0) ||
                                      (detailKey != 0 && detailValuesStable && detailValueKey != 0);
            if (surfaceCanBake && detailCanBake && hasBakedPart)
            {
                const uint64_t bakedSurface = key != 0 ? valueKey : 0;
                const uint64_t bakedDetail = detailKey != 0 ? detailValueKey : 0;
                stage2Key = VariantKey(shared, bakedSurface, features, bakedDetail);
            }
        }
        // 値の編集が止まっていれば 2 段目（値も定数）を作って使う。
        // 1 段目が既に準備済みなら 2 段目の完成まで使い続け、未作成なら 2 段目だけコンパイルする。
        if (stage2Key != 0)
        {
            if (auto* pso = SpecializedPipeline(stage2Key, pipeline))
            {
                return pso;
            }
            if (stage1Key != 0)
            {
                auto& shared = *SharedState();
                std::lock_guard lock(shared.Mutex);
                const size_t path = static_cast<size_t>(pipeline);
                const uint64_t generation = shared.Generations[path];
                auto foundStage1 = shared.Programs.find(stage1Key);
                if (foundStage1 != shared.Programs.end())
                {
                    auto& stage1Record = foundStage1->second.Pipelines[path];
                    if (stage1Record.Generation == generation && stage1Record.Status == Ready && stage1Record.Pso)
                    {
                        foundStage1->second.LastUsed = shared.Frame;
                        return stage1Record.Pso.Get();
                    }
                }
                auto foundStage2 = shared.Programs.find(stage2Key);
                if (foundStage2 != shared.Programs.end() &&
                    foundStage2->second.Pipelines[path].Status != Failed)
                {
                    return nullptr;
                }
            }
        }
        return SpecializedPipeline(stage1Key, pipeline);
    }

    ID3D12PipelineState* SpecializedPipeline(uint64_t key, Pipeline pipeline)
    {
        if (!SettingsData().Enabled || key == 0)
        {
            return nullptr;
        }
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        auto found = shared.Programs.find(key);
        if (found == shared.Programs.end())
        {
            return nullptr;
        }
        found->second.LastUsed = shared.Frame;
        return Request(shared, found->second.Pipelines[static_cast<size_t>(pipeline)], key, pipeline);
    }

    ID3D12PipelineState* GenericPipeline(Pipeline pipeline)
    {
        if (!SettingsData().Enabled || pipeline == Pipeline::Nanite)
        {
            return nullptr;
        }
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        return Request(shared, shared.Generic[pipeline == Pipeline::GpuDriven ? 0 : 1], 0, pipeline);
    }

    const char* ResolveDeferredPixelShader(uint64_t runtimeHandle, const char* psPath)
    {
        if (!SettingsData().Enabled || runtimeHandle == 0 || !psPath || !PsoManager::IsDeferredMrtScenePass())
        {
            return psPath;
        }
        // 汎用のディファード（DeferredPS）を使うメッシュだけ（トゥーン等の別シェーダーはそのまま）
        string deferredPath = ResolvePixelShaderPathForRenderMode(psPath, RenderMode::DEFERRED);
        replace(deferredPath.begin(), deferredPath.end(), '\\', '/');
        if (!RendererPathEndsWith(deferredPath, "/DeferredPS.cso"))
        {
            return psPath;
        }
        const auto* runtime = MaterialManager::FindRuntime(runtimeHandle);
        if (!runtime || !runtime->GraphActive || !runtime->GraphPublished || runtime->GraphSpecializationKey == 0)
        {
            return psPath;
        }
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        // 準備できていればその仮想パス、まだなら裏でコンパイルを依頼して nullptr
        const uint32_t features = MaterialManager::SpecializationFeatures(*runtime);
        auto request = [&](uint64_t key) -> const char* {
            key = VariantKey(shared, key, features);
            auto found = shared.Programs.find(key);
            if (key == 0 || found == shared.Programs.end())
            {
                return nullptr;
            }
            found->second.LastUsed = shared.Frame;
            auto& record = found->second.Shaders[ShaderDeferred];
            if (record.Status == Ready && !record.VirtualPath.empty())
            {
                return record.VirtualPath.c_str();
            }
            if (record.Status == Idle)
            {
                record.Status = Queued;
                Enqueue(shared, {key, 0, Pipeline::GpuDriven, 0});
            }
            return nullptr;
        };
        if (runtime->GraphValuesStable)
        {
            if (const char* baked = request(runtime->GraphValueKey))
            {
                return baked;
            }
        }
        const char* structure = request(runtime->GraphSpecializationKey);
        return structure ? structure : psPath;
    }

    bool LoadVirtualShader(const char* path, ID3DBlob** blob)
    {
        if (!path || !blob || std::strncmp(path, "mgspec:", 7) != 0)
        {
            return false;
        }
        *blob = nullptr;
        const uint64_t key = std::strtoull(path + 7, nullptr, 16);
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        auto found = shared.Programs.find(key);
        if (found == shared.Programs.end())
        {
            return false;
        }
        auto& record = found->second.Shaders[ShaderDeferred];
        if (record.Status != Ready || !record.Blob)
        {
            return false;
        }
        *blob = record.Blob.Get();
        (*blob)->AddRef();
        return true;
    }

    D3D12_GPU_VIRTUAL_ADDRESS UploadTable(const std::vector<uint32_t>& values)
    {
        // フレームごとの領域を順に使う一時アップロード（GPU が読み終わる 3 フレーム後まで上書きしない）
        constexpr uint64_t kRegion = 256 * 1024;
        constexpr uint32_t kRegions = RendererState::g_kFRAME_COUNT + 1;
        static ComPtr<ID3D12Resource> buffer;
        static uint8_t* mapped = nullptr;
        static uint64_t lastFrame = UINT64_MAX;
        static uint32_t region = 0;
        static uint64_t cursor = 0;
        if (!buffer)
        {
            auto* device = GraphicsDevice::GetDevice();
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(kRegion * kRegions);
            if (!device || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                  D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                                  IID_PPV_ARGS(&buffer))))
            {
                buffer.Reset();
                return 0;
            }
            buffer->SetName(L"Material graph specialization tables");
            const D3D12_RANGE none{0, 0};
            if (FAILED(buffer->Map(0, &none, reinterpret_cast<void**>(&mapped))))
            {
                buffer.Reset();
                mapped = nullptr;
                return 0;
            }
        }
        const uint64_t frame = SharedState()->Frame;
        if (frame != lastFrame)
        {
            lastFrame = frame;
            region = (region + 1) % kRegions;
            cursor = 0;
        }
        const uint64_t bytes = (std::max<uint64_t>)(values.size(), 1) * 4;
        const uint64_t aligned = (bytes + 255) & ~uint64_t(255);
        if (cursor + aligned > kRegion)
        {
            return 0;
        }
        const uint64_t offset = region * kRegion + cursor;
        cursor += aligned;
        if (values.empty())
        {
            std::memset(mapped + offset, 0, 4);
        }
        else
        {
            std::memcpy(mapped + offset, values.data(), values.size() * 4);
        }
        return buffer->GetGPUVirtualAddress() + offset;
    }

    namespace
    {
        using Priority::Candidate;

        std::vector<Candidate> Candidates(uint8_t usageBits, size_t& materialCount, size_t maximum,
                                          bool animatedOnly = false)
        {
            std::vector<Candidate> result;
            materialCount = 0;
            if (!SettingsData().Enabled || maximum == 0)
            {
                return result;
            }
            static std::vector<MaterialManager::SpecializedGraph> graphs;
            static std::vector<uint8_t> usage;
            MaterialManager::CollectSpecializedGraphs(graphs);
            if (graphs.empty())
            {
                return result;
            }
            GpuScene::MaterialPathUsage(usage);
            materialCount = usage.size();
            for (const auto& graph : graphs)
            {
                if (animatedOnly && !graph.UsesTime)
                {
                    continue; // 表示解像度での再評価は時間で動くマテリアルのみ
                }
                const uint32_t material = GpuScene::FindAssetMaterial(graph.Handle);
                if (material < usage.size() && (usage[material] & usageBits) != 0)
                {
                    result.push_back({material, graph.Key, graph.ValueKey, graph.ValuesStable, graph.DetailKey,
                                      graph.DetailValueKey, graph.DetailValuesStable, graph.Features});
                }
            }
            auto& shared = *SharedState();
            Priority::Order(result, maximum, shared.Mutex, shared.Programs);
            return result;
        }

        // ---------------------------------------------------------------- 振り分け（MaterialGraphPartitionCS）
        struct PartitionPipelines
        {
            bool Tried = false;
            ComPtr<ID3D12RootSignature> Root;
            ComPtr<ID3D12PipelineState> Clear, Commands, MeshletCount, MeshletPrefix, MeshletScatter;
        };

        struct PartitionBuffers
        {
            ComPtr<ID3D12Resource> Items, Counters;
            uint64_t ItemBytes = 0;
            D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
        };

        PartitionPipelines& Partition()
        {
            static PartitionPipelines pipelines;
            return pipelines;
        }

        bool InitializePartition()
        {
            auto& p = Partition();
            if (p.Tried)
            {
                return p.MeshletScatter != nullptr;
            }
            p.Tried = true;
            auto* device = GraphicsDevice::GetDevice();
            CD3DX12_ROOT_PARAMETER parameters[7];
            for (uint32_t i = 0; i < 4; ++i)
            {
                parameters[i].InitAsShaderResourceView(i);
            }
            parameters[4].InitAsUnorderedAccessView(0);
            parameters[5].InitAsUnorderedAccessView(1);
            parameters[6].InitAsConstants(4, 0);
            CD3DX12_ROOT_SIGNATURE_DESC description(7, parameters);
            ComPtr<ID3DBlob> blob, error;
            if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
                FAILED(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&p.Root))))
            {
                WriteGraphicsLog("MaterialGraphSpecialization: partition root signature failed\n");
                return false;
            }
            auto compile = [&](const char* entry, ComPtr<ID3D12PipelineState>& output) {
                ComPtr<ID3DBlob> shader, diagnostics;
                const HRESULT compiled = DxcCompileFromFileCompat(
                    L"shader/hlsl/MaterialGraphPartitionCS.hlsl", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
                    "cs_6_5", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &diagnostics);
                if (FAILED(compiled) || !shader)
                {
                    WriteGraphicsLog("MaterialGraphSpecialization: %s failed: %s\n", entry,
                                     diagnostics ? static_cast<const char*>(diagnostics->GetBufferPointer()) : "");
                    return false;
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = p.Root.Get();
                desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
                return SUCCEEDED(PersistentPsoCache::Compute(device, desc, output));
            };
            if (!compile("ClearCS", p.Clear) || !compile("CommandsCS", p.Commands) ||
                !compile("MeshletCountCS", p.MeshletCount) || !compile("MeshletPrefixCS", p.MeshletPrefix) ||
                !compile("MeshletScatterCS", p.MeshletScatter))
            {
                p.MeshletScatter.Reset();
                return false;
            }
            return true;
        }

        constexpr D3D12_RESOURCE_STATES kPartitionRead =
            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        // 出力バッファ（経路 × フレーム）。大きくなったら作り直し、古いものは数フレーム保持する
        bool PrepareBuffers(PartitionBuffers& buffers, uint64_t itemBytes)
        {
            static std::vector<std::pair<uint64_t, ComPtr<ID3D12Resource>>> retired;
            const uint64_t frame = SharedState()->Frame;
            std::erase_if(retired, [&](const auto& item) { return item.first + 8 < frame; });
            itemBytes = (std::max<uint64_t>)(itemBytes, 256);
            auto* device = GraphicsDevice::GetDevice();
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            if (!buffers.Items || buffers.ItemBytes < itemBytes)
            {
                if (buffers.Items)
                {
                    retired.emplace_back(frame, buffers.Items);
                }
                buffers.Items.Reset();
                const uint64_t size = itemBytes + itemBytes / 4;
                const auto desc = CD3DX12_RESOURCE_DESC::Buffer(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(&buffers.Items))))
                {
                    return false;
                }
                buffers.Items->SetName(L"Material graph partition items");
                buffers.ItemBytes = size;
                buffers.State = D3D12_RESOURCE_STATE_COMMON;
            }
            if (!buffers.Counters)
            {
                const auto desc = CD3DX12_RESOURCE_DESC::Buffer(4096, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                           D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                           IID_PPV_ARGS(&buffers.Counters))))
                {
                    return false;
                }
                buffers.Counters->SetName(L"Material graph partition counters");
                buffers.State = D3D12_RESOURCE_STATE_COMMON;
            }
            return true;
        }

        void Transition(ID3D12GraphicsCommandList* list, PartitionBuffers& buffers, D3D12_RESOURCE_STATES state)
        {
            if (buffers.State == state)
            {
                return;
            }
            const D3D12_RESOURCE_BARRIER barriers[] = {
                CD3DX12_RESOURCE_BARRIER::Transition(buffers.Items.Get(), buffers.State, state),
                CD3DX12_RESOURCE_BARRIER::Transition(buffers.Counters.Get(), buffers.State, state)};
            list->ResourceBarrier(2, barriers);
            buffers.State = state;
        }

        void CountersUavBarrier(ID3D12GraphicsCommandList* list, PartitionBuffers& buffers)
        {
            const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(buffers.Counters.Get());
            list->ResourceBarrier(1, &barrier);
        }

        PartitionBuffers& BuffersFor(Pipeline pipeline)
        {
            static std::array<std::array<PartitionBuffers, RendererState::g_kFRAME_COUNT>, 2> buffers;
            const uint32_t frame = GraphicsDevice::GetFrameIndex() % RendererState::g_kFRAME_COUNT;
            return buffers[pipeline == Pipeline::GpuDriven ? 0 : 1][frame];
        }

        void BindPartition(ID3D12GraphicsCommandList* list, const DrawPlan& plan, ID3D12Resource* input,
                           ID3D12Resource* count, PartitionBuffers& buffers, uint32_t capacity, uint32_t countOffset)
        {
            auto& p = Partition();
            list->SetComputeRootSignature(p.Root.Get());
            list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
            list->SetComputeRootShaderResourceView(1, count->GetGPUVirtualAddress());
            list->SetComputeRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
            list->SetComputeRootShaderResourceView(3, plan.Table);
            list->SetComputeRootUnorderedAccessView(4, buffers.Items->GetGPUVirtualAddress());
            list->SetComputeRootUnorderedAccessView(5, buffers.Counters->GetGPUVirtualAddress());
            const uint32_t constants[] = {capacity, plan.Segments(), plan.TableSize, countOffset};
            list->SetComputeRoot32BitConstants(6, 4, constants, 0);
        }
    } // namespace

    DrawPlan BuildDrawPlan(Pipeline pipeline, uint8_t usageBits)
    {
        DrawPlan plan;
        size_t materialCount = 0;
        const auto candidates = Candidates(usageBits, materialCount, MaxSegments - 1);
        if (candidates.empty() || pipeline == Pipeline::Nanite || !InitializePartition())
        {
            return plan;
        }
        // 汎用パスの PSO は候補があれば先に作り始める
        ID3D12PipelineState* generic = GenericPipeline(pipeline);
        std::vector<uint32_t> table(materialCount, 0u);
        for (const auto& candidate : candidates)
        {
            auto* pso = SelectPipeline(candidate.Key, candidate.ValueKey, candidate.ValuesStable, candidate.Features,
                                       pipeline, candidate.DetailKey, candidate.DetailValueKey,
                                       candidate.DetailValuesStable);
            if (!pso)
            {
                continue;
            }
            // 同じ PSO（同じグラフ構造・同じ値）のマテリアルは同じ区画にまとめる
            auto found = std::find(plan.Passes.begin(), plan.Passes.end(), pso);
            uint32_t segment = 0;
            if (found != plan.Passes.end())
            {
                segment = static_cast<uint32_t>(found - plan.Passes.begin()) + 1u;
            }
            else if (plan.Passes.size() + 1 < MaxSegments)
            {
                plan.Passes.push_back(pso);
                segment = static_cast<uint32_t>(plan.Passes.size());
            }
            if (segment != 0 && candidate.Material < table.size())
            {
                table[candidate.Material] = segment;
            }
        }
        if (!generic || plan.Passes.empty())
        {
            plan.Passes.clear();
            return plan;
        }
        plan.Generic = generic;
        plan.TableSize = static_cast<uint32_t>(table.size());
        plan.Table = UploadTable(table);
        if (plan.Table == 0)
        {
            plan.Passes.clear();
            plan.Generic = nullptr;
        }
        return plan;
    }

    bool PartitionCommands(ID3D12GraphicsCommandList* list, const DrawPlan& plan, ID3D12Resource* commands,
                           ID3D12Resource* count, uint32_t countOffset, uint32_t capacity, PartitionOutput& output)
    {
        if (!plan.Active() || !commands || !count || capacity == 0 || !InitializePartition())
        {
            return false;
        }
        auto& buffers = BuffersFor(Pipeline::GpuDriven);
        if (!PrepareBuffers(buffers, uint64_t(capacity) * 24 * plan.Segments()))
        {
            return false;
        }
        auto& p = Partition();
        Transition(list, buffers, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        BindPartition(list, plan, commands, count, buffers, capacity, countOffset);
        list->SetPipelineState(p.Clear.Get());
        list->Dispatch(1, 1, 1);
        CountersUavBarrier(list, buffers);
        list->SetPipelineState(p.Commands.Get());
        list->Dispatch((capacity + 63) / 64, 1, 1);
        Transition(list, buffers, kPartitionRead);
        output = {buffers.Items.Get(), buffers.Counters.Get()};
        return true;
    }

    bool PartitionMeshlets(ID3D12GraphicsCommandList* list, const DrawPlan& plan, ID3D12Resource* visible,
                           ID3D12Resource* counters, uint32_t countOffset, uint32_t capacity,
                           PartitionOutput& output)
    {
        if (!plan.Active() || !visible || !counters || capacity == 0 || !InitializePartition())
        {
            return false;
        }
        auto& buffers = BuffersFor(Pipeline::Meshlet);
        if (!PrepareBuffers(buffers, uint64_t(capacity) * 8))
        {
            return false;
        }
        auto& p = Partition();
        Transition(list, buffers, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        BindPartition(list, plan, visible, counters, buffers, capacity, countOffset);
        list->SetPipelineState(p.Clear.Get());
        list->Dispatch(1, 1, 1);
        CountersUavBarrier(list, buffers);
        const uint32_t groups = (std::min)((capacity + 63) / 64, 65535u);
        list->SetPipelineState(p.MeshletCount.Get());
        list->Dispatch(groups, 1, 1);
        CountersUavBarrier(list, buffers);
        list->SetPipelineState(p.MeshletPrefix.Get());
        list->Dispatch(1, 1, 1);
        CountersUavBarrier(list, buffers);
        list->SetPipelineState(p.MeshletScatter.Get());
        list->Dispatch(groups, 1, 1);
        Transition(list, buffers, kPartitionRead);
        output = {buffers.Items.Get(), buffers.Counters.Get()};
        return true;
    }

    std::vector<NativeMaterial> BuildNativeMaterials(size_t maximum)
    {
        std::vector<NativeMaterial> result;
        size_t materialCount = 0;
        for (const auto& candidate : Candidates(2u, materialCount, maximum))
        {
            if (result.size() >= maximum)
            {
                break;
            }
            if (auto* pso = SelectPipeline(candidate.Key, candidate.ValueKey, candidate.ValuesStable, candidate.Features,
                                           Pipeline::Nanite, candidate.DetailKey, candidate.DetailValueKey,
                                           candidate.DetailValuesStable))
            {
                result.push_back({candidate.Material, pso});
            }
        }
        return result;
    }

    std::vector<NativeMaterial> BuildMeshletMaterials(size_t maximum)
    {
        std::vector<NativeMaterial> result;
        size_t materialCount = 0;
        for (const auto& candidate : Candidates(1u, materialCount, maximum))
        {
            if (result.size() >= maximum)
            {
                break;
            }
            if (auto* pso = SelectPipeline(candidate.Key, candidate.ValueKey, candidate.ValuesStable, candidate.Features,
                                           Pipeline::Meshlet, candidate.DetailKey, candidate.DetailValueKey,
                                           candidate.DetailValuesStable))
            {
                result.push_back({candidate.Material, pso});
            }
        }
        return result;
    }

    std::vector<NativeMaterial> BuildGpuDrivenMaterials(size_t maximum)
    {
        std::vector<NativeMaterial> result;
        size_t materialCount = 0;
        for (const auto& candidate : Candidates(3u, materialCount, maximum))
        {
            if (result.size() >= maximum)
            {
                break;
            }
            if (auto* pso = SelectPipeline(candidate.Key, candidate.ValueKey, candidate.ValuesStable, candidate.Features,
                                           Pipeline::GpuDriven, candidate.DetailKey, candidate.DetailValueKey,
                                           candidate.DetailValuesStable))
            {
                result.push_back({candidate.Material, pso});
            }
        }
        return result;
    }

    std::vector<NativeMaterial> BuildDisplayDetailMaterials(size_t maximum)
    {
        std::vector<NativeMaterial> result;
        size_t materialCount = 0;
        for (const auto& candidate : Candidates(3u, materialCount, maximum, true))
        {
            if (result.size() >= maximum)
            {
                break;
            }
            if (auto* pso = SelectPipeline(candidate.Key, candidate.ValueKey, candidate.ValuesStable, candidate.Features,
                                           Pipeline::DisplayDetail, candidate.DetailKey, candidate.DetailValueKey,
                                           candidate.DetailValuesStable))
            {
                result.push_back({candidate.Material, pso});
            }
        }
        return result;
    }

    void Update()
    {
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        ++shared.Frame;
        // 長く使われていないプログラム（グラフの編集で置き換わった古い構造など）を捨てる
        if (shared.Programs.size() > 8)
        {
            std::vector<std::pair<uint64_t, uint64_t>> order;
            for (const auto& [key, record] : shared.Programs)
            {
                order.emplace_back(record.LastUsed, key);
            }
            std::sort(order.begin(), order.end());
            size_t count = shared.Programs.size();
            for (const auto& [lastUsed, key] : order)
            {
                if (count <= kMaxPrograms && lastUsed + kIdleFrames >= shared.Frame)
                {
                    break;
                }
                auto found = shared.Programs.find(key);
                bool busy = false;
                for (const auto& shader : found->second.Shaders)
                {
                    busy |= shader.Status == Queued || shader.Status == Compiling;
                }
                for (const auto& pipeline : found->second.Pipelines)
                {
                    busy |= pipeline.Status == Queued;
                }
                if (busy || lastUsed + 4 >= shared.Frame)
                {
                    continue;
                }
                for (auto& pipeline : found->second.Pipelines)
                {
                    Retire(shared, pipeline.Pso);
                }
                shared.Programs.erase(found);
                --count;
            }
        }
        std::erase_if(shared.Retired,
                      [&](const auto& item) { return item.first + kRetireFrames < shared.Frame; });
        uint32_t ready = 0;
        for (const auto& [key, record] : shared.Programs)
        {
            for (const auto& pipeline : record.Pipelines)
            {
                ready += pipeline.Status == Ready ? 1u : 0u;
            }
        }
        shared.Stats.Programs = static_cast<uint32_t>(shared.Programs.size());
        shared.Stats.ReadyPipelines = ready;
        shared.Stats.PendingJobs = static_cast<uint32_t>(shared.Queue.size());
    }

    Statistics GetStatistics()
    {
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        return shared.Stats;
    }

    void Shutdown()
    {
        auto& shared = *SharedState();
        std::lock_guard lock(shared.Mutex);
        // ワーカーは切り離してあるので待たない（コンパイル中でも終了を遅らせない）。
        // 共有状態は shared_ptr で、ワーカーが抜けるまで生きている
        shared.Stop = true;
        shared.Queue.clear();
        shared.Wake.notify_all();
        shared.Done.notify_all();
        for (auto& factory : shared.Factories)
        {
            factory = nullptr;
        }
    }
} // namespace MaterialGraphSpecialization


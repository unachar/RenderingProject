#include "pch.h"
#include "noisecachebindings.h"
#include "meshshaderrenderer.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "meshlets/meshletmanager.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "persistentpsocache.h"
#include "gpuscene/gpuscene.h"
#include "frameconstants.h"
#include "camera.h"
#include "texturemanager.h"
#include "visibility/gpuvisibility.h"
#include "occlusionculling.h"
#include "renderprofiler.h"
#include "rendercapture.h"
#include "shaderpipelines.h"
#include "virtualgeometry/virtualgeometrytraversal.h"
#include "virtualgeometry/virtualgeometrystreaming.h"
#include "virtualgeometry/virtualgeometrybinning.h"
#include "virtualgeometry/virtualgeometrymeshnodes.h"
#include "terraindetailsettings.h"
#include "lightingresources.h"
#include "materialmanager.h"
#include "vertexdeformation.h"
#include "world.h"
#include "dxccompiler.h"
#include "materialgraphshader.h"
#include <bit>
#include <unordered_set>

namespace
{
    bool MeshDebugRequested()
    {
        const auto& mesh = MeshShaderRenderer::GetSettings();
        const auto& native = VirtualGeometryTraversal::GetSettings();
        return mesh.Colors || mesh.MeshletBounds || mesh.ClusterBounds || mesh.ConeAxes || native.LevelColors ||
               native.View != VirtualGeometryTraversal::DebugView::None;
    }
}

bool RendererSettings::GetComputeGBufferEnabled()
{
    return s_ComputeGBufferEnabled && !(MeshShaderRenderer::Supported() && MeshDebugRequested()) &&
           !SceneHasMaterialAssets();
}

bool RendererSettings::IsGeometryDebugActive()
{
    return MeshDebugRequested() || GPUVisibility::GetSettings().DebugMode != 0;
}

namespace MeshShaderRenderer
{
    namespace
    {
        struct Constants
        {
            XMFLOAT4X4 VP{}, PreviousVP{};
            XMFLOAT4 Camera{};
            uint32_t Capacity = 0, ObjectCapacity = 0, Meshes = 0, Materials = 0;
            uint32_t Frustum = 1, Cone = 1, Occlusion = 0, Clusters = 1;
            float Bias = 0.001f, Width = 1, Height = 1;
            uint32_t Mips = 1;
        };

        static_assert(sizeof(Constants) == 192);
        // 小さい上限なら引数生成とバリアを追加するより直接起動を優先する。
        constexpr uint32_t CullIndirectMinCapacity = 128u * 1024u;
        constexpr uint32_t CullIndirectOffset = sizeof(D3D12_DISPATCH_ARGUMENTS);
        static_assert(CullIndirectOffset == 12);

        struct Frame
        {
            GpuSceneBuffer Candidates, Visible, Counters, Arguments, Fallback;
        };

        struct State
        {
            Settings Options;
            bool Supported = false, Active = false, Failed = false;
            bool CoarseShadingSupported = false; // VRS Tier 2（三角形ごとの画素レート）
            D3D12_MESH_SHADER_TIER Tier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
            string Reason = "Not initialized";
            ComPtr<ID3D12RootSignature> ComputeRoot, OpaqueRoot;
            ComPtr<ID3D12PipelineState> ResetPSO, ClusterPSO, CullPSO, DispatchPSO, OpaquePSO, FallbackPSO;
            ComPtr<ID3D12PipelineState> CullArgsPSO;
            ComPtr<ID3D12CommandSignature> CullSignature;
            ComPtr<ID3D12PipelineState> VelocityPSO, VelocityFallbackPSO;
            ComPtr<ID3D12PipelineState> NativeOpaquePSO, NativeVelocityPSO;
            ComPtr<ID3D12PipelineState> NativeBinnedOpaquePSO, NativeBinnedVelocityPSO;
            ComPtr<ID3D12PipelineState> NativeOverdrawPSO, NativeBinnedOverdrawPSO;
            // 深度を出力しない PS の版（POM の無いマテリアル用。PS が深度を出力すると VRS が効かないため分ける）
            ComPtr<ID3D12PipelineState> NativeOpaqueNoDepthPSO, NativeBinnedOpaqueNoDepthPSO;
            // マテリアルグラフを持たないマテリアルのビン用（VM を含まない PS。VirtualGeometryPlainPS）。
            // 汎用 PS は VM を含むためレジスターが多く、グラフの無い画素まで遅くなるので分けて描く
            ComPtr<ID3D12PipelineState> NativeBinnedPlainPSO, NativeBinnedPlainNoDepthPSO;
            ComPtr<ID3D12CommandSignature> MeshSignature, FallbackSignature;
            ComPtr<ID3D12CommandSignature> MaterialBinSignature;
            array<Frame, GpuSceneBuffer::FrameCount> Frames;
            uint32_t FrameIndex = 0, ObjectCapacity = 0;
            uint32_t PeakMeshletsPerMesh = 0;
            uint64_t ComputeSerial = 0;
            uint64_t ComputeConstantsSerial = 0;
            D3D12_GPU_DESCRIPTOR_HANDLE ComputeConstantsHandle{};
            ID3D12Resource *Objects = nullptr, *Count = nullptr, *Commands = nullptr;
            Constants Parameters;
            array<uint32_t, 16> Debug{};
            // このフレームでネイティブ階層を専用 PSO で描くマテリアル（Prepare で決まる）
            vector<MaterialGraphSpecialization::NativeMaterial> NativeSpecialized;
            vector<array<uint32_t, 4>> DebugRecords;
        };

        State& Data()
        {
            static State data;
            return data;
        }

        Frame& Current()
        {
            return Data().Frames.at(Data().FrameIndex);
        }

        void Check(HRESULT result)
        {
            if (FAILED(result))
            {
                throw runtime_error("Mesh Shader resource/pipeline initialization failed");
            }
        }

        void Root(CD3DX12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>& output)
        {
            ComPtr<ID3DBlob> blob, error;
            Check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
            Check(PersistentPsoCache::CreateRootSignature(GraphicsDevice::GetDevice(), 0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                                   IID_PPV_ARGS(&output)));
        }

        ComPtr<ID3DBlob> Shader(const char* path)
        {
            ComPtr<ID3DBlob> blob;
            ShaderDescription desc{};
            desc.csoPath = path;
            desc.ppBlob = blob.GetAddressOf();
            if (!ShaderPipelines::LoadShaderBlob(desc))
            {
                throw runtime_error(path);
            }
            return blob;
        }

        ComPtr<ID3DBlob> NativeAmplificationShader(const wchar_t* path)
        {
            ComPtr<ID3DBlob> shader, errors;
            const D3D_SHADER_MACRO defines[] = {{"VIRTUAL_GEOMETRY_AMPLIFICATION", "1"}, {nullptr, nullptr}};
            const HRESULT result = DxcCompileFromFileCompat(
                path, defines, D3D_COMPILE_STANDARD_FILE_INCLUDE, "Amplify", "as_6_5",
                D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors);
            if (FAILED(result) && errors)
            {
                WriteGraphicsLog("Nanite amplification shader: %s\n",
                                 static_cast<const char*>(errors->GetBufferPointer()));
            }
            Check(result);
            return shader;
        }

        template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, class T> struct alignas(void*) Subobject
        {
            D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Tag = Type;
            T Value{};
        };

        struct MeshStream
        {
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> Root;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, D3D12_SHADER_BYTECODE> AmplificationShader;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> MeshShader;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> PixelShader;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> Blend;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> Rasterizer;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> DepthStencil;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> RenderTargets;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> DepthFormat;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> SampleDescription;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, uint32_t> SampleMask;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> Topology;
            Subobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO, D3D12_CACHED_PIPELINE_STATE> CachedPso;
        };

        void Initialize()
        {
            auto& state = Data();
            if (state.MeshSignature)
            {
                return;
            }
            WriteGraphicsLog("Step: Mesh Shader indirect pipelines\n");
            auto* device = GraphicsDevice::GetDevice();
            CD3DX12_DESCRIPTOR_RANGE hiz, cbv;
            hiz.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9);
            cbv.Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0);
            CD3DX12_ROOT_PARAMETER compute[17];
            for (uint32_t i = 0; i < 9; ++i)
            {
                compute[i].InitAsShaderResourceView(i);
            }
            for (uint32_t i = 0; i < 5; ++i)
            {
                compute[9 + i].InitAsUnorderedAccessView(i);
            }
            compute[14].InitAsDescriptorTable(1, &hiz);
            compute[15].InitAsDescriptorTable(1, &cbv);
            compute[16].InitAsShaderResourceView(10);
            CD3DX12_ROOT_SIGNATURE_DESC desc(17, compute);
            Root(desc, state.ComputeRoot);
            auto cs = [&](const char* path, ComPtr<ID3D12PipelineState>& output) {
                auto blob = Shader(path);
                D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
                pipeline.pRootSignature = state.ComputeRoot.Get();
                pipeline.CS = {blob->GetBufferPointer(), blob->GetBufferSize()};
                Check(PersistentPsoCache::Compute(device, pipeline, output));
            };
            cs("shader/hlsl/build/MeshletResetCS.cso", state.ResetPSO);
            cs("shader/hlsl/build/ClusterCullingCS.cso", state.ClusterPSO);
            cs("shader/hlsl/build/MeshletCullingCS.cso", state.CullPSO);
            cs("shader/hlsl/build/BuildMeshDispatchCS.cso", state.DispatchPSO);
            CD3DX12_DESCRIPTOR_RANGE textures;
            textures.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, FrameConstants::g_kMAX_SRVS, 0, 1);
            CD3DX12_ROOT_PARAMETER opaque[20];
            opaque[0].InitAsConstants(1, 4);
            opaque[1].InitAsDescriptorTable(1, &cbv);
            opaque[2].InitAsShaderResourceView(30);
            opaque[3].InitAsShaderResourceView(31);
            opaque[4].InitAsDescriptorTable(1, &textures);
            // b5：TextureLimits（先頭 3 個。4 番目の MaterialRate は未使用）+ チャンク Plane の細部の調整値（4 番目から 8 個）
            opaque[5].InitAsConstants(4 + TerrainDetailSettings::kConstantCount, 5);
            opaque[6].InitAsShaderResourceView(32, 0, D3D12_SHADER_VISIBILITY_PIXEL);
            for (uint32_t i = 0; i < 6; ++i)
            {
                opaque[7 + i].InitAsShaderResourceView(33 + i);
            }
            // b6：デバッグ表示, 時刻, 前フレームの時刻, 常に細分化, 粗く塗る画素の大きさ,
            //     深度出力の有無によるマテリアルの絞り込み（後ろ 2 つは Nanite の不透明 AS/MS と mesh nodes だけが使う）
            opaque[13].InitAsConstants(6, 6);
            CD3DX12_DESCRIPTOR_RANGE pages;
            pages.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, VirtualGeometryStreaming::MaximumSlots, 0, 2);
            opaque[14].InitAsShaderResourceView(39);
            opaque[15].InitAsDescriptorTable(1, &pages);
            opaque[16].InitAsConstants(2, 7);
            // ライト定数（b1）。GPU 駆動の不透明 PS（POM セルフシャドウ）と同じ契約にしておく。
            opaque[17].InitAsConstantBufferView(1);
            opaque[18].InitAsShaderResourceView(0, 15, D3D12_SHADER_VISIBILITY_PIXEL);
            opaque[19].InitAsUnorderedAccessView(0, 15, D3D12_SHADER_VISIBILITY_PIXEL);
            CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_ANISOTROPIC);
            sampler.MaxAnisotropy = 16;
            CD3DX12_ROOT_SIGNATURE_DESC opaqueDesc(_countof(opaque), opaque, 1, &sampler,
                                                   D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
            if (g_BindlessShaderSettings.Enabled)
            {
                opaqueDesc.Flags |= D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
            }
            Root(opaqueDesc, state.OpaqueRoot);
            auto ms = Shader("shader/hlsl/build/MeshletMS.cso"), ps = Shader("shader/hlsl/build/MeshletOpaquePS.cso");
            MeshStream stream{};
            stream.Root.Value = state.OpaqueRoot.Get();
            stream.MeshShader.Value = {ms->GetBufferPointer(), ms->GetBufferSize()};
            stream.PixelShader.Value = {ps->GetBufferPointer(), ps->GetBufferSize()};
            stream.Blend.Value = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
            stream.Rasterizer.Value = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
            stream.Rasterizer.Value.CullMode =
                D3D12_CULL_MODE_NONE; // メッシュ出力はプリミティブごとに片面・両面の規則を適用する。
            stream.DepthStencil.Value = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
            stream.DepthStencil.Value.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
            stream.RenderTargets.Value.NumRenderTargets = RendererState::g_kGEOMETRY_GBUFFER_COUNT;
            for (uint32_t i = 0; i < RendererState::g_kGEOMETRY_GBUFFER_COUNT; ++i)
            {
                stream.RenderTargets.Value.RTFormats[i] = RendererState::GetGBufferFormat(static_cast<GBufferType>(i));
            }
            stream.DepthFormat.Value = DXGI_FORMAT_D32_FLOAT;
            stream.SampleDescription.Value = {1, 0};
            stream.SampleMask.Value = UINT_MAX;
            stream.Topology.Value = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            ComPtr<ID3D12Device2> device2;
            Check(device->QueryInterface(IID_PPV_ARGS(&device2)));
            Check(PersistentPsoCache::Mesh(device2.Get(), stream, state.OpaquePSO));
            {
                // マテリアルごとの専用 PSO（メッシュレット）：メッシュシェーダーをマテリアルで振り分ける版に替え、
                // ピクセルシェーダーを専用版（汎用パスでは元のまま）にした同じ設定の PSO を、ワーカーで作る
                const MeshStream base = stream;
                ComPtr<ID3DBlob> genericPixel = ps;
                ComPtr<ID3D12RootSignature> root = state.OpaqueRoot;
                MaterialGraphSpecialization::SetPipelineFactory(
                    MaterialGraphSpecialization::Pipeline::Meshlet,
                    [base, genericPixel, root](ID3DBlob* filter, ID3DBlob* pixel,
                                               ComPtr<ID3D12PipelineState>& output) -> HRESULT {
                        if (!filter)
                        {
                            return E_INVALIDARG;
                        }
                        ComPtr<ID3D12Device2> device;
                        if (FAILED(GraphicsDevice::GetDevice()->QueryInterface(IID_PPV_ARGS(&device))))
                        {
                            return E_NOINTERFACE;
                        }
                        MeshStream copy = base;
                        copy.Root.Value = root.Get();
                        copy.MeshShader.Value = {filter->GetBufferPointer(), filter->GetBufferSize()};
                        ID3DBlob* shader = pixel ? pixel : genericPixel.Get();
                        copy.PixelShader.Value = {shader->GetBufferPointer(), shader->GetBufferSize()};
                        const HRESULT result = PersistentPsoCache::Mesh(device.Get(), copy, output);
                        if (SUCCEEDED(result) && pixel)
                        {
                            // メッシュレットの mesh nodes の区画（VGRaster[k]）にも同じ専用 PS を組み込めるよう登録する
                            VirtualGeometryMeshNodes::RegisterSpecializedPixel(output.Get(), pixel);
                        }
                        return result;
                    });
            }
            const auto nativeAS = NativeAmplificationShader(L"shader/hlsl/VirtualGeometryMS.hlsl");
            ComPtr<ID3DBlob> binnedAS;
            const auto setAmplificationShader = [&](ID3DBlob* shader) {
                stream.AmplificationShader.Value = shader
                    ? D3D12_SHADER_BYTECODE{shader->GetBufferPointer(), shader->GetBufferSize()}
                    : D3D12_SHADER_BYTECODE{};
            };
            const auto createNativePipeline = [&](ComPtr<ID3D12PipelineState>& output) {
                return PersistentPsoCache::Mesh(device2.Get(), stream, output, stream.AmplificationShader.Value);
            };
            setAmplificationShader(nativeAS.Get());
            auto nativeMS = Shader("shader/hlsl/build/VirtualGeometryMS.cso");
            auto nativePS = Shader("shader/hlsl/build/VirtualGeometryOpaquePS.cso");
            stream.MeshShader.Value = {nativeMS->GetBufferPointer(), nativeMS->GetBufferSize()};
            stream.PixelShader.Value = {nativePS->GetBufferPointer(), nativePS->GetBufferSize()};
            Check(createNativePipeline(state.NativeOpaquePSO));
            // 深度を出力しない PS の版。無くても従来どおり 1 種類の PS ですべて描ける
            ComPtr<ID3DBlob> nativeNoDepthPS;
            try
            {
                nativeNoDepthPS = Shader("shader/hlsl/build/VirtualGeometryOpaqueNoDepthPS.cso");
            }
            catch (const std::exception& error)
            {
                WriteGraphicsLog("Nanite no-depth pixel shader unavailable: %s\n", error.what());
            }
            const auto createNoDepthPipeline = [&](ComPtr<ID3D12PipelineState>& output) {
                if (!nativeNoDepthPS)
                {
                    return;
                }
                const auto original = stream.PixelShader.Value;
                stream.PixelShader.Value = {nativeNoDepthPS->GetBufferPointer(), nativeNoDepthPS->GetBufferSize()};
                if (FAILED(createNativePipeline(output)))
                {
                    output.Reset();
                }
                stream.PixelShader.Value = original;
            };
            createNoDepthPipeline(state.NativeOpaqueNoDepthPSO);
            // オーバードロー表示：深度を書かず常に通し、発光ターゲット（RT5）へ加算する
            const auto applyOverdraw = [](D3D12_DEPTH_STENCIL_DESC& depth, D3D12_BLEND_DESC& blend) {
                depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
                depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
                blend.IndependentBlendEnable = TRUE;
                for (auto& target : blend.RenderTarget)
                {
                    target.RenderTargetWriteMask = 0;
                }
                auto& emission = blend.RenderTarget[5];
                emission.RenderTargetWriteMask =
                    D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
                emission.BlendEnable = TRUE;
                emission.SrcBlend = emission.DestBlend = D3D12_BLEND_ONE;
                emission.BlendOp = D3D12_BLEND_OP_ADD;
                emission.SrcBlendAlpha = D3D12_BLEND_ONE;
                emission.DestBlendAlpha = D3D12_BLEND_ZERO;
                emission.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            };
            // VG の mesh nodes（Work Graph）用：ネイティブ不透明 PSO と同じ固定機能を記録する
            VirtualGeometryMeshNodes::PipelineDesc nodeDesc;
            nodeDesc.Root = state.OpaqueRoot;
            nodeDesc.OpaquePixel = nativePS;
            nodeDesc.OpaqueNoDepthPixel = nativeNoDepthPS;
            nodeDesc.Blend = stream.Blend.Value;
            nodeDesc.Rasterizer = stream.Rasterizer.Value;
            nodeDesc.Depth = stream.DepthStencil.Value;
            nodeDesc.Targets = stream.RenderTargets.Value;
            nodeDesc.DepthFormat = stream.DepthFormat.Value;
            nodeDesc.Sample = stream.SampleDescription.Value;
            nodeDesc.SampleMask = stream.SampleMask.Value;
            nodeDesc.OverdrawDepth = nodeDesc.Depth;
            nodeDesc.OverdrawBlend = nodeDesc.Blend;
            applyOverdraw(nodeDesc.OverdrawDepth, nodeDesc.OverdrawBlend);
            auto createOverdraw = [&](ComPtr<ID3D12PipelineState>& output) {
                const auto originalDepth = stream.DepthStencil.Value;
                const auto originalBlend = stream.Blend.Value;
                applyOverdraw(stream.DepthStencil.Value, stream.Blend.Value);
                const auto result = createNativePipeline(output);
                stream.DepthStencil.Value = originalDepth;
                stream.Blend.Value = originalBlend;
                Check(result);
            };
            createOverdraw(state.NativeOverdrawPSO);
            try
            {
                binnedAS = NativeAmplificationShader(L"shader/hlsl/VirtualGeometryBinnedMS.hlsl");
                setAmplificationShader(binnedAS.Get());
                auto binnedMS = Shader("shader/hlsl/build/VirtualGeometryBinnedMS.cso");
                stream.MeshShader.Value = {binnedMS->GetBufferPointer(), binnedMS->GetBufferSize()};
                Check(createNativePipeline(state.NativeBinnedOpaquePSO));
                createNoDepthPipeline(state.NativeBinnedOpaqueNoDepthPSO);
                // グラフの無いマテリアル用。作れなければ従来どおり汎用 PS で描く
                const auto createPlainPipeline = [&](const char* path, ComPtr<ID3D12PipelineState>& output) {
                    try
                    {
                        auto pixel = Shader(path);
                        const auto original = stream.PixelShader.Value;
                        stream.PixelShader.Value = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
                        if (FAILED(createNativePipeline(output)))
                        {
                            output.Reset();
                        }
                        stream.PixelShader.Value = original;
                    }
                    catch (const std::exception& error)
                    {
                        WriteGraphicsLog("Nanite plain pixel shader unavailable (%s): %s\n", path, error.what());
                        output.Reset();
                    }
                };
                createPlainPipeline("shader/hlsl/build/VirtualGeometryPlainPS.cso", state.NativeBinnedPlainPSO);
                createPlainPipeline("shader/hlsl/build/VirtualGeometryPlainNoDepthPS.cso",
                                    state.NativeBinnedPlainNoDepthPSO);
                {
                    // マテリアルごとの専用 PSO（ネイティブ階層）：マテリアルビンの描画と同じ設定で、ピクセルシェーダーだけ専用版
                    const MeshStream base = stream;
                    ComPtr<ID3DBlob> amplification = binnedAS, mesh = binnedMS;
                    ComPtr<ID3D12RootSignature> root = state.OpaqueRoot;
                    MaterialGraphSpecialization::SetPipelineFactory(
                        MaterialGraphSpecialization::Pipeline::Nanite,
                        [base, amplification, mesh, root](ID3DBlob*, ID3DBlob* pixel,
                                                          ComPtr<ID3D12PipelineState>& output) -> HRESULT {
                            if (!pixel || !amplification || !mesh)
                            {
                                return E_INVALIDARG;
                            }
                            ComPtr<ID3D12Device2> device;
                            if (FAILED(GraphicsDevice::GetDevice()->QueryInterface(IID_PPV_ARGS(&device))))
                            {
                                return E_NOINTERFACE;
                            }
                            MeshStream copy = base;
                            copy.Root.Value = root.Get();
                            copy.AmplificationShader.Value = {amplification->GetBufferPointer(),
                                                              amplification->GetBufferSize()};
                            copy.MeshShader.Value = {mesh->GetBufferPointer(), mesh->GetBufferSize()};
                            copy.PixelShader.Value = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
                            const HRESULT result = PersistentPsoCache::Mesh(device.Get(), copy, output,
                                                                            copy.AmplificationShader.Value);
                            if (SUCCEEDED(result))
                            {
                                // mesh nodes の区画にも同じ専用 PS を組み込めるよう登録する
                                VirtualGeometryMeshNodes::RegisterSpecializedPixel(output.Get(), pixel);
                            }
                            return result;
                        });
                }
                createOverdraw(state.NativeBinnedOverdrawPSO);
            }
            catch (const std::exception& error)
            {
                WriteGraphicsLog("Native binned raster unavailable; original native path retained: %s\n", error.what());
            }
            setAmplificationShader(nullptr);
            stream.MeshShader.Value = {ms->GetBufferPointer(), ms->GetBufferSize()};
            stream.PixelShader.Value = {ps->GetBufferPointer(), ps->GetBufferSize()};
            D3D12_INDIRECT_ARGUMENT_DESC meshArg{};
            meshArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            D3D12_COMMAND_SIGNATURE_DESC signature{12, 1, &meshArg, 0};
            Check(device->CreateCommandSignature(&signature, nullptr, IID_PPV_ARGS(&state.MeshSignature)));
            try
            {
                D3D12_INDIRECT_ARGUMENT_DESC cullArg{};
                cullArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
                D3D12_COMMAND_SIGNATURE_DESC cullSignature{sizeof(D3D12_DISPATCH_ARGUMENTS), 1, &cullArg, 0};
                Check(device->CreateCommandSignature(&cullSignature, nullptr, IID_PPV_ARGS(&state.CullSignature)));
                cs("shader/hlsl/build/BuildMeshletCullDispatchCS.cso", state.CullArgsPSO);
            }
            catch (const std::exception& error)
            {
                state.CullSignature.Reset();
                state.CullArgsPSO.Reset();
                WriteGraphicsLog("Indirect meshlet culling unavailable, using direct dispatch: %s\n", error.what());
            }
            D3D12_INDIRECT_ARGUMENT_DESC binArgs[2]{};
            binArgs[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
            binArgs[0].Constant.RootParameterIndex = 16;
            binArgs[0].Constant.Num32BitValuesToSet = 2;
            binArgs[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            D3D12_COMMAND_SIGNATURE_DESC binSignature{sizeof(VirtualGeometryBinning::IndirectCommand), 2, binArgs, 0};
            Check(device->CreateCommandSignature(&binSignature, state.OpaqueRoot.Get(),
                                                 IID_PPV_ARGS(&state.MaterialBinSignature)));
            // フォールバックは同じピクセルシェーダーとバインドを使い、別経路の物体のインデックス数をゼロにする。
            auto vs = Shader("shader/hlsl/build/MeshletFallbackVS.cso");
            const D3D12_INPUT_ELEMENT_DESC layout[] = {
                {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
            D3D12_GRAPHICS_PIPELINE_STATE_DESC traditional{};
            traditional.pRootSignature = state.OpaqueRoot.Get();
            traditional.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
            traditional.PS = stream.PixelShader.Value;
            traditional.InputLayout = {layout, 4};
            traditional.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
            traditional.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            traditional.BlendState = stream.Blend.Value;
            traditional.DepthStencilState = stream.DepthStencil.Value;
            traditional.NumRenderTargets = RendererState::g_kGEOMETRY_GBUFFER_COUNT;
            for (uint32_t i = 0; i < RendererState::g_kGEOMETRY_GBUFFER_COUNT; ++i)
            {
                traditional.RTVFormats[i] = stream.RenderTargets.Value.RTFormats[i];
            }
            traditional.DSVFormat = DXGI_FORMAT_D32_FLOAT;
            traditional.SampleDesc = {1, 0};
            traditional.SampleMask = UINT_MAX;
            traditional.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            Check(PersistentPsoCache::Graphics(device, traditional, state.FallbackPSO));
            D3D12_INDIRECT_ARGUMENT_DESC fallbackArgs[2]{};
            fallbackArgs[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
            fallbackArgs[0].Constant.RootParameterIndex = 0;
            fallbackArgs[0].Constant.Num32BitValuesToSet = 1;
            fallbackArgs[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            signature = {24, 2, fallbackArgs, 0};
            Check(device->CreateCommandSignature(&signature, state.OpaqueRoot.Get(),
                                                 IID_PPV_ARGS(&state.FallbackSignature)));
            auto velocityMS = Shader("shader/hlsl/build/MeshletVelocityMS.cso"),
                 velocityPS = Shader("shader/hlsl/build/MeshletVelocityPS.cso"),
                 velocityVS = Shader("shader/hlsl/build/MeshletVelocityVS.cso");
            stream.MeshShader.Value = {velocityMS->GetBufferPointer(), velocityMS->GetBufferSize()};
            stream.PixelShader.Value = {velocityPS->GetBufferPointer(), velocityPS->GetBufferSize()};
            stream.RenderTargets.Value = {};
            stream.RenderTargets.Value.NumRenderTargets = 1;
            stream.RenderTargets.Value.RTFormats[0] = RendererState::GetGBufferFormat(GBufferType::VELOCITY);
            stream.DepthStencil.Value.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
            stream.DepthStencil.Value.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
            Check(PersistentPsoCache::Mesh(device2.Get(), stream, state.VelocityPSO));
            nodeDesc.VelocityPixel = velocityPS;
            // メッシュレット経路の mesh nodes（MeshletMeshNodes.hlsl）：メッシュレットの PSO と同じピクセルシェーダー
            nodeDesc.MeshletOpaquePixel = ps;
            nodeDesc.MeshletVelocityPixel = velocityPS;
            nodeDesc.VelocityTargets = stream.RenderTargets.Value;
            nodeDesc.VelocityDepth = stream.DepthStencil.Value;
            setAmplificationShader(nativeAS.Get());
            auto nativeVelocity = Shader("shader/hlsl/build/VirtualGeometryVelocityMS.cso");
            stream.MeshShader.Value = {nativeVelocity->GetBufferPointer(), nativeVelocity->GetBufferSize()};
            Check(createNativePipeline(state.NativeVelocityPSO));
            try
            {
                if (!binnedAS)
                {
                    throw runtime_error("Native binned amplification shader unavailable");
                }
                setAmplificationShader(binnedAS.Get());
                auto binnedVelocityMS = Shader("shader/hlsl/build/VirtualGeometryBinnedVelocityMS.cso");
                stream.MeshShader.Value = {binnedVelocityMS->GetBufferPointer(), binnedVelocityMS->GetBufferSize()};
                Check(createNativePipeline(state.NativeBinnedVelocityPSO));
            }
            catch (const std::exception& error)
            {
                WriteGraphicsLog("Native binned velocity unavailable; original native path retained: %s\n",
                                 error.what());
            }
            traditional.VS = {velocityVS->GetBufferPointer(), velocityVS->GetBufferSize()};
            traditional.PS = stream.PixelShader.Value;
            traditional.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            traditional.NumRenderTargets = 1;
            for (auto& format : traditional.RTVFormats)
            {
                format = DXGI_FORMAT_UNKNOWN;
            }
            traditional.RTVFormats[0] = stream.RenderTargets.Value.RTFormats[0];
            traditional.DepthStencilState = stream.DepthStencil.Value;
            Check(PersistentPsoCache::Graphics(device, traditional, state.VelocityFallbackPSO));
            VirtualGeometryMeshNodes::Configure(nodeDesc);
            state.Reason = "Ready";
            WriteGraphicsLog("Phase 5 Mesh Shader PSO and indirect signature ready\n");
        }

        RenderGraph::ResourceHandle Import(RenderGraph& graph, const char* name, GpuSceneBuffer& buffer,
                                           D3D12_RESOURCE_STATES finalState)
        {
            const auto existing = graph.FindImportedResource(buffer.Resource());
            if (existing.IsValid())
            {
                return existing;
            }
            RenderGraph::ImportedResource input{};
            input.Name = name;
            input.Resource = buffer.Resource();
            input.InitialState = buffer.State;
            input.HasFinalState = true;
            input.FinalState = finalState;
            buffer.State = finalState;
            return graph.ImportResource(input);
        }

        RenderGraph::ResourceHandle External(RenderGraph& graph, const char* name, ID3D12Resource* resource,
                                             D3D12_RESOURCE_STATES state)
        {
            const auto existing = graph.FindImportedResource(resource);
            if (existing.IsValid())
            {
                return existing;
            }
            RenderGraph::ImportedResource input{};
            input.Name = name;
            input.Resource = resource;
            input.InitialState = input.FinalState = state;
            input.HasFinalState = true;
            return graph.ImportResource(input);
        }

        void BindCompute(ID3D12GraphicsCommandList* list, bool indirectCull = false)
        {
            auto& s = Data();
            auto& f = Current();
            ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
            list->SetDescriptorHeaps(1, &heap);
            list->SetComputeRootSignature(s.ComputeRoot.Get());
            ID3D12Resource* resources[] = {GpuScene::InstanceBuffer(),
                                           s.Objects,
                                           MeshletManager::RangeBuffer().Resource(),
                                           MeshletManager::ClusterBuffer().Resource(),
                                           MeshletManager::BoundsBuffer().Resource(),
                                           MeshletManager::MeshletBuffer().Resource(),
                                           s.Count,
                                           s.Commands,
                                           GpuScene::MaterialBuffer()};
            for (uint32_t i = 0; i < 9; ++i)
            {
                list->SetComputeRootShaderResourceView(i, resources[i]->GetGPUVirtualAddress());
            }
            // u3 is unused by MeshletCullingCS. Bind a valid UAV instead of aliasing
            // the argument buffer while ExecuteIndirect consumes it as INDIRECT_ARGUMENT.
            GpuSceneBuffer* outputs[] = {&f.Candidates, &f.Visible, &f.Counters,
                                         indirectCull ? &f.Candidates : &f.Arguments, &f.Fallback};
            for (uint32_t i = 0; i < 5; ++i)
            {
                list->SetComputeRootUnorderedAccessView(9 + i, outputs[i]->Resource()->GetGPUVirtualAddress());
            }
            list->SetComputeRootDescriptorTable(14, OcclusionCulling::GetPreviousSrv());
            if (s.ComputeConstantsSerial != s.ComputeSerial)
            {
                s.ComputeConstantsHandle =
                    FrameConstants::AllocateTransientConstantBuffer(&s.Parameters, sizeof(s.Parameters));
                s.ComputeConstantsSerial = s.ComputeSerial;
            }
            list->SetComputeRootDescriptorTable(15, s.ComputeConstantsHandle);
            list->SetComputeRootShaderResourceView(
                16, VirtualGeometryTraversal::SuccessBuffer().Resource()->GetGPUVirtualAddress());
        }
    } // 名前空間

    Settings& GetSettings()
    {
        return Data().Options;
    }

    void QuerySupport(ID3D12Device* device)
    {
        auto& s = Data();
        D3D12_FEATURE_DATA_D3D12_OPTIONS7 options{};
        D3D12_FEATURE_DATA_D3D12_OPTIONS bindings{};
        D3D12_FEATURE_DATA_SHADER_MODEL model{D3D_SHADER_MODEL_6_5};
        s.Supported = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options, sizeof(options))) &&
                      options.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED &&
                      SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model))) &&
                      model.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
        s.Supported =
            s.Supported &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &bindings, sizeof(bindings))) &&
            bindings.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_2;
        s.Tier = options.MeshShaderTier;
        D3D12_FEATURE_DATA_D3D12_OPTIONS6 shadingRate{};
        s.CoarseShadingSupported =
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &shadingRate, sizeof(shadingRate))) &&
            shadingRate.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_2;
        // メッシュシェーダーから SV_ShadingRate を出すには、この機能も必要（無いと動作は未定義）
        D3D12_FEATURE_DATA_D3D12_OPTIONS10 meshShadingRate{};
        s.CoarseShadingSupported =
            s.CoarseShadingSupported &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS10, &meshShadingRate,
                                                  sizeof(meshShadingRate))) &&
            meshShadingRate.MeshShaderPerPrimitiveShadingRateSupported;
        s.Reason = s.Supported ? "Nanite automatic static geometry rendering"
                               : "Mesh Shader/SM6.5 unsupported; traditional rendering";
        char env[8]{};
        if (GetEnvironmentVariableA("DX12_PHASE5_FORCE_UNSUPPORTED", env, sizeof(env)) && atoi(env) != 0)
        {
            s.Supported = false;
            s.Reason = "Unsupported feature gate forced for validation";
        }
        if (GetEnvironmentVariableA("DX12_PHASE5_MESH_SHADER", env, sizeof(env)))
        {
            s.Options.Enabled = atoi(env) != 0;
        }
        if (GetEnvironmentVariableA("DX12_VIRTUAL_GEOMETRY_ENABLED", env, sizeof(env)))
        {
            VirtualGeometryTraversal::GetSettings().Enabled = atoi(env) != 0;
        }
        WriteGraphicsLog("Phase 5 Mesh Shader support=%u tier=%u SM=%u\n", s.Supported, static_cast<uint32_t>(s.Tier),
                         static_cast<uint32_t>(model.HighestShaderModel));
    }

    bool Supported()
    {
        return Data().Supported;
    }

    bool IsActive()
    {
        return Data().Active;
    }

    bool CoarseShadingSupported()
    {
        return Data().CoarseShadingSupported;
    }

    bool NativePipelineReady()
    {
        const auto& state = Data();
        return GetGeometryRenderingMode() != GeometryRenderingMode::Legacy && state.Supported &&
               !RendererSettings::GetComputeGBufferEnabled() && (state.Options.Enabled || MeshDebugRequested()) &&
               !state.Failed && state.NativeOpaquePSO && state.NativeVelocityPSO;
    }

    bool NativeReady()
    {
        return NativePipelineReady() && !VertexDeformation::HasDisplacedPlane();
    }

    bool PreparePipelines()
    {
        auto& s = Data();
        if (GetGeometryRenderingMode() == GeometryRenderingMode::Legacy ||
            (!s.Options.Enabled && !MeshDebugRequested()) || !s.Supported || s.Failed)
        {
            return false;
        }
        try
        {
            Initialize();
        }
        catch (const exception& error)
        {
            s.Failed = true;
            s.Reason = error.what();
            WriteGraphicsLog("Phase 5 traditional fallback: %s\n", error.what());
            return false;
        }
        return true;
    }

    void Prepare(RenderGraph& graph, RenderGraph::ResourceHandle instances, RenderGraph::ResourceHandle objects,
                 RenderGraph::ResourceHandle count, RenderGraph::ResourceHandle commands,
                 ID3D12Resource* objectResource, ID3D12Resource* countResource, ID3D12Resource* commandsResource,
                 uint32_t capacity, uint32_t maxPossibleObjects, uint32_t meshes)
    {
        auto& s = Data();
        s.Active = false;
        // Nanite で描けないディスプレイスメント付きプリミティブ（VG 未構築など）は通常の頂点パスで描く。
        // その間は混在パスを避けるため、残りも従来の描画にする。パイプラインは先に作っておき、
        // 次のフレームで Nanite のテッセレーションへ移れるようにする（作らないと永久に戻れない）。
        if (!PreparePipelines() || VertexDeformation::HasDisplacedPlane())
        {
            VirtualGeometryTraversal::InvalidateHistory();
            return;
        }
        s.FrameIndex = GraphicsDevice::GetFrameIndex();
        ++s.ComputeSerial;
        s.Objects = objectResource;
        s.Count = countResource;
        s.Commands = commandsResource;
        s.ObjectCapacity = capacity;
        s.Options.MaxMeshlets = clamp(s.Options.MaxMeshlets, 1u, 4000000u);
        auto& f = Current();
        auto prepare = [&](GpuSceneBuffer& buffer, uint32_t n, uint32_t stride) {
            buffer.BeginFrame(s.FrameIndex);
            buffer.Ensure(GraphicsDevice::GetDevice(), n, stride, s.FrameIndex, L"Phase 5 Frame Buffer", true);
        };
        try
        {
            MeshletManager::Prepare(graph, meshes);
            // 全 LOD の準備済み範囲の最大値を Shutdown まで保持し、旧世代の範囲も過小評価しない。
            for (const auto& range : MeshletManager::Ranges())
            {
                s.PeakMeshletsPerMesh = (max)(s.PeakMeshletsPerMesh, range.MeshletCount);
            }
            // GPUDrivenCompactCS は穴を含む各スロットから最大 1 件、ClusterCullingCS は 1 件につき
            // 最大 1 範囲を予約する。バッファの丸め容量ではなく、この上限をカリングと描画で共有する。
            const uint32_t slots = (min)(capacity, GpuScene::Statistics().InstanceSlots);
            const uint64_t upperBound = uint64_t(slots) * s.PeakMeshletsPerMesh;
            s.Parameters.Capacity = static_cast<uint32_t>(clamp<uint64_t>(upperBound, 1, s.Options.MaxMeshlets));
            prepare(f.Candidates, s.Parameters.Capacity, 16);
            prepare(f.Visible, s.Parameters.Capacity, 8);
            prepare(f.Counters, 16, 4);
            prepare(f.Arguments, 2, 12); // +0: メッシュ描画、+12: メッシュレットのカリング。
            prepare(f.Fallback, capacity, 24);
            VirtualGeometryTraversal::Prepare(graph,
                                              {instances, objects, count, objectResource, countResource, capacity});
            const bool overdraw =
                VirtualGeometryTraversal::GetSettings().View == VirtualGeometryTraversal::DebugView::Overdraw;
            {
                // マテリアルごとの専用 PSO があるマテリアルは、ビンを分けて専用 PSO で描く
                std::vector<uint32_t> specialized;
                s.NativeSpecialized.clear();
                if (!overdraw && s.NativeBinnedOpaquePSO)
                {
                    for (const auto& item :
                         MaterialGraphSpecialization::BuildNativeMaterials(VirtualGeometryBinning::MaxSpecializedMaterials))
                    {
                        specialized.push_back(item.Material);
                        s.NativeSpecialized.push_back(item);
                    }
                    // グラフの無いマテリアルも専用のビンに分け、VM を含まない PS で描く（残りの枠の分だけ）
                    if (s.NativeBinnedPlainPSO)
                    {
                        static std::vector<GpuScene::PlainMaterial> plain;
                        GpuScene::PlainNativeMaterials(plain);
                        for (const auto& item : plain)
                        {
                            if (specialized.size() >= VirtualGeometryBinning::MaxSpecializedMaterials)
                            {
                                break;
                            }
                            ID3D12PipelineState* pipeline =
                                !item.NeedsDepthExport && s.NativeBinnedPlainNoDepthPSO ? s.NativeBinnedPlainNoDepthPSO.Get()
                                                                                         : s.NativeBinnedPlainPSO.Get();
                            specialized.push_back(item.Material);
                            s.NativeSpecialized.push_back({item.Material, pipeline});
                        }
                    }
                }
                VirtualGeometryBinning::SetSpecializedMaterials(specialized);
            }
            // mesh nodes（Work Graph）で描けるフレームは、マテリアルビンの 4 パスと並べ替えを丸ごと省く
            const bool meshNodes = VirtualGeometryMeshNodes::BeginFrame(
                s.NativeSpecialized, overdraw, VirtualGeometryTraversal::SelectedCapacity());
            VirtualGeometryBinning::BeginFrame(!meshNodes && s.NativeBinnedOpaquePSO.Get() &&
                                                   s.NativeBinnedVelocityPSO.Get() &&
                                                   (!overdraw || s.NativeBinnedOverdrawPSO.Get()),
                                               meshNodes ? "Mesh nodes raster active; material bins skipped" : nullptr);
            // メッシュレット経路の mesh nodes：専用 PS の区画を組み込む設定のときだけ、専用 PSO のマテリアルを集める
            // （組み込まないときは汎用の区画だけで描く。集めると専用 PSO のコンパイルが走るため）
            std::vector<MaterialGraphSpecialization::NativeMaterial> meshletSpecialized;
            if (VirtualGeometryMeshNodes::GetSettings().Enabled && VirtualGeometryMeshNodes::GetSettings().Specialization)
            {
                meshletSpecialized = MaterialGraphSpecialization::BuildMeshletMaterials(
                    VirtualGeometryMeshNodes::MaxSlots - 1);
            }
            VirtualGeometryMeshNodes::BeginMeshletFrame(meshletSpecialized);
        }
        catch (const exception& error)
        {
            s.Failed = true;
            s.Reason = error.what();
            WriteGraphicsLog("Phase 5 buffer allocation fallback: %s\n", error.what());
            return;
        }
        auto& p = s.Parameters;
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        XMStoreFloat4x4(&p.VP, view * projection);
        XMStoreFloat4x4(&p.PreviousVP, XMLoadFloat4x4(&GraphicsDevice::GetPreviousViewMatrix()) *
                                           XMLoadFloat4x4(&GraphicsDevice::GetPreviousProjectionMatrix()));
        XMStoreFloat4(&p.Camera, XMMatrixInverse(nullptr, view).r[3]);
        if (GPUVisibility::GetSettings().FreezeCamera)
        {
            p.VP = GPUVisibility::CullingViewProjection();
            // 現在のカメラとカリング用カメラが異なる間は、法線コーンを無効にする。
        }
        p.ObjectCapacity = capacity;
        p.Meshes = meshes;
        p.Materials = GpuScene::Statistics().Materials;
        p.Frustum = s.Options.Frustum;
        p.Cone = s.Options.Cone && !GPUVisibility::GetSettings().FreezeCamera;
        p.Occlusion = s.Options.Occlusion && GPUVisibility::HistoryValid();
        p.Clusters = s.Options.Clusters;
        p.Bias = s.Options.Bias;
        p.Width = float((max)(1u, OcclusionCulling::GetWidth()));
        p.Height = float((max)(1u, OcclusionCulling::GetHeight()));
        p.Mips = (max)(1u, OcclusionCulling::GetMipCount());
        auto candidate = Import(graph, "Meshlet Candidates", f.Candidates, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto visible = Import(graph, "Visible Meshlets", f.Visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto stats = Import(graph, "Meshlet Counters", f.Counters, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto args = Import(graph, "Mesh Dispatch Arguments", f.Arguments, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        auto fallback =
            Import(graph, "Mesh Shader Fallback Commands", f.Fallback, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        vector<RenderGraph::ResourceHandle> asset;
        GpuSceneBuffer* sources[] = {&MeshletManager::RangeBuffer(), &MeshletManager::ClusterBuffer(),
                                     &MeshletManager::BoundsBuffer(), &MeshletManager::MeshletBuffer()};
        for (auto* source : sources)
        {
            asset.push_back(
                Import(graph, "Meshlet Asset SRV", *source, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
        auto materials = External(graph, "Meshlet Material Flags", GpuScene::MaterialBuffer(),
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto nativeSuccess = Import(graph, "Nanite Successful Instances", VirtualGeometryTraversal::SuccessBuffer(),
                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        RenderGraph::ResourceHandle hiz;
        if (OcclusionCulling::GetPreviousResource())
        {
            hiz =
                External(graph, "Meshlet Hi-Z", OcclusionCulling::GetPreviousResource(), OcclusionCulling::ReadState());
        }
        graph.AddPass(
            "Meshlet Counter Reset",
            [=](RenderGraph::PassBuilder& b) {
                b.Write(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            },
            [](ID3D12GraphicsCommandList* list) {
                BindCompute(list);
                list->SetPipelineState(Data().ResetPSO.Get());
                list->Dispatch(1, 1, 1);
            });
        graph.AddPass(
            "Cluster Culling / Meshlet Candidates",
            [=](RenderGraph::PassBuilder& b) {
                b.Read(instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(objects, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(materials, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                b.Read(nativeSuccess, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                for (auto handle : asset)
                {
                    b.Read(handle, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                if (OcclusionCulling::GetPreviousResource())
                {
                    b.Read(hiz, OcclusionCulling::ReadState());
                }
                b.Write(candidate, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .ReadWrite(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(fallback, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            },
            [maxPossibleObjects](ID3D12GraphicsCommandList* list) {
                // The buffer capacity may still reflect a larger scene. Launch only for slots that can
                // produce a compacted object; the shader guards against the actual GPU-written count.
                if (maxPossibleObjects == 0)
                {
                    return;
                }
                RenderProfiler::ScopedEvent profile("Cluster Culling", list);
                BindCompute(list);
                list->SetPipelineState(Data().ClusterPSO.Get());
                const auto groups = Meshlets::DispatchDimensions(maxPossibleObjects);
                list->Dispatch(groups[0], groups[1], groups[2]);
            });
        const bool indirectCull = s.Parameters.Capacity >= CullIndirectMinCapacity && s.CullArgsPSO && s.CullSignature;
        if (indirectCull)
        {
            graph.AddPass(
                "Build Meshlet Cull Dispatch",
                [=](RenderGraph::PassBuilder& b) {
                    b.Read(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                        .Write(args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                },
                [](ID3D12GraphicsCommandList* list) {
                    RenderProfiler::ScopedEvent profile("Meshlet Cull Dispatch Generation", list);
                    BindCompute(list);
                    list->SetPipelineState(Data().CullArgsPSO.Get());
                    list->Dispatch(1, 1, 1);
                });
        }
        graph.AddPass(
            "Meshlet Culling",
            [=](RenderGraph::PassBuilder& b) {
                if (indirectCull)
                {
                    b.Read(args, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                }
                b.Read(instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(materials, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                for (auto handle : asset)
                {
                    b.Read(handle, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                if (OcclusionCulling::GetPreviousResource())
                {
                    b.Read(hiz, OcclusionCulling::ReadState());
                }
                b.ReadWrite(candidate, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .ReadWrite(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(visible, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            },
            [indirectCull](ID3D12GraphicsCommandList* list) {
                RenderProfiler::ScopedEvent profile("Meshlet Culling", list);
                BindCompute(list, indirectCull);
                list->SetPipelineState(Data().CullPSO.Get());
                if (indirectCull)
                {
                    list->ExecuteIndirect(Data().CullSignature.Get(), 1, Current().Arguments.Resource(),
                                          CullIndirectOffset, nullptr, 0);
                }
                else
                {
                    list->Dispatch((Data().Parameters.Capacity + 63) / 64, 1, 1);
                }
            });
        // メッシュレットの mesh nodes が使えるときは、DispatchMesh 引数の作成パスを省く（可視件数は GPU が直接読む）
        const bool meshletNodesReady =
            VirtualGeometryMeshNodes::Ready(VirtualGeometryMeshNodes::Variant::MeshletOpaque) &&
            VirtualGeometryMeshNodes::Ready(VirtualGeometryMeshNodes::Variant::MeshletVelocity) &&
            Data().Parameters.Capacity <= VirtualGeometryMeshNodes::MaxClusters;
        if (!meshletNodesReady)
        graph.AddPass(
            "Build Mesh Dispatch Arguments",
            [=](RenderGraph::PassBuilder& b) {
                b.ReadWrite(stats, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                    .Write(args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            },
            [](ID3D12GraphicsCommandList* list) {
                RenderProfiler::ScopedEvent profile("Mesh Dispatch Generation", list);
                BindCompute(list);
                list->SetPipelineState(Data().DispatchPSO.Get());
                list->Dispatch(1, 1, 1);
            });
        s.Active = true;
    }

    static bool DrawPass(ID3D12GraphicsCommandList* list, GpuSceneBuffer& vertices, bool velocity,
                         VirtualGeometryTraversal::RasterPhase phase)
    {
        auto& s = Data();
        if (!s.Active)
        {
            return false;
        }
        RenderGraph graph;
        bool binning = VirtualGeometryBinning::Active();
        const bool overdrawView =
            !velocity && VirtualGeometryTraversal::GetSettings().View == VirtualGeometryTraversal::DebugView::Overdraw;
        const auto nodeVariant = velocity       ? VirtualGeometryMeshNodes::Variant::Velocity
                                 : overdrawView ? VirtualGeometryMeshNodes::Variant::Overdraw
                                                : VirtualGeometryMeshNodes::Variant::Opaque;
        const bool meshNodes = !binning && VirtualGeometryMeshNodes::Ready(nodeVariant);
        VirtualGeometryBinning::Prepare(graph, phase);
        // 再判定パスはネイティブクラスターのみ。メッシュレットとフォールバック用のリソースは遷移させない。
        const bool drawMeshlets = phase != VirtualGeometryTraversal::RasterPhase::Second;
        RenderGraph::ResourceHandle vertex, visible, stats, args, fallback, count;
        vector<RenderGraph::ResourceHandle> asset;
        asset.reserve(drawMeshlets ? 10 : 7);
        if (drawMeshlets)
        {
            vertex = Import(graph, "Mesh Shader Global Vertices", vertices,
                            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
            visible = Import(graph, "Mesh Shader Visible List", Current().Visible,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            stats = Import(graph, "Mesh Shader Count", Current().Counters,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            args = Import(graph, "Mesh Shader Dispatch", Current().Arguments, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            fallback = Import(graph, "Mesh Shader Fallback", Current().Fallback, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            count = External(graph, "Fallback Count", s.Count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            GpuSceneBuffer* sources[] = {&MeshletManager::MeshletBuffer(), &MeshletManager::VertexBuffer(),
                                         &MeshletManager::PrimitiveBuffer()};
            for (auto* source : sources)
            {
                asset.push_back(
                    Import(graph, "Mesh Shader Asset", *source, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
            }
        }
        auto scene = External(graph, "Mesh Shader Instances", GpuScene::InstanceBuffer(),
                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto material = External(graph, "Mesh Shader Materials", GpuScene::MaterialBuffer(),
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        auto debug = External(graph, "Mesh Shader Visibility Debug", GPUVisibility::ResultBuffer(),
                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        GpuSceneBuffer* nativeSources[] = {&VirtualGeometryResources::ClusterBuffer(),
                                           &VirtualGeometryResources::AssetBuffer(),
                                           &VirtualGeometryResources::TriangleBuffer(),
                                           &VirtualGeometryResources::VertexBuffer(),
                                           binning ? &VirtualGeometryBinning::VisibleBuffer()
                                                   : &VirtualGeometryTraversal::VisibleBuffer(phase),
                                           &VirtualGeometryTraversal::CounterBuffer(phase)};
        for (auto* source : nativeSources)
        {
            asset.push_back(Import(graph, "Native VirtualGeometry Raster Input", *source,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
        auto& nativeArgumentBuffer =
            binning ? VirtualGeometryBinning::ArgumentBuffer() : VirtualGeometryTraversal::ArgumentBuffer(phase);
        auto nativeArgs = Import(graph, "Native VirtualGeometry Dispatch", nativeArgumentBuffer,
                                 D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        RenderGraph::ResourceHandle binCount;
        if (binning)
        {
            binCount = Import(graph, "Native material bin count", VirtualGeometryBinning::CounterBuffer(),
                              D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
        asset.push_back(Import(graph, "Geometry Raster Residency", VirtualGeometryStreaming::ResidencyBuffer(),
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        // 負荷削減：常駐ページ（数千個の 64KB バッファ）を毎パス RenderGraph に登録しない。
        //   以前は FindImportedResource の線形探索（ページ数の 2 乗）と、ページごとの遷移バリア 2 回 × 3 パス
        //   （1 回目 / 2 回目 / Velocity）で GBuffer の CPU 時間の大半を使っていた。
        //   ページはコピーキューで書かれ、直接キューでは常に COMMON のバッファ。バッファは COMMON から
        //   読み取り状態へ暗黙に昇格し、ExecuteCommandLists の終わりに COMMON へ戻るので、明示的な遷移は不要
        graph.AddPass(
            velocity ? "Mesh Shader Velocity" : "Mesh Shader Opaque",
            [=, &asset](RenderGraph::PassBuilder& b) {
                auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                b.Read(scene, read).Read(material, read).Read(debug, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                if (drawMeshlets)
                {
                    b.Read(vertex, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                        .Read(visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                        .Read(stats, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                        .Read(args, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)
                        .Read(fallback, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)
                        .Read(count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                }
                b.Read(nativeArgs, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                if (binning)
                {
                    b.Read(binCount, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                }
                for (auto handle : asset)
                {
                    b.Read(handle, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
            },
            [&vertices, velocity, phase, binning, meshNodes, nodeVariant, drawMeshlets](
                ID3D12GraphicsCommandList* commands) {
                auto& data = Data();
                RenderProfiler::ScopedEvent profile(velocity ? "Mesh Shader Velocity" : "Mesh Shader Opaque", commands);
                ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
                commands->SetDescriptorHeaps(1, &heap);
                commands->SetGraphicsRootSignature(data.OpaqueRoot.Get());
                NoiseCacheBindings::BindGraphics(commands, NoiseCacheBindings::MeshRoot);
                ConstantBuffer3D constants{};
                XMMATRIX view, projection;
                const auto cameraEntity = Camera::GetCameraEntity();
                Camera::GetCameraMatrices(cameraEntity, view, projection);
                constants.View = XMMatrixTranspose(view);
                constants.Projection = XMMatrixTranspose(projection);
                constants.ViewportSize = {static_cast<float>(GraphicsDevice::GetSceneWidth()),
                                          static_cast<float>(GraphicsDevice::GetSceneHeight())};
                if (ComponentManager::HasComponent<TransformComponent>(cameraEntity))
                {
                    constants.CameraPos =
                        ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity).Position;
                }
                constants.PreviousViewProjection =
                    XMMatrixTranspose(XMLoadFloat4x4(&GraphicsDevice::GetPreviousViewMatrix()) *
                                      XMLoadFloat4x4(&GraphicsDevice::GetPreviousProjectionMatrix()));
                commands->SetGraphicsRootDescriptorTable(1, FrameConstants::AllocateTransientConstantBuffer(constants));
                commands->SetGraphicsRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
                commands->SetGraphicsRootShaderResourceView(3, GpuScene::MaterialBuffer()->GetGPUVirtualAddress());
                commands->SetGraphicsRootShaderResourceView(6, GPUVisibility::ResultBuffer()->GetGPUVirtualAddress());
                CD3DX12_GPU_DESCRIPTOR_HANDLE textures(heap->GetGPUDescriptorHandleForHeapStart(),
                                                       FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                                       FrameConstants::GetCbvIncrementSize());
                commands->SetGraphicsRootDescriptorTable(4, textures);
                const uint32_t limits[] = {FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                           static_cast<uint32_t>(TextureManager::GetDefaultTextureIndex()) -
                                               FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                           GPUVisibility::ShadingDebugMode()};
                commands->SetGraphicsRoot32BitConstants(5, 3, limits, 0);
                {
                    uint32_t detail[TerrainDetailSettings::kConstantCount];
                    TerrainDetailSettings::Get().Pack(detail, RenderConfiguration::GetResolutionScale());
                    commands->SetGraphicsRoot32BitConstants(5, TerrainDetailSettings::kConstantCount, detail, 4);
                }
                commands->SetGraphicsRootConstantBufferView(17,
                                                            LightingResources::GetCurrentLightConstantBufferAddress());
                if (drawMeshlets)
                {
                    ID3D12Resource* resources[] = {MeshletManager::MeshletBuffer().Resource(),
                                                   MeshletManager::VertexBuffer().Resource(),
                                                   MeshletManager::PrimitiveBuffer().Resource(),
                                                   vertices.Resource(),
                                                   Current().Visible.Resource(),
                                                   Current().Counters.Resource()};
                    for (uint32_t i = 0; i < _countof(resources); ++i)
                    {
                        commands->SetGraphicsRootShaderResourceView(7 + i, resources[i]->GetGPUVirtualAddress());
                    }
                    commands->SetGraphicsRoot32BitConstant(13, 0, 0);
                    commands->SetPipelineState(velocity ? data.VelocityFallbackPSO.Get() : data.FallbackPSO.Get());
                    commands->ExecuteIndirect(data.FallbackSignature.Get(), data.ObjectCapacity,
                                              Current().Fallback.Resource(), 0, data.Count, 0);
                    const auto view = VirtualGeometryTraversal::GetSettings().View;
                    const bool meshletColors =
                        data.Options.Colors || view == VirtualGeometryTraversal::DebugView::Cluster;
                    commands->SetGraphicsRoot32BitConstant(13, meshletColors, 0);
                    // mesh nodes：BuildMeshDispatchCS の引数もマテリアルの区画への並べ替えも使わず、可視リストと件数を
                    // GPU が読んで描く（専用 PSO の区画は mesh node 配列 VGRaster[k] が受け持つ）。
                    // 作成中・非対応・容量超過のときだけ、下の従来の経路（区画の並べ替え + ExecuteIndirect）で描く
                    const auto meshletVariant = velocity ? VirtualGeometryMeshNodes::Variant::MeshletVelocity
                                                         : VirtualGeometryMeshNodes::Variant::MeshletOpaque;
                    bool meshletNodes = false;
                    if (VirtualGeometryMeshNodes::Ready(meshletVariant))
                    {
                        // Visible の丸め容量は 4,194,304 に達し、32 チャンクの上限 4,194,240 を超え得る。
                        // 引数生成を省略する判定と同じ、カリングで保証された上限を渡す。
                        RenderProfiler::ScopedEvent nodeProfile(
                            velocity ? "Meshlet Velocity Mesh Nodes" : "Meshlet Mesh Nodes", commands);
                        meshletNodes =
                            VirtualGeometryMeshNodes::DispatchPipline(commands, meshletVariant, data.Parameters.Capacity);
                    }
                    // マテリアルごとの専用 PSO：可視メッシュレットをマテリアルの区画に並べ替え、
                    // 区画ごとに自分の PSO で 1 回だけ描く（メッシュシェーダーの処理は重複しない）
                    MaterialGraphSpecialization::DrawPlan plan;
                    if (!meshletNodes && !velocity && !meshletColors)
                    {
                        plan = MaterialGraphSpecialization::BuildDrawPlan(MaterialGraphSpecialization::Pipeline::Meshlet,
                                                                          1u);
                    }
                    MaterialGraphSpecialization::PartitionOutput partition;
                    bool specialized = false;
                    if (plan.Active())
                    {
                        RenderProfiler::ScopedEvent partitionProfile("Material Partition", commands);
                        specialized = MaterialGraphSpecialization::PartitionMeshlets(
                            commands, plan, Current().Visible.Resource(), Current().Counters.Resource(), 4,
                            Current().Visible.Capacity(), partition);
                    }
                    if (meshletNodes)
                    {
                        // DispatchGraph で描画済み
                    }
                    else if (specialized)
                    {
                        // 次のネイティブ描画でルート 7～12 を上書きするため、区画の SRV を戻す必要はない。
                        commands->SetGraphicsRootShaderResourceView(11, partition.Items->GetGPUVirtualAddress());
                        for (uint32_t segment = 0; segment < plan.Segments(); ++segment)
                        {
                            commands->SetGraphicsRootShaderResourceView(
                                12, partition.Counters->GetGPUVirtualAddress() +
                                        MaterialGraphSpecialization::PartitionRecords + segment * 16);
                            commands->SetPipelineState(segment == 0 ? plan.Generic : plan.Passes[segment - 1]);
                            commands->ExecuteIndirect(data.MeshSignature.Get(), 1, partition.Counters,
                                                      MaterialGraphSpecialization::PartitionArguments + segment * 12,
                                                      nullptr, 0);
                        }
                    }
                    else
                    {
                        commands->SetPipelineState(velocity ? data.VelocityPSO.Get() : data.OpaquePSO.Get());
                        commands->ExecuteIndirect(data.MeshSignature.Get(), 1, Current().Arguments.Resource(), 0, nullptr,
                                                  0);
                    }
                }
                ID3D12Resource* nativeResources[] = {VirtualGeometryResources::ClusterBuffer().Resource(),
                                                     VirtualGeometryResources::AssetBuffer().Resource(),
                                                     VirtualGeometryResources::TriangleBuffer().Resource(),
                                                     VirtualGeometryResources::VertexBuffer().Resource(),
                                                     binning
                                                         ? VirtualGeometryBinning::VisibleBuffer().Resource()
                                                         : VirtualGeometryTraversal::VisibleBuffer(phase).Resource(),
                                                     VirtualGeometryTraversal::CounterBuffer(phase).Resource()};
                for (uint32_t index = 0; index < 6; ++index)
                {
                    uint64_t offset = index == 5 ? VirtualGeometryTraversal::CounterOffset(phase) : 0;
                    commands->SetGraphicsRootShaderResourceView(
                        7 + index, nativeResources[index]->GetGPUVirtualAddress() + offset);
                }
                const auto& visualization = VirtualGeometryTraversal::GetSettings();
                uint32_t debugView = static_cast<uint32_t>(visualization.View);
                if (!debugView && data.Options.Colors)
                {
                    debugView = static_cast<uint32_t>(VirtualGeometryTraversal::DebugView::Cluster);
                }
                if (!debugView && (visualization.LevelColors || GPUVisibility::GetSettings().DebugMode == 2))
                {
                    debugView = static_cast<uint32_t>(VirtualGeometryTraversal::DebugView::LOD);
                }
                const auto displacementTextures = MaterialManager::DisplacementTextures();
                static std::vector<D3D12_RESOURCE_BARRIER> displacementBarriers;
                displacementBarriers.clear();
                if (displacementBarriers.capacity() < displacementTextures.size())
                {
                    displacementBarriers.reserve(displacementTextures.size());
                }
                for (auto* texture : displacementTextures)
                {
                    displacementBarriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(
                        texture, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
                }
                if (!displacementBarriers.empty())
                {
                    commands->ResourceBarrier(static_cast<UINT>(displacementBarriers.size()), displacementBarriers.data());
                }
                const float time = MaterialManager::GraphTime();
                const float previousTime = (std::max)(0.0f, time - World::GetDeltaTime());
                // ディスプレイスメントの動的テッセレーションは Debug / Release とも常に有効
                // （以前は Debug で 0 になり、平面がローポリのまま表示されていた）
                constexpr uint32_t alwaysSubdivideDisplacement = 1;
                // 接近時の粗いシェーディング：不透明の GBuffer 描画だけ（デバッグ表示中は等倍で見せる）
                ComPtr<ID3D12GraphicsCommandList5> shadingRateCommands;
                const bool coarseShading = !velocity && debugView == 0 && visualization.CoarseShadingWhenMagnified &&
                                           data.CoarseShadingSupported &&
                                           SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&shadingRateCommands)));
                const float coarseWorldPerPixel =
                    coarseShading ? std::clamp(visualization.CoarseShadingMillimetersPerPixel, 0.1f, 50.0f) * 0.001f
                                  : 0.0f;
                // 深度出力の有無によるマテリアルの絞り込み（VirtualGeometryMS.hlsl の NATIVE_DEPTH_FILTER_* と一致させる）
                constexpr uint32_t depthFilterAll = 0, depthFilterExporting = 1, depthFilterPlain = 2;
                const uint32_t geometryConstants[] = {debugView, std::bit_cast<uint32_t>(time),
                                                     std::bit_cast<uint32_t>(previousTime),
                                                     alwaysSubdivideDisplacement,
                                                     std::bit_cast<uint32_t>(coarseWorldPerPixel), depthFilterAll};
                commands->SetGraphicsRoot32BitConstants(13, _countof(geometryConstants), geometryConstants, 0);
                const auto setDepthFilter = [commands](uint32_t filter) {
                    commands->SetGraphicsRoot32BitConstants(13, 1, &filter, 5);
                };
                commands->SetGraphicsRootShaderResourceView(
                    14, VirtualGeometryStreaming::ResidencyBuffer().Resource()->GetGPUVirtualAddress());
                commands->SetGraphicsRootDescriptorTable(15, VirtualGeometryStreaming::PageDescriptors());
                const bool overdraw = !velocity && visualization.View == VirtualGeometryTraversal::DebugView::Overdraw;
                ID3D12PipelineState* nativePipeline = nullptr;
                ID3D12PipelineState* noDepthPipeline = nullptr;
                if (binning)
                {
                    nativePipeline = velocity ? data.NativeBinnedVelocityPSO.Get() : data.NativeBinnedOpaquePSO.Get();
                    noDepthPipeline = data.NativeBinnedOpaqueNoDepthPSO.Get();
                }
                else
                {
                    nativePipeline = velocity ? data.NativeVelocityPSO.Get() : data.NativeOpaquePSO.Get();
                    noDepthPipeline = data.NativeOpaqueNoDepthPSO.Get();
                }
                ID3D12PipelineState* genericPipeline = nativePipeline;
                if (overdraw)
                {
                    genericPipeline = binning ? data.NativeBinnedOverdrawPSO.Get() : data.NativeOverdrawPSO.Get();
                }
                // PS が深度を出力すると VRS の粗いシェーディングが無効になる（D3D12 の仕様）。粗く塗るときは
                // POM を使うマテリアル（深度を出力する PS）と使わないマテリアル（深度を出力しない PS）を分けて 2 回描く。
                // mesh nodes は、深度を出力しない版のグラフができていて、専用 PS の区画が無い（汎用 PS だけの）ときに限る
                const bool noDepthReady =
                    meshNodes ? VirtualGeometryMeshNodes::Ready(VirtualGeometryMeshNodes::Variant::OpaqueNoDepth) &&
                                    VirtualGeometryMeshNodes::SpecializedMaterials().empty()
                              : noDepthPipeline != nullptr;
                const bool splitByDepthExport = coarseShading && !overdraw && noDepthReady;
                RenderProfiler::ScopedEvent nativeProfile(
                    meshNodes ? (velocity ? "Nanite Velocity Mesh Nodes" : "Nanite Mesh Nodes")
                              : (velocity ? "Nanite Velocity Mesh Shader" : "Nanite Mesh Shader"),
                    commands);
                if (shadingRateCommands)
                {
                    // 三角形ごとの画素レート（SV_ShadingRate）を採用する。基準は 1×1 なので、MS が 1×1 を出せば従来どおり
                    const D3D12_SHADING_RATE_COMBINER combiners[D3D12_RS_SET_SHADING_RATE_COMBINER_COUNT] = {
                        D3D12_SHADING_RATE_COMBINER_MAX, D3D12_SHADING_RATE_COMBINER_PASSTHROUGH};
                    shadingRateCommands->RSSetShadingRate(D3D12_SHADING_RATE_1X1, combiners);
                }
                // ExecuteIndirect で描く（mesh nodes を使わないとき・記録できなかったとき）。
                // drawSpecialized：専用 PSO のビンも描くか（2 回に分けるときは 1 回目だけ）
                const auto drawIndirect = [&](ID3D12PipelineState* pipeline, bool drawSpecialized) {
                    commands->SetPipelineState(pipeline);
                    if (!binning)
                    {
                        commands->ExecuteIndirect(data.MeshSignature.Get(), 1,
                                                  VirtualGeometryTraversal::ArgumentBuffer(phase).Resource(),
                                                  VirtualGeometryTraversal::ArgumentOffset(phase), nullptr, 0);
                        return;
                    }
                    commands->ExecuteIndirect(data.MaterialBinSignature.Get(),
                                              VirtualGeometryBinning::MaximumCommands(),
                                              VirtualGeometryBinning::ArgumentBuffer().Resource(), 0,
                                              VirtualGeometryBinning::CounterBuffer().Resource(), 0);
                    const auto& split = VirtualGeometryBinning::SpecializedMaterials();
                    if (!drawSpecialized || split.empty())
                    {
                        return;
                    }
                    if (splitByDepthExport)
                    {
                        setDepthFilter(depthFilterAll);
                    }

                    // Prefix は空のビンも含めて専用ビンのコマンドを連続して書く。
                    // 順序と各コマンドのルート定数を保ち、同じ PSO が続く区間だけをまとめる。
                    const auto drawBins = [&](uint32_t first, uint32_t end) {
                        commands->ExecuteIndirect(data.MaterialBinSignature.Get(), end - first,
                                                  VirtualGeometryBinning::ArgumentBuffer().Resource(),
                                                  VirtualGeometryBinning::SpecializedCommandOffset(first), nullptr, 0);
                    };
                    const uint32_t specializedCount = static_cast<uint32_t>(split.size());
                    if (velocity)
                    {
                        // Velocity は汎用ビンと専用ビンすべての PSO が共通。
                        drawBins(0, specializedCount);
                        return;
                    }

                    const auto& materials = data.NativeSpecialized;
                    uint32_t first = 0;
                    for (uint32_t index = 0; index < specializedCount; ++index)
                    {
                        const auto match = std::find_if(materials.rbegin(), materials.rend(),
                                                        [&](const auto& item) { return item.Material == split[index]; });
                        auto* next = match == materials.rend() ? nativePipeline : match->Pso;
                        if (next == pipeline)
                        {
                            continue;
                        }
                        if (first != index)
                        {
                            drawBins(first, index);
                        }
                        first = index;
                        pipeline = next;
                        commands->SetPipelineState(pipeline);
                    }
                    drawBins(first, specializedCount);
                };
                // mesh nodes：可視クラスターをチャンク単位で DispatchGraph 1 回にまとめて描く（件数は GPU が読む）。
                // バッファ再利用時も現在のフレームの上限までしか空チャンクを起動しない。
                const uint32_t nativeDispatchCapacity = VirtualGeometryTraversal::SelectedCapacity();
                const auto drawPass = [&](VirtualGeometryMeshNodes::Variant variant, ID3D12PipelineState* pipeline,
                                          bool drawSpecialized) {
                    const bool graphDispatched =
                        meshNodes &&
                        VirtualGeometryMeshNodes::DispatchPipline(commands, variant, nativeDispatchCapacity);
                    if (!graphDispatched)
                    {
                        drawIndirect(pipeline, drawSpecialized);
                    }
                };
                if (splitByDepthExport)
                {
                    // 1 回目：POM のあるマテリアル（と専用 PSO のビン）を、深度を出力する PS で描く
                    setDepthFilter(depthFilterExporting);
                    drawPass(nodeVariant, nativePipeline, true);
                    // 2 回目：POM の無いマテリアルを、深度を出力しない PS で描く（VRS の 2×2 が効く）。
                    // 深度を出力しない PSO が無いときの ExecuteIndirect は、深度を出力する PSO で描く（見た目は同じ）
                    setDepthFilter(depthFilterPlain);
                    drawPass(VirtualGeometryMeshNodes::Variant::OpaqueNoDepth,
                             noDepthPipeline ? noDepthPipeline : nativePipeline, false);
                    setDepthFilter(depthFilterAll);
                }
                else
                {
                    drawPass(nodeVariant, genericPipeline, true);
                }
                if (shadingRateCommands)
                {
                    // 後続のパスへ持ち越さない（既定の 1×1・合成なしへ戻す）
                    shadingRateCommands->RSSetShadingRate(D3D12_SHADING_RATE_1X1, nullptr);
                }
                if (!displacementBarriers.empty())
                {
                    for (auto& barrier : displacementBarriers)
                    {
                        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
                    }
                    commands->ResourceBarrier(static_cast<UINT>(displacementBarriers.size()), displacementBarriers.data());
                }
            });
        if (!graph.Compile() || !graph.Execute(list))
        {
            throw runtime_error(graph.GetLastError());
        }
        return true;
    }

    bool Draw(ID3D12GraphicsCommandList* list, GpuSceneBuffer& vertices)
    {
        return DrawPass(list, vertices, false, VirtualGeometryTraversal::RasterPhase::First);
    }

    bool DrawSecondPass(ID3D12GraphicsCommandList* list, GpuSceneBuffer& vertices)
    {
        VirtualGeometryTraversal::Retest(list);
        if (!VirtualGeometryTraversal::TwoPassActive())
        {
            return false;
        }
        return DrawPass(list, vertices, false, VirtualGeometryTraversal::RasterPhase::Second);
    }

    bool DrawVelocity(ID3D12GraphicsCommandList* list, GpuSceneBuffer& vertices)
    {
        return DrawPass(list, vertices, true, VirtualGeometryTraversal::RasterPhase::Combined);
    }

    void DrawDebug()
    {
        auto& s = Data();
        {
            // ディスプレイスメント地形 Plane のピクセル側の細部。変更はすぐ反映される
            auto& detail = TerrainDetailSettings::Get();
            detail.SuperResolution = true;
            if (ImGui::CollapsingHeader("Terrain Pixel Detail (displacement plane)"))
            {
                ImGui::TextDisabled("Super resolution: Always On");
                ImGui::SliderFloat("fBm strength", &detail.FbmStrength, 0.0f, 2.0f);
                ImGui::SliderFloat("Gully (erosion) strength", &detail.GullyStrength, 0.0f, 2.0f);
                ImGui::SliderFloat("Tiled detail strength", &detail.TiledStrength, 0.0f, 2.0f);
                ImGui::SliderFloat("Tiled detail scale", &detail.TiledScale, 2.0f, 32.0f, "%.2f");
                // 対数スライダー：1 = ナイキスト距離、4 = 既定（中近景から自然に超解像へ移行）
                ImGui::SliderFloat("Super resolution distance", &detail.SuperResolutionDistance, 1.0f, 64.0f, "x%.2f",
                                   ImGuiSliderFlags_Logarithmic);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("超解像が効き始める距離の倍率（表示解像度基準。既定 x4.00）。\n"
                                      "大きくするほど遠くから細部が出るが、上げすぎると遠景でちらつくことがある");
                }
                ImGui::Checkbox("Micro cavity AO##TerrainDetail", &detail.Cavity);
                ImGui::BeginDisabled(!detail.Cavity);
                ImGui::SliderFloat("Cavity strength", &detail.CavityStrength, 0.0f, 4.0f);
                ImGui::EndDisabled();
                ImGui::Checkbox("Height self shadow##TerrainDetail", &detail.SelfShadow);
                ImGui::BeginDisabled(!detail.SelfShadow);
                ImGui::SliderInt("Self shadow steps", &detail.ShadowSteps, 1, 32);
                ImGui::SliderFloat("Self shadow strength", &detail.ShadowStrength, 0.0f, 1.0f);
                ImGui::EndDisabled();
                if (ImGui::Button("Reset##TerrainDetail"))
                {
                    detail = TerrainDetailSettings{};
                }
            }
        }
        ImGui::Checkbox("Enabled##Phase5", &s.Options.Enabled);
        ImGui::Text("Supported: %s Tier: %u Active: %s", s.Supported ? "Yes" : "No", static_cast<uint32_t>(s.Tier),
                    s.Active ? "Yes" : "No");
        ImGui::TextUnformatted(s.Reason.c_str());
        ImGui::Checkbox("Meshlet Frustum", &s.Options.Frustum);
        ImGui::Checkbox("Meshlet Cone", &s.Options.Cone);
        ImGui::Checkbox("Meshlet Occlusion", &s.Options.Occlusion);
        ImGui::Checkbox("Cluster Culling", &s.Options.Clusters);
        ImGui::SliderFloat("Meshlet Occlusion Bias", &s.Options.Bias, 0, 0.01f, "%.5f");
        ImGui::Checkbox("Meshlet Colors", &s.Options.Colors);
        ImGui::Checkbox("Meshlet Bounds", &s.Options.MeshletBounds);
        ImGui::Checkbox("Cluster Bounds", &s.Options.ClusterBounds);
        ImGui::Checkbox("Cone Axes", &s.Options.ConeAxes);
        int capacity = static_cast<int>(s.Options.MaxMeshlets);
        if (ImGui::InputInt("Meshlet Capacity (overflow falls back)", &capacity))
        {
            s.Options.MaxMeshlets = static_cast<uint32_t>(clamp(capacity, 1, 4000000));
        }
        uint64_t total = 0, clusters = 0;
        for (const auto& r : MeshletManager::Ranges())
        {
            total += r.MeshletCount;
            clusters += r.ClusterCount;
        }
        ImGui::Text("Asset meshlets: %llu Clusters: %llu", total, clusters);
        ImGui::Text("Meshlet buffer memory: %.2f MiB", double(MeshletManager::MemoryBytes()) / (1024 * 1024));
        uint64_t scratchBytes = 0;
        for (const auto& frame : s.Frames)
        {
            scratchBytes += frame.Candidates.MemoryBytes() + frame.Visible.MemoryBytes() +
                            frame.Counters.MemoryBytes() + frame.Arguments.MemoryBytes() + frame.Fallback.MemoryBytes();
        }
        const auto& asset = MeshletManager::AssetData();
        uint64_t metadataBytes = asset.Meshlets.size() * sizeof(Meshlets::Meshlet) +
                                 asset.Bounds.size() * sizeof(Meshlets::Bounds) +
                                 asset.Clusters.size() * sizeof(Meshlets::Cluster);
        uint64_t dataBytes = metadataBytes + (asset.Vertices.size() + asset.Primitives.size()) * 4;
        ImGui::Text("Metadata / meshlet asset data: %.2f / %.2f MiB", double(metadataBytes) / (1024 * 1024),
                    double(dataBytes) / (1024 * 1024));
        ImGui::Text("All frame scratch memory: %.2f MiB", double(scratchBytes) / (1024 * 1024));
        ImGui::Checkbox("Meshlet debug readback (stalls GPU)", &s.Options.DebugReadback);
        if (s.Options.DebugReadback)
        {
            ImGui::Text("Candidate %u Visible %u Cluster %u Visible cluster %u", s.Debug[11], s.Debug[1], s.Debug[2],
                        s.Debug[3]);
            ImGui::Text("Frustum %u Cone %u Occlusion %u Cluster-culled %u", s.Debug[4], s.Debug[5], s.Debug[6],
                        s.Debug[10]);
            ImGui::Text("Vertices %u Primitives %u Overflow fallback objects %u", s.Debug[7], s.Debug[8], s.Debug[9]);
        }
        for (const auto& pass : RenderProfiler::GetLatest().Passes)
        {
            if (pass.Name == "Cluster Culling" || pass.Name == "Meshlet Culling" ||
                pass.Name == "Mesh Dispatch Generation" || pass.Name == "Mesh Shader Opaque")
            {
                ImGui::Text("%s: %.4f GPU ms", pass.Name.c_str(), pass.GpuMs);
            }
        }
        if (s.Options.MeshletBounds || s.Options.ClusterBounds || s.Options.ConeAxes)
        {
            ImGui::TextDisabled("Preview requires debug readback; first 4096 candidates. Cyan visible, purple "
                                "cluster, red frustum, yellow cone, orange Hi-Z.");
            auto* draw = ImGui::GetWindowDrawList();
            const ImVec2 origin = ImGui::GetCursorScreenPos(), size(320, 180);
            draw->AddRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(100, 100, 100, 255));
            const auto& assets = MeshletManager::AssetData();
            XMMATRIX vp = XMLoadFloat4x4(&s.Parameters.VP);
            auto project = [&](XMVECTOR world, ImVec2& output) {
                XMFLOAT4 clip;
                XMStoreFloat4(&clip, XMVector4Transform(world, vp));
                if (clip.w <= 1e-5 || clip.z <= 0)
                {
                    return false;
                }
                float x = clip.x / clip.w * 0.5f + 0.5f, y = 0.5f - clip.y / clip.w * 0.5f;
                if (x < 0 || x > 1 || y < 0 || y > 1)
                {
                    return false;
                }
                output = ImVec2(origin.x + x * size.x, origin.y + y * size.y);
                return true;
            };
            const ImU32 colors[] = {IM_COL32(150, 150, 150, 160), IM_COL32(40, 230, 230, 160),
                                    IM_COL32(200, 80, 240, 160),  IM_COL32(250, 60, 60, 160),
                                    IM_COL32(240, 220, 40, 160),  IM_COL32(250, 150, 40, 160)};
            for (const auto& record : s.DebugRecords)
            {
                auto* instance = GpuScene::GetInstance(record[0]);
                if (!instance || record[1] >= assets.Bounds.size())
                {
                    continue;
                }
                XMMATRIX world = XMLoadFloat4x4(&instance->World);
                auto sphere = [&](const Meshlets::Bounds& bounds, ImU32 color) {
                    for (uint32_t axis = 0; axis < 3; ++axis)
                    {
                        ImVec2 previous;
                        bool have = false;
                        for (uint32_t step = 0; step <= 24; ++step)
                        {
                            float angle = XM_2PI * float(step) / 24;
                            float xyz[] = {bounds.Center.X, bounds.Center.Y, bounds.Center.Z};
                            xyz[axis] += cosf(angle) * bounds.Radius;
                            xyz[(axis + 1) % 3] += sinf(angle) * bounds.Radius;
                            ImVec2 current;
                            bool valid =
                                project(XMVector4Transform(XMVectorSet(xyz[0], xyz[1], xyz[2], 1), world), current);
                            if (have && valid)
                            {
                                draw->AddLine(previous, current, color);
                            }
                            previous = current;
                            have = valid;
                        }
                    }
                };
                auto color = colors[(min)(record[2], 5u)];
                const auto& bounds = assets.Bounds[record[1]];
                if (s.Options.MeshletBounds)
                {
                    sphere(bounds, color);
                }
                if (s.Options.ClusterBounds && record[3] < assets.Clusters.size() &&
                    record[1] == assets.Clusters[record[3]].MeshletOffset)
                {
                    sphere(assets.Clusters[record[3]].Bounds, IM_COL32(190, 190, 255, 180));
                }
                if (s.Options.ConeAxes && bounds.ConeCutoff < 1)
                {
                    ImVec2 a, b;
                    auto center = XMVectorSet(bounds.Center.X, bounds.Center.Y, bounds.Center.Z, 1);
                    auto end = center +
                               XMVectorSet(bounds.ConeAxis.X, bounds.ConeAxis.Y, bounds.ConeAxis.Z, 0) * bounds.Radius;
                    if (project(XMVector4Transform(center, world), a) && project(XMVector4Transform(end, world), b))
                    {
                        draw->AddLine(a, b, IM_COL32(255, 255, 255, 220), 2);
                    }
                }
            }
            ImGui::Dummy(size);
        }
    }

    void EndFrame()
    {
        const auto& options = Data().Options;
        VirtualGeometryTraversal::EndFrame(Data().Active &&
                                           (options.MeshletBounds || options.ClusterBounds || options.ConeAxes));
        Data().DebugRecords.clear();
        if (!Data().Active ||
            (!options.DebugReadback && !options.MeshletBounds && !options.ClusterBounds && !options.ConeAxes))
        {
            Data().DebugRecords.clear();
            return;
        }
        vector<uint8_t> bytes;
        if (RenderCapture::ReadBuffer(Current().Counters.Resource(), Current().Counters.State, 64, bytes))
        {
            memcpy(Data().Debug.data(), bytes.data(), 64);
            uint32_t samples = (min)(Data().Debug[0], 4096u);
            if (samples && RenderCapture::ReadBuffer(Current().Candidates.Resource(), Current().Candidates.State,
                                                     uint64_t(samples) * 16, bytes))
            {
                Data().DebugRecords.resize(samples);
                memcpy(Data().DebugRecords.data(), bytes.data(), bytes.size());
            }
            else
            {
                Data().DebugRecords.clear();
            }
        }
    }

    const vector<array<uint32_t, 4>>& DebugRecords()
    {
        return Data().DebugRecords;
    }

    ID3D12Resource* VisibleBuffer()
    {
        return Current().Visible.Resource();
    }

    ID3D12Resource* StatisticsBuffer()
    {
        return Current().Counters.Resource();
    }

    NativeRoutingSample CaptureNativeRouting()
    {
        NativeRoutingSample result;
        auto fail = [&](const char* message) {
            result.Error = message;
            return result;
        };
        auto read = [](GpuSceneBuffer& source, uint64_t bytes, std::vector<uint8_t>& output) {
            return RenderCapture::ReadBuffer(source.Resource(), source.State, bytes, output);
        };
        auto word = [](const std::vector<uint8_t>& bytes, size_t offset) {
            uint32_t value;
            std::memcpy(&value, bytes.data() + offset, 4);
            return value;
        };
        std::vector<uint8_t> counters, records, success, fallback, legacyCounters, legacyRecords;
        if (!read(VirtualGeometryTraversal::CounterBuffer(), 256, counters))
        {
            return fail("Native counters unavailable");
        }
        result.SelectedClusters = word(counters, 4);
        result.LeafClusters = word(counters, 32);
        result.SuccessfulInstances = word(counters, 16);
        if (result.SelectedClusters > VirtualGeometryTraversal::VisibleBuffer().Capacity())
        {
            return fail("Native count exceeds capacity");
        }
        if (result.SelectedClusters &&
            !read(VirtualGeometryTraversal::VisibleBuffer(), uint64_t(result.SelectedClusters) * 16, records))
        {
            return fail("Native records unavailable");
        }
        std::unordered_set<uint64_t> selected;
        std::unordered_set<uint32_t> nativeInstances;
        const auto& assets = VirtualGeometryResources::AssetTable();
        const auto& metadata = VirtualGeometryResources::Metadata();
        std::vector<VisibleVirtualCluster> visible(result.SelectedClusters);
        for (uint32_t index = 0; index < result.SelectedClusters; ++index)
        {
            std::memcpy(&visible[index], records.data() + size_t(index) * 16, 16);
            const auto& record = visible[index];
            if (record.Flags >= assets.size())
            {
                return fail("Native record asset out of range");
            }
            const auto& asset = assets[record.Flags];
            if (record.ClusterIndex < asset.ClusterOffset ||
                uint64_t(record.ClusterIndex) >= uint64_t(asset.ClusterOffset) + asset.ClusterCount)
            {
                return fail("Native record cluster outside asset");
            }
            uint64_t key = (uint64_t(record.InstanceIndex) << 32) | record.ClusterIndex;
            if (!selected.insert(key).second)
            {
                return fail("Duplicate native cluster record");
            }
            nativeInstances.insert(record.InstanceIndex);
        }
        for (const auto& record : visible)
        {
            const auto& asset = assets[record.Flags];
            std::vector<uint32_t> queue{record.ClusterIndex};
            std::unordered_set<uint32_t> visited;
            for (size_t cursor = 0; cursor < queue.size(); ++cursor)
            {
                uint32_t group = metadata.Clusters[queue[cursor]].GroupIndex;
                if (group == UINT32_MAX)
                {
                    continue;
                }
                const auto& node = metadata.Groups[asset.GroupOffset + group];
                for (uint32_t parent = 0; parent < node.ParentCount; ++parent)
                {
                    uint32_t ancestor =
                        asset.ClusterOffset +
                        metadata.HierarchyIndices[asset.HierarchyIndexOffset + node.FirstParent + parent];
                    uint64_t key = (uint64_t(record.InstanceIndex) << 32) | ancestor;
                    if (selected.contains(key))
                    {
                        return fail("Native parent and descendant selected together");
                    }
                    if (visited.insert(ancestor).second)
                    {
                        queue.push_back(ancestor);
                    }
                }
            }
        }
        uint32_t capacity = Data().ObjectCapacity;
        if (!read(VirtualGeometryTraversal::SuccessBuffer(), uint64_t(capacity) * 4, success) ||
            !read(Current().Fallback, uint64_t(capacity) * 24, fallback))
        {
            return fail("Native fallback routing unavailable");
        }
        for (uint32_t object = 0; object < capacity; ++object)
        {
            if (word(success, size_t(object) * 4) && word(fallback, size_t(object) * 24 + 4))
            {
                return fail("Successful native object still has fallback draw indices");
            }
        }
        if (!read(Current().Counters, 64, legacyCounters))
        {
            return fail("Legacy counters unavailable");
        }
        uint32_t legacyCount = word(legacyCounters, 4);
        if (legacyCount > Current().Visible.Capacity())
        {
            return fail("Legacy count exceeds capacity");
        }
        if (legacyCount && !read(Current().Visible, uint64_t(legacyCount) * 8, legacyRecords))
        {
            return fail("Legacy records unavailable");
        }
        for (uint32_t index = 0; index < legacyCount; ++index)
        {
            if (nativeInstances.contains(word(legacyRecords, size_t(index) * 8)))
            {
                return fail("Native instance also emitted legacy meshlets");
            }
        }
        return result;
    }

    void Shutdown()
    {
        WriteGraphicsLog("Shutdown: release virtual geometry mesh nodes\n");
        VirtualGeometryMeshNodes::Shutdown();
        WriteGraphicsLog("Shutdown: release virtual geometry binning\n");
        VirtualGeometryBinning::Shutdown();
        WriteGraphicsLog("Shutdown: release virtual geometry traversal\n");
        VirtualGeometryTraversal::Shutdown();
        WriteGraphicsLog("Shutdown: release meshlets\n");
        MeshletManager::Shutdown();
        Data() = {};
    }
} // 名前空間 MeshShaderRenderer

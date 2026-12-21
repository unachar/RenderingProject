#pragma once
#include "rendertypes.h"
#include "../../shader/hlsl/ShadowTransmissionLayout.hlsli"
#include "graphicsqueuetimeline.h"

class RendererState
{
  public:
    static constexpr UINT g_kGBUFFER_COUNT = static_cast<UINT>(GBufferType::COUNT);
    static constexpr UINT g_kGEOMETRY_GBUFFER_COUNT = static_cast<UINT>(GBufferType::ATMOSPHERE);
    static constexpr uint32_t g_kFRAME_COUNT = 3;

    static constexpr UINT g_kMAX_SHADER_LIGHTS = 160;
    static constexpr UINT g_kLIGHT_TILE_SIZE = 16;
    static constexpr UINT g_kMAX_LIGHTS_PER_TILE = 8;

    static constexpr UINT g_kGEOMETRY_GBUFFER_BITS_PER_PIXEL = 192;
    static_assert(g_kGEOMETRY_GBUFFER_BITS_PER_PIXEL <= 256,
                  "Stage renderer GBuffer must stay within the 256-bit bandwidth budget");
    static constexpr UINT g_kMAX_LIGHT_GRID_WIDTH = 7680;
    static constexpr UINT g_kMAX_LIGHT_GRID_HEIGHT = 4320;
    static constexpr UINT g_kMAX_LIGHT_TILE_COUNT =
        ((g_kMAX_LIGHT_GRID_WIDTH + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE) *
        ((g_kMAX_LIGHT_GRID_HEIGHT + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE);

    static constexpr UINT g_kMAX_SHADOW_LIGHTS = 8;
    static constexpr UINT g_kFULL_DEPTH_READ_DSV_INDEX = g_kMAX_SHADOW_LIGHTS + 2;
    static constexpr UINT g_kLOW_DEPTH_READ_DSV_INDEX = g_kFULL_DEPTH_READ_DSV_INDEX + 1;
    static constexpr UINT g_kMAX_VIRTUAL_SHADOW_LEVELS = 4;

    static constexpr UINT g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION = 4;
    static constexpr UINT g_kMAX_SHADOW_PASSES = g_kMAX_VIRTUAL_SHADOW_LEVELS *
                                                     g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION *
                                                     g_kVIRTUAL_SHADOW_RESIDENT_PAGES_PER_DIMENSION +
                                                 g_kMAX_SHADOW_LIGHTS;

  protected:
    static ComPtr<ID3D12Device> m_Device;
    static ComPtr<ID3D12CommandQueue> m_CommandQueue;
    static ComPtr<IDXGISwapChain4> m_SwapChain;
    static ComPtr<ID3D12DescriptorHeap> m_RtvHeap;
    static ComPtr<ID3D12Resource> m_RenderTargets[g_kFRAME_COUNT];
    static ComPtr<ID3D12CommandAllocator> m_CommandAllocator[g_kFRAME_COUNT];
    static ComPtr<ID3D12GraphicsCommandList> m_CommandList;
    static ComPtr<IDXGIFactory4> m_Factory;
    static GraphicsQueueTimeline m_QueueTimeline;
    static ComPtr<ID3D12RootSignature> m_RootSignature;
    static ComPtr<ID3D12PipelineState> m_PipelineState;
    static unordered_map<string, ComPtr<ID3D12PipelineState>> m_PsoCache;
    static ComPtr<ID3D12DescriptorHeap> m_CbvHeap;
    static ComPtr<ID3D12Resource> m_ConstantBuffer;
    static UINT8* m_pCbvDataBegin;
    static HANDLE m_FrameLatencyWaitableObject;

    static CD3DX12_VIEWPORT m_Viewport; 
    static CD3DX12_VIEWPORT m_FullViewport;
    static CD3DX12_RECT m_FullScissorRect;
    static CD3DX12_RECT m_ScissorRect;
    static UINT64 m_FenceValues[g_kFRAME_COUNT];
    static UINT m_FrameIndex;
    static UINT m_Width;
    static UINT m_Height;
    static UINT m_OutputWidth;
    static UINT m_OutputHeight;
    static UINT m_SceneWidth;
    static UINT m_SceneHeight;
    static float m_ResolutionScale;
    static float m_PendingResolutionScale;
    static bool m_HasPendingResolutionScale;
    static HWND m_Hwnd;
    static UINT m_CbvIncrementSize;

    static ComPtr<ID3D12RootSignature> m_ModelRootSignature;
    static ComPtr<ID3D12PipelineState> m_ModelPipelineState;
    static ComPtr<ID3D12Resource> m_DepthStencilBuffer;
    static ComPtr<ID3D12Resource> m_LowResDepthBuffer;
    static ComPtr<ID3D12DescriptorHeap> m_DsvHeap;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_LowResDsvHandle;
    static bool m_UseLowResDepth;
    static ComPtr<ID3D12Resource> m_ShadowDepthBuffer;
    static ComPtr<ID3D12PipelineState> m_ShadowMapPso;
    static ComPtr<ID3D12Resource> m_ShadowConstantBuffer;
    static void* m_pShadowCbvDataBegin;
    static CD3DX12_VIEWPORT m_ShadowViewport;
    static CD3DX12_RECT m_ShadowScissorRect;

    static ComPtr<ID3D12Resource> m_SceneRenderTarget;
    static ComPtr<ID3D12Resource> m_PostProcessRenderTarget;
    static ComPtr<ID3D12Resource> m_PreUpscaleAaRenderTarget;
    static ComPtr<ID3D12Resource> m_PreUpscaleAaHistory;
    static ComPtr<ID3D12Resource> m_EditorSceneRenderTarget;
    static ComPtr<ID3D12Resource> m_TransparentSceneCopy;
    static ComPtr<ID3D12DescriptorHeap> m_SceneRtvHeap;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_SceneRtvHandle;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_PostProcessRtvHandle;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_PreUpscaleAaRtvHandle;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_EditorSceneRtvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_SceneSrvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_PostProcessSrvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_PreUpscaleAaSrvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_PreUpscaleAaHistorySrvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_EditorSceneSrvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_EditorSceneUavHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_TransparentSceneSrvHandle;
    static ComPtr<ID3D12Resource> m_GBufferTargets[g_kGBUFFER_COUNT];
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_GBufferRtvHandles[g_kGBUFFER_COUNT];
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_GBufferSrvHandles[g_kGBUFFER_COUNT];
    static int m_EnvironmentTextureSrvIndex;
    static int m_MonitorTextureSrvIndex;
    static ComPtr<ID3D12RootSignature> m_PostProcessRootSignature;
    static ComPtr<ID3D12RootSignature> m_UpscaleRootSignature;
    static unordered_map<PostProcessType, ComPtr<ID3D12PipelineState>> m_PostProcessPsoMap;
    static ComPtr<ID3D12PipelineState> m_BloomExtractPso;
    static ComPtr<ID3D12PipelineState> m_DeferredLightingPso;
    static ComPtr<ID3D12PipelineState> m_DeferredLightingRasterPso;
    static ComPtr<ID3D12PipelineState> m_AtmospherePso;
    static ComPtr<ID3D12PipelineState> m_UpscaleBilateralPso;
    static ComPtr<ID3D12PipelineState> m_UpscaleDepthPso;
    static ComPtr<ID3D12PipelineState> m_VelocityPso;
    static ComPtr<ID3D12PipelineState> m_VelocityGeometryPso;
    static ComPtr<ID3D12Resource> m_PostProcessConstantBuffer;
    static ComPtr<ID3D12Resource> m_LightConstantBuffer;
    static ComPtr<ID3D12Resource> m_PBRConstantBuffer;
    static UINT8* m_pPostProcessCbvDataBegin;
    static void* m_pLightCbvDataBegin;
    static void* m_pPBRCbvDataBegin;
    static UINT m_PBRSlotCapacity; // m_PBRConstantBuffer の 1 フレームあたりのスロット数
    static RenderMode m_RenderMode;
    static RenderMode m_PendingRenderMode;
    static bool m_HasPendingRenderMode;
    static bool m_IsDeferredGeometryPass;
    static bool m_IsSceneColorForwardPass;
    static D3D12_RESOURCE_STATES m_DepthStencilState;

    static ComPtr<ID3D12RootSignature> m_SkinningRootSignature;
    static ComPtr<ID3D12PipelineState> m_SkinningPso;
    static DXGI_FORMAT m_SceneColorFormat;
    static DXGI_FORMAT m_BackBufferFormat;
    static bool m_AllowTearing;
    static bool m_HasPendingHdr;
    static bool m_PendingHdr;

  public:
    static AntiAliasingMode m_AntiAliasingMode;
    static XMFLOAT4X4 m_PrevViewMatrix;
    static XMFLOAT4X4 m_PrevProjMatrix;
    static UINT m_TaaFrameIndex;
    static ComPtr<ID3D12RootSignature> m_AaRootSignature;
    static ComPtr<ID3D12PipelineState> m_FxaaPso;
    static ComPtr<ID3D12PipelineState> m_TaaBlendPso;

    static ComPtr<ID3D12Resource> m_AaRenderTarget;
    static CD3DX12_CPU_DESCRIPTOR_HANDLE m_AaRtvHandle;
    static CD3DX12_GPU_DESCRIPTOR_HANDLE m_AaSrvHandle;

    static constexpr float m_kSceneClearColor[4] = {0.1f, 0.2f, 0.4f, 1.0f};
    static constexpr DXGI_FORMAT m_kDeferredRtvFormats[g_kGBUFFER_COUNT] = {

        DXGI_FORMAT_R8G8B8A8_UNORM,     DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_UINT,
        DXGI_FORMAT_R16G16B16A16_FLOAT};

  public:
    static constexpr uint32_t g_kSCREEN_WIDTH = 800;
    static constexpr uint32_t g_kSCREEN_HEIGHT = 600;
    static constexpr float g_kNEAR_CLIP = 0.1f;
    static constexpr float g_kFAR_CLIP = 100.0f;
    static constexpr float g_kDEFAULT_RESOLUTION_SCALE = 0.5f;

    static constexpr UINT g_kCB_ALIGNED_SIZE = (sizeof(ConstantBuffer3D) + 255) & ~255;
    static constexpr UINT g_kPP_CB_ALIGNED_SIZE = (sizeof(float) * (56 + 44) + 255) & ~255;
    static constexpr UINT g_kPP_CB_SLOTS_PER_FRAME = 32;

    static UINT GetPostProcessFrameOffset()
    {
        return m_FrameIndex * g_kPP_CB_SLOTS_PER_FRAME * g_kPP_CB_ALIGNED_SIZE;
    }

    static constexpr UINT g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES = 16;
    static constexpr UINT g_kMAX_DISTANCE_FIELD_SHADOW_OBJECTS = 16;
    static constexpr UINT g_kLIGHT_CB_FLOAT4_COUNT = 10 + g_kMAX_SHADER_LIGHTS * 10 + g_kMAX_VIRTUAL_SHADOW_LEVELS * 6 +
                                                     16 + 3 + g_kMAX_DISTANCE_FIELD_SHADOW_OBJECTS * 2 + 1 +
                                                     g_kMAX_LOCAL_HEIGHT_FOG_VOLUMES * 3 + 1 + 2 + g_kMAX_SHADER_LIGHTS +
                                                     10 + 8 * 2 + 1 + 5 + 1; // LiveToonStyle, probes, texture Mip bias, fog, solar irradiance
    static constexpr UINT g_kLIGHT_CB_ALIGNED_SIZE = (sizeof(float) * 4 * g_kLIGHT_CB_FLOAT4_COUNT + 255) & ~255;
    static constexpr UINT g_kPBR_CB_ALIGNED_SIZE = (sizeof(float) * 784 + 511) & ~511;
    // スロット 0 はディファード照明のマテリアル、エンティティごとにスロット entity + 1 を使う。
    // バッファは 1 フレームあたり g_kPBR_CB_INITIAL_SLOT_COUNT スロットで作り、必要に応じて g_kPBR_CB_SLOT_COUNT まで広げる。
    // 小さいシーンで最大エンティティ数ぶん（アップロードヒープ約 168 MiB）を確保し続けないため。
    static constexpr UINT g_kPBR_CB_SLOT_COUNT = g_kMAX_ENTITIES + 1;
    static constexpr UINT g_kPBR_CB_INITIAL_SLOT_COUNT = 256;
    static constexpr UINT g_kSHADOW_CB_ALIGNED_SIZE = (sizeof(XMMATRIX) + sizeof(float) * 8 + 255) & ~255;
    static constexpr UINT g_kSHADOW_CB_SLOT_COUNT = g_kFRAME_COUNT * g_kMAX_SHADOW_PASSES;

    static constexpr UINT g_kSHADOW_MAP_SIZE = 2048;
    inline static UINT m_ShadowMapSize = g_kSHADOW_MAP_SIZE;

    static UINT GetShadowMapSize()
    {
        return m_ShadowMapSize;
    }

    static constexpr UINT g_kSHADOW_MAP_SIZE_SMALL = 1024;
    static constexpr UINT g_kVIRTUAL_SHADOW_PAGE_SIZE = 128;
    static constexpr UINT g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION = g_kSHADOW_MAP_SIZE / g_kVIRTUAL_SHADOW_PAGE_SIZE;
    static_assert((g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION & (g_kVIRTUAL_SHADOW_PAGES_PER_DIMENSION - 1)) == 0,
                  "VSM ring addressing requires a power-of-two physical page grid");
    // 速度パスと輪郭線パスは、各エンティティに個別のコピーを必要とする場合がある。
    // メインパスのアップロードは、描画を記録した後に上書きしてはならない。
    static constexpr UINT g_kTRANSIENT_CB_SLOT_COUNT = g_kMAX_ENTITIES * 2 + 2048;
    static constexpr UINT g_kTRANSIENT_CB_START_INDEX = g_kMAX_ENTITIES;
    static constexpr UINT g_kCBV_PER_FRAME_COUNT = g_kMAX_ENTITIES + g_kTRANSIENT_CB_SLOT_COUNT;
    static constexpr UINT g_kCBV_COUNT = g_kCBV_PER_FRAME_COUNT * g_kFRAME_COUNT;
    static constexpr uint32_t g_kMAX_SRVS = 512;
    static constexpr UINT g_kTEXTURE_SRV_START_INDEX = g_kCBV_COUNT;
    static constexpr UINT g_kSCENE_SRV_INDEX = g_kTEXTURE_SRV_START_INDEX + g_kMAX_SRVS;
    static constexpr UINT g_kEDITOR_SCENE_SRV_INDEX = g_kSCENE_SRV_INDEX + 1;
    static constexpr UINT g_kGBUFFER_SRV_START_INDEX = g_kEDITOR_SCENE_SRV_INDEX + 1;
    static constexpr UINT g_kIMGUI_SRV_INDEX = g_kGBUFFER_SRV_START_INDEX + g_kGBUFFER_COUNT;
    static constexpr UINT g_kSHADOW_SRV_INDEX = g_kIMGUI_SRV_INDEX + 1;
    static constexpr UINT g_kAA_SRV_INDEX = g_kSHADOW_SRV_INDEX + 1;
    static constexpr UINT g_kAA_HISTORY_SRV_INDEX = g_kAA_SRV_INDEX + 1;
    static constexpr UINT g_kTRANSPARENT_SCENE_SRV_INDEX = g_kAA_HISTORY_SRV_INDEX + 1;
    static constexpr UINT g_kVELOCITY_CALCULATION_SRV_INDEX = g_kTRANSPARENT_SCENE_SRV_INDEX + 1;
    static constexpr UINT g_kDEPTH_SRV_INDEX = g_kVELOCITY_CALCULATION_SRV_INDEX + 1;
    static constexpr UINT g_kPOST_PROCESS_SRV_INDEX = g_kDEPTH_SRV_INDEX + 1;
    static constexpr UINT g_kPRE_UPSCALE_AA_SRV_INDEX = g_kPOST_PROCESS_SRV_INDEX + 1;
    static constexpr UINT g_kPRE_UPSCALE_AA_HISTORY_SRV_INDEX = g_kPRE_UPSCALE_AA_SRV_INDEX + 1;
    static constexpr UINT g_kEDITOR_SCENE_UAV_INDEX = g_kPRE_UPSCALE_AA_HISTORY_SRV_INDEX + 1;
    static constexpr UINT g_kFSR_SCRATCH_SRV_INDEX = g_kEDITOR_SCENE_UAV_INDEX + 1;
    static constexpr UINT g_kFSR_SCRATCH_UAV_INDEX = g_kFSR_SCRATCH_SRV_INDEX + 1;
    static constexpr UINT g_kNIS_COEF_SCALE_SRV_INDEX = g_kFSR_SCRATCH_UAV_INDEX + 1;
    static constexpr UINT g_kNIS_COEF_USM_SRV_INDEX = g_kNIS_COEF_SCALE_SRV_INDEX + 1;
    static constexpr UINT g_kGBUFFER_UAV_START_INDEX = g_kNIS_COEF_USM_SRV_INDEX + 1;
    static constexpr UINT g_kSSAO_SRV_INDEX = g_kGBUFFER_UAV_START_INDEX + g_kGEOMETRY_GBUFFER_COUNT;
    static constexpr UINT g_kSSGI_SRV_INDEX = g_kSSAO_SRV_INDEX + 1;
    static constexpr UINT g_kSS_HISTORY_SRV_INDEX = g_kSSGI_SRV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_DEPTH_SRV_INDEX = g_kSS_HISTORY_SRV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_NORMAL_SRV_INDEX = g_kSS_DEINTERLEAVED_DEPTH_SRV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_LIGHT_SRV_INDEX = g_kSS_DEINTERLEAVED_NORMAL_SRV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_GI_SRV_INDEX = g_kSS_DEINTERLEAVED_LIGHT_SRV_INDEX + 1;
    static constexpr UINT g_kSS_RAY_ORDER_SRV_INDEX = g_kSS_DEINTERLEAVED_GI_SRV_INDEX + 1;
    static constexpr UINT g_kSSAO_UAV_INDEX = g_kSS_RAY_ORDER_SRV_INDEX + 1;
    static constexpr UINT g_kSSGI_UAV_INDEX = g_kSSAO_UAV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_DEPTH_UAV_INDEX = g_kSSGI_UAV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_NORMAL_UAV_INDEX = g_kSS_DEINTERLEAVED_DEPTH_UAV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX = g_kSS_DEINTERLEAVED_NORMAL_UAV_INDEX + 1;
    static constexpr UINT g_kSS_DEINTERLEAVED_GI_UAV_INDEX = g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX + 1;
    static constexpr UINT g_kSS_RAY_ORDER_UAV_INDEX = g_kSS_DEINTERLEAVED_GI_UAV_INDEX + 1;
    static constexpr UINT g_kLOW_RES_DEPTH_SRV_INDEX = g_kSS_RAY_ORDER_UAV_INDEX + 1;
    static constexpr UINT g_kHIZ_SRV_START_INDEX = g_kLOW_RES_DEPTH_SRV_INDEX + 1;
    static constexpr UINT g_kHIZ_MAX_MIPS = 16;
    static constexpr UINT g_kHIZ_UAV_START_INDEX = g_kHIZ_SRV_START_INDEX + 2;
    static constexpr UINT g_kHIZ_MIP_SRV_START_INDEX = g_kHIZ_UAV_START_INDEX + 2 * g_kHIZ_MAX_MIPS;
    static constexpr UINT g_kRAY_SHADOW_SRV_START_INDEX =
        g_kHIZ_MIP_SRV_START_INDEX + 2 * g_kHIZ_MAX_MIPS;

    static constexpr UINT g_kMATERIAL_PREVIEW_SRV_INDEX = g_kDEPTH_SRV_INDEX + 256;
    static constexpr UINT g_kTRANSMITTANCE_SHADOW_LAYERS = 4;
    static constexpr UINT g_kTRANSMITTANCE_SHADOW_SIZE = RP_SHADOW_TRANSMISSION_EXTENT;
    static constexpr UINT g_kTRANSMITTANCE_SHADOW_SRV_START = g_kMATERIAL_PREVIEW_SRV_INDEX + 2;
    // フレームごとのガラステーブル：メッシュ情報、生の頂点、生のインデックス、ベーステクスチャ。
    static constexpr UINT g_kGLASS_MAX_MESHES = 16384;
    static constexpr UINT g_kGLASS_FRAME_DESCRIPTORS = 1 + 3 * g_kGLASS_MAX_MESHES;
    static constexpr UINT g_kGLASS_DESCRIPTOR_START =
        g_kTRANSMITTANCE_SHADOW_SRV_START + 3 + g_kTRANSMITTANCE_SHADOW_LAYERS * g_kMAX_SHADOW_LIGHTS;
    static constexpr UINT g_kENGINE_DESCRIPTOR_END =
        g_kGLASS_DESCRIPTOR_START + g_kFRAME_COUNT * g_kGLASS_FRAME_DESCRIPTORS - 1 + 4;
    static constexpr UINT g_kNOISE_CACHE_DESCRIPTOR_START = g_kENGINE_DESCRIPTOR_END - 3;
    // 既存エンジンヒープの DXR/NRD/反射バインドの後に予約する。
    static constexpr UINT g_kCLOUD_DESCRIPTOR_START = g_kHIZ_MIP_SRV_START_INDEX + 2 * g_kHIZ_MAX_MIPS + 48;
    static_assert(g_kCLOUD_DESCRIPTOR_START + 4 + 3 * g_kFRAME_COUNT <= g_kENGINE_DESCRIPTOR_END);
    // 大気 LUT：フレームスロットごとの（空の散乱、透過率、遠景のかすみ）と1組の null の組。
    static constexpr UINT g_kATMOSPHERE_LUT_DESCRIPTOR_START = g_kCLOUD_DESCRIPTOR_START + 16;
    static constexpr UINT g_kATMOSPHERE_LUT_DESCRIPTOR_COUNT = 3 * g_kFRAME_COUNT + 3;
    // 同じグラフィックスキューで毎フレーム生成し、雲・大気・地表で共有する光学的厚さ。
    static constexpr UINT g_kCLOUD_SUN_SRV = g_kATMOSPHERE_LUT_DESCRIPTOR_START + g_kATMOSPHERE_LUT_DESCRIPTOR_COUNT;
    static constexpr UINT g_kCLOUD_SUN_UAV = g_kCLOUD_SUN_SRV + 1;
    // Independent cloud ambient LUT. The existing three-descriptor sky tables keep their layout.
    static constexpr UINT g_kCLOUD_SKY_AMBIENT_SRV = g_kCLOUD_SUN_UAV + 1;
    static constexpr UINT g_kCLOUD_SKY_AMBIENT_NULL_SRV = g_kCLOUD_SKY_AMBIENT_SRV + 1;
    static_assert(g_kCLOUD_DESCRIPTOR_START + 4 + 3 * g_kFRAME_COUNT <= g_kATMOSPHERE_LUT_DESCRIPTOR_START);
    static_assert(g_kATMOSPHERE_LUT_DESCRIPTOR_START + g_kATMOSPHERE_LUT_DESCRIPTOR_COUNT <=
                      g_kMATERIAL_PREVIEW_SRV_INDEX,
                  "Atmosphere LUT descriptors overlap the material preview range");
    // 描画品質のリソース：DFG LUT、LTC テーブル、OIT 蓄積値・透過残率、ブルーム。
    static constexpr UINT g_kQUALITY_DESCRIPTOR_START =
        g_kATMOSPHERE_LUT_DESCRIPTOR_START + g_kATMOSPHERE_LUT_DESCRIPTOR_COUNT + 8;
    static constexpr UINT g_kQUALITY_DESCRIPTOR_COUNT = 16;
    static_assert(g_kCLOUD_SKY_AMBIENT_NULL_SRV < g_kQUALITY_DESCRIPTOR_START);
    static_assert(g_kQUALITY_DESCRIPTOR_START + g_kQUALITY_DESCRIPTOR_COUNT <= g_kMATERIAL_PREVIEW_SRV_INDEX,
                  "Render quality descriptors overlap the material preview range");
    // Keep auxiliary Hi-Z views after the existing DXR/DLSS, cloud, atmosphere and quality ranges.
    static constexpr UINT g_kHIZ_SOURCE_SRV_INDEX = g_kQUALITY_DESCRIPTOR_START + g_kQUALITY_DESCRIPTOR_COUNT;
    static constexpr UINT g_kHIZ_DEBUG_SRV_INDEX = g_kHIZ_SOURCE_SRV_INDEX + 1;
    static constexpr UINT g_kHIZ_DEBUG_UAV_INDEX = g_kHIZ_SOURCE_SRV_INDEX + 2;
    static_assert(g_kHIZ_DEBUG_UAV_INDEX < g_kRAY_SHADOW_SRV_START_INDEX ||
                      g_kHIZ_SOURCE_SRV_INDEX >= g_kRAY_SHADOW_SRV_START_INDEX + g_kFRAME_COUNT,
                  "Hi-Z auxiliary descriptors overlap ray shadow SRVs");
    static_assert(g_kHIZ_DEBUG_UAV_INDEX < g_kMATERIAL_PREVIEW_SRV_INDEX,
                  "Hi-Z auxiliary descriptors overlap the material preview range");
    static_assert(g_kHIZ_DEBUG_UAV_INDEX <= g_kENGINE_DESCRIPTOR_END,
                  "The Hi-Z descriptor range exceeds the engine-owned descriptor range.");
    // 表示解像度のマテリアル再評価（GPUDrivenRenderer::ResolveDisplayMaterialDetail）：
    // フレームスロットごとに UAV 表（出力、内部の基本色、内部の発光、TSR 履歴、内部の深度、前フレームの TSR 履歴）と、
    // 表示解像度の三角形 ID、TSR 入力、TSR 細部履歴の SRV を 1 組。
    static constexpr UINT g_kDISPLAY_DETAIL_UAVS_PER_FRAME = g_kGEOMETRY_GBUFFER_COUNT;
    static constexpr UINT g_kDISPLAY_DETAIL_ID_SRV_OFFSET = g_kDISPLAY_DETAIL_UAVS_PER_FRAME;
    static constexpr UINT g_kDISPLAY_DETAIL_INPUT_SRV_OFFSET = g_kDISPLAY_DETAIL_ID_SRV_OFFSET + 1;
    static constexpr UINT g_kDISPLAY_DETAIL_HISTORY_SRV_OFFSET = g_kDISPLAY_DETAIL_INPUT_SRV_OFFSET + 1;
    static constexpr UINT g_kDISPLAY_DETAIL_NORMAL_SRV_OFFSET = g_kDISPLAY_DETAIL_HISTORY_SRV_OFFSET + 1;
    static constexpr UINT g_kDISPLAY_DETAIL_MATERIAL_SRV_OFFSET = g_kDISPLAY_DETAIL_NORMAL_SRV_OFFSET + 1;
    // SM 6.10 UAVs of Depth: 表示解像度の深度マスクバッファへの直接書き込み UAV
    static constexpr UINT g_kDISPLAY_DETAIL_DEPTH_UAV_OFFSET = g_kDISPLAY_DETAIL_MATERIAL_SRV_OFFSET + 1;
    static constexpr UINT g_kDISPLAY_DETAIL_DESCRIPTORS_PER_FRAME = g_kDISPLAY_DETAIL_DEPTH_UAV_OFFSET + 1;
    static constexpr UINT g_kDISPLAY_DETAIL_DESCRIPTOR_START = g_kHIZ_DEBUG_UAV_INDEX + 1;
    static_assert(g_kDISPLAY_DETAIL_DESCRIPTOR_START + g_kFRAME_COUNT * g_kDISPLAY_DETAIL_DESCRIPTORS_PER_FRAME <=
                      g_kMATERIAL_PREVIEW_SRV_INDEX,
                  "Display material detail descriptors overlap the material preview range");
    static constexpr UINT g_kMAX_DYNAMIC_VERTICES = 65536;
    static constexpr UINT g_kTHUMBNAIL_DESCRIPTOR_START = g_kENGINE_DESCRIPTOR_END + 1;
    static constexpr UINT g_kTHUMBNAIL_DESCRIPTOR_COUNT = 512;
    // インポスターのアトラス SRV とベイク用の一時ディスクリプタ。ヒープ末尾の VirtualGeometry
    // ページ（16384）の直前に置く。
    static constexpr UINT g_kIMPOSTOR_DESCRIPTOR_COUNT = 1024;

    static DXGI_FORMAT GetSceneColorFormat()
    {
        return m_SceneColorFormat;
    }

    static DXGI_FORMAT GetBackBufferFormat()
    {
        return m_BackBufferFormat;
    }

    static DXGI_FORMAT GetForwardRtvFormat()
    {
        if ((m_RenderMode == RenderMode::DEFERRED && !m_IsDeferredGeometryPass && !m_IsSceneColorForwardPass))
        {
            return m_BackBufferFormat;
        }
        return m_SceneColorFormat;
    }

    static bool IsHdrEnabled()
    {
        return m_SceneColorFormat == DXGI_FORMAT_R16G16B16A16_FLOAT;
    }

    static DXGI_FORMAT GetGBufferFormat(GBufferType type)
    {
        return m_kDeferredRtvFormats[static_cast<UINT>(type)];
    }

  public:
    static ComPtr<ID3D12Resource> m_DynamicVertexBuffer;
    static D3D12_VERTEX_BUFFER_VIEW m_DynamicVertexBufferView;
    static struct Vertex* m_pDynamicVertexDataBegin;
    static UINT m_DynamicVertexOffset;
    static UINT m_TransientCbSlot;
};






#pragma once

#include "pch.h"
#include "nrddenoiser.h"

class Raytracing
{
  public:
    enum class Mode
    {
        ReflectionsOnly,
        Full
    };
    enum class DenoiserType
    {
        Nrd,
        Optix
    };

    struct Settings
    {
        Mode RenderMode = Mode::ReflectionsOnly;
        bool Enabled = true;
        bool Shadows = true;
        bool AmbientOcclusion = true;
        bool Reflections = true;
        bool Denoise = true;
        bool NeuralRaySampling = false;
        bool NeuralGiVisibility = false;
        bool StableNrdProfile = true;
        bool StableSampling = true;
        DenoiserType RadianceDenoiser = DenoiserType::Nrd;
        int Samples = 2;
        float ShadowDistance = 15000.0f;
        float AmbientRadius = 1.5f;
        float NormalBias = 0.015f;
        float SunAngularRadius = 0.00465f;
        // BLAS: 静的 BLAS をビルド後に圧縮（コンパクション）し、VRAM を削減する。
        bool CompactStaticBlas = true;
        bool MegaGeometry = false;
        // BLAS: 変形 BLAS は通常リフィット（更新）し、この回数ごとにフルビルドで BVH 品質を回復する。0 で無効。
        int DeformingBlasRebuildInterval = 32;
        // 1 フレームあたりの変形 BLAS フルビルド数の上限（スパイク分散）。
        int DeformingBlasRebuildsPerFrame = 2;
        // BLAS 入力頂点を R16G16B16A16_SNORM へ量子化する（バウンディングボックス正規化 + Transform3x4 で復元）。
        bool QuantizeBlasVertices = true;
        // 量子化誤差（ワールド空間）の許容上限。これを超えるメッシュは 32bit 頂点のまま構築する。
        float BlasQuantizationMaxError = 0.0005f;
    };

    struct BlasStatistics
    {
        UINT BottomLevels = 0;
        UINT Compacted = 0;
        UINT Quantized = 0;
        UINT RefitsThisFrame = 0;
        UINT RebuildsThisFrame = 0;
        UINT ClusteredBottomLevels = 0;
        UINT64 ResultBytes = 0;
        UINT64 CompactionSavedBytes = 0;
    };

    static bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT increment);
    static void Shutdown();
    static void ReleaseInactiveResources();
    static void Execute(ID3D12GraphicsCommandList* commandList, ID3D12Resource* depth, ID3D12Resource* normal,
                        D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, D3D12_GPU_DESCRIPTOR_HANDLE normalSrv, UINT frameIndex);
    static bool IsAvailable();
    static bool IsMegaGeometrySupported();
    // RT 反射を実行するか（レイトレーシング ON かつ 反射 ON）
    static bool ReflectionsRequested();
    // DXR GI（Realtime / Lumen / SHaRC）は「レイトレーシング」の ON/OFF に関係なく動かす。
    // 以前は RT を OFF にしていると GI モードを選んでも何も起きなかった。
    static bool RadianceRequested();
    static bool UsesRaytracedShadows();
    static bool NeedsRasterShadowMaps();
    // Masked（アルファテスト）/ 半透明（透過率）のキャスターも DXR の影レイで評価するか。
    // 有効なら、これらはシャドウマップ / VSM の補助マップに描かず、影レイが UV・テクスチャ・光学定数から評価する
    // （ディファード描画のみ。フォワード描画ではこれまでどおり補助マップを使う）。
    static bool UsesMaterialRayShadows();
    // ディファードライティング用：マテリアル対応の影レイが読む表（メッシュ情報 / 頂点 / インデックス / テクスチャ）を
    // ポストプロセスのルートシグネチャ（rootIndex）へバインドする。BeginGlassRead〜EndGlassRead の間で使う。
    static void BindShadowMaterials(ID3D12GraphicsCommandList* commandList, UINT rootIndex);
    static bool UsesRaytracedAmbientOcclusion();
    static bool IsActive();
    static const char* GetStatus();
    static Settings& GetSettings();
    static bool NeuralRaySamplingEnabled();
    static bool NeuralGiVisibilityEnabled();
    static D3D12_GPU_DESCRIPTOR_HANDLE GetResultSrv();
    static ID3D12Resource* GetResultResource();
    static XMFLOAT4 GetSunDirection();
    static UINT GetInstanceCount();
    static BlasStatistics GetBlasStatistics();
    static UINT GetDenoiserDispatchCount();
    static UINT GetAmbientDenoiserDispatchCount();
    static bool AreReflectionsActive();
    static bool IsGiActive();
    static D3D12_GPU_DESCRIPTOR_HANDLE GetGiSrv();
    static D3D12_GPU_DESCRIPTOR_HANDLE GetReflectionSrv();
    static D3D12_GPU_VIRTUAL_ADDRESS GetLightingConstantsAddress(UINT frameIndex);
    // このフレームの Execute() が構築した TLAS（レイトレーシング未実行時は0）。
    static D3D12_GPU_VIRTUAL_ADDRESS GetSceneAddress();
    // NRD の共有ガイド（Motion / NormalRoughness / ViewZ。NON_PIXEL_SHADER_RESOURCE）とカメラ情報。
    // serial は最後にガイドを書いた Execute の番号（同じフレームのものかを呼び出し側で判定する）
    static bool GetNrdGuides(ID3D12Resource* guides[3], NrdFrame& frame, uint64_t& serial);
    static void BeginLightList();
    static void SetLightShadowFlag(UINT index, bool castShadow);
    static void BindGlass(ID3D12GraphicsCommandList* commandList);
    static void BeginGlassRead(ID3D12GraphicsCommandList* commandList);
    static bool IsReadingSkinnedVerticesForGlass(ID3D12Resource* resource);
    static bool BeginDeferredShadowRead(ID3D12GraphicsCommandList* commandList);
    static void EndGlassRead(ID3D12GraphicsCommandList* commandList);
    static void BindLighting(ID3D12GraphicsCommandList* commandList, UINT sceneRootIndex, UINT constantsRootIndex);
};

#pragma once
#include "cloudsettings.h"
#include "pch.h"

// 描画側のカメラ・ライトバッファと記述子ヒープを使い、シーン状態は所有しない。
class CloudRenderer
{
  public:
    // CloudParameters (b9) の 256 バイト境界に揃えたサイズ。フォグ側の無効時バッファと共有する。
    static constexpr UINT kParameterStride = 512;
    static constexpr UINT kRtvCount = 3 * 3; // フレームごとに散乱・透過率、距離、時間方向の蓄積
    static bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* engineHeap, UINT increment);
    static void Shutdown();
    // リサイズ時に、描画側が実行中の全フレームを待ち終わってから呼ぶ。
    static void Resize(D3D12_CPU_DESCRIPTOR_HANDLE rtvStart, UINT rtvIncrement);
    // 遅延ライティングの前に毎フレーム1回準備し、Render は同じ密度・風の状態を再利用する。
    static void PrepareLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex, UINT width, UINT height,
                                float deltaTime);
    static void BindLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex);
    static void BindForwardLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex);
    // フォグ固有のヒープへノイズ SRV をコピーし、同じフレームの雲定数を返す。
    static D3D12_GPU_VIRTUAL_ADDRESS CopyFogResources(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE destination,
                                                      UINT frameIndex);
    static void Render(ID3D12GraphicsCommandList* commands, UINT frameIndex, UINT width, UINT height,
                       D3D12_GPU_DESCRIPTOR_HANDLE depth, D3D12_GPU_DESCRIPTOR_HANDLE material,
                       D3D12_GPU_VIRTUAL_ADDRESS cameraConstants, D3D12_GPU_VIRTUAL_ADDRESS lightConstants,
                       D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv, DXGI_FORMAT sceneFormat);
    static CloudSettings& GetSettings();
    static void GenerateNoise(uint32_t seed);
    // 生成したベース形状ノイズをユーザーボリュームに置き換える（基準サイズへ再サンプリングし、端は反復）。
    // シードが変わっても ClearCustomBaseNoise まで有効なままにする。
    static void SetCustomBaseNoise(const std::vector<float>& density, int extent, const std::string& label);
    static void ClearCustomBaseNoise();
    static bool HasCustomBaseNoise();
    static void DrawDebugUI();
    static bool IsAvailable();
    // エディターの有効フラグに加え、シーンの雲解像モデルによる有効化も反映する。
    static bool IsActive();
    static ID3D12Resource* GetCloudResource(UINT frameIndex);
    // このフレームの Render で描いた雲（RGB = 散乱、A = 視線方向の透過率、状態は PIXEL_SHADER_RESOURCE）。
    // 描いていなければ nullptr。太陽・月のレンズフレアの遮蔽判定に使う。
    static ID3D12Resource* GetRenderedCloudResource(UINT frameIndex);
    static ID3D12Resource* GetRenderedCloudDepth(UINT frameIndex);
    static ID3D12Resource* GetSunOpticalDepth();
    static ID3D12Resource* GetBaseNoiseResource();
    // 反射用の雲パノラマ（CloudPanorama.hlsli の八面体マップ）の SRV を destination に作る。
    // 直近の Render で更新できていなければ null SRV（反射は空だけ）。状態は常に
    // PIXEL_SHADER_RESOURCE | NON_PIXEL_SHADER_RESOURCE。次フレームの RT 反射が、雲の Render より前に読む。
    static void WriteReflectionPanoramaSrv(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE destination);
    // 反射のパノラマ参照の視差補正に使う雲の代表高度（ワールド）。雲が無効なら false
    static bool GetReflectionCloudHeight(float& height);
    // Current effective procedural cloud base, in scene world coordinates.
    static bool TryGetWeatherCloudBase(float& height);
    static UINT GetNoiseGenerationCount();
};

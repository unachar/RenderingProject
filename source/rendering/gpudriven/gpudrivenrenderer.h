#pragma once
#include <d3d12.h>
#include <cstdint>
#include <vector>
#include "rendergraph.h"

struct StaticMeshData;
class RenderGraph;

namespace Meshlets
{
    struct Asset;
}

class GPUDrivenRenderer
{
  public:
    struct OverflowStatistics
    {
        uint64_t VisibleInstanceOverflow = 0, InvalidIndirectCommands = 0;
        uint32_t VisibleInstances = 0;
        bool HasSample = false;
    };

    static const OverflowStatistics& GetOverflowStatistics();
    static void RegisterGeometry(uint32_t meshID, const StaticMeshData& mesh);
    static void RegisterPrimitiveGeometry(uint32_t meshID, const StaticMeshData& mesh, uint32_t lod = 0,
                                          uint32_t baseMeshID = UINT32_MAX);
    static void ReleasePrimitiveGeometry(uint32_t meshID);
    static uint64_t GeometryArenaBytes();
    static uint64_t GeometryUploadBytes();
    static void RegisterLODGeometry(uint32_t meshID, uint32_t baseMeshID, const vector<uint32_t>& indices,
                                    const Meshlets::Asset* meshlets = nullptr);
    static void UpdateGeometry(const StaticMeshData& mesh);
    static bool GeometryReady(uint32_t meshID);
    static bool SupportsEntity(uint32_t entity);
    // ディスプレイスメントを Nanite の動的テッセレーションで描けるか（静的モデル / プリミティブ）
    static bool CanDrawNativeDisplacement(uint32_t entity);
    static bool HandlesEntity(uint32_t entity);
    static void Prepare(RenderGraph& graph, RenderGraph::ResourceHandle instances,
                        RenderGraph::ResourceHandle visibility, uint32_t slots, uint32_t capacity, uint32_t meshes);
    static void Draw(ID3D12GraphicsCommandList* commands);
    static bool ResolveVisibility(ID3D12GraphicsCommandList* commands, D3D12_GPU_DESCRIPTOR_HANDLE visibility,
                                  D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, UINT width, UINT height);

    // 表示解像度のマテリアル再評価（GPUDrivenDisplayDetailCS.hlsl）の入力。
    // TSR が検出した明滅やアニメーションに応じて、Output を表示画素の位置で評価した色へ寄せる。
    struct DisplayMaterialDetailInputs
    {
        ID3D12Resource* Output = nullptr; // 表示解像度・UAV 可
        D3D12_RESOURCE_STATES OutputState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        ID3D12Resource* TsrHistory = nullptr; // 表示解像度。アルファに TSR の履歴状態
        D3D12_RESOURCE_STATES TsrHistoryState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        ID3D12Resource* TsrDetailHistory = nullptr; // 表示解像度、NON_PIXEL_SHADER_RESOURCE
        ID3D12Resource* TsrPreviousHistory = nullptr; // 前フレームの表示解像度の履歴色、NON_PIXEL_SHADER_RESOURCE
        // 内部解像度（どれも PIXEL_SHADER_RESOURCE で渡す）
        ID3D12Resource* InternalBaseColor = nullptr;
        ID3D12Resource* InternalNormal = nullptr;
        ID3D12Resource* InternalMaterial = nullptr;
        ID3D12Resource* InternalEmission = nullptr;
        ID3D12Resource* InternalDepth = nullptr; // G-buffer の深度（R32_FLOAT、逆 Z）。ラスター版で使う
        ID3D12Resource* InternalDisplayColor = nullptr; // TSR の入力（内部解像度・表示変換後）
        ID3D12Resource* Visibility = nullptr;
        D3D12_GPU_DESCRIPTOR_HANDLE VisibilitySrv{};
        ID3D12Resource* SceneLighting = nullptr; // 照明結果（後処理の前）
        D3D12_GPU_DESCRIPTOR_HANDLE SceneLightingSrv{};
        UINT FrameSlot = 0;
        XMFLOAT2 JitterUv{}; // このフレームのジッター（正規化 UV、+Y 下向き。TSR と同じ値）
        float Strength = 1.0f;
        float Exposure = 1.0f;
    };
    // Visibility 解決が走ったフレームは Visibility バッファの三角形を使う。ラスター G-buffer のフレームは、
    // 必要な画素の三角形 ID を表示解像度で描き直す。
    // 何もしなかったときは false。
    static bool ResolveDisplayMaterialDetail(ID3D12GraphicsCommandList* commands,
                                             const DisplayMaterialDetailInputs& inputs);
    static void DrawSecondPass(ID3D12GraphicsCommandList* commands);
    static void DrawVelocity(ID3D12GraphicsCommandList* commands);
    static void BuildHiZ(ID3D12GraphicsCommandList* commands);
    static bool IsEnabled();
    static bool GetDebugReadback();
    static void SetDebugReadback(bool enabled);
    static bool IsActive();
    static void SetEnabled(bool enabled);
    static void DrawDebug();
    static void EndFrame(); // 任意のデバッグ読み戻し。送信後、フレームインデックスの切り替え前に行う。
    static void Shutdown();
    static ID3D12Resource* CommandBuffer();
    static ID3D12Resource* CountBuffer();
    static ID3D12Resource* VisibleBuffer();
    static ID3D12Resource* GeometryBuffer();
    static uint32_t CommandCapacity();
    static double SubmissionMilliseconds();
    static uint32_t ExecuteCalls();
    static void RecordOpaqueSubmission(double milliseconds);
    static void TrackEntityTextures(uint32_t entity, const vector<uint32_t>& descriptors);
};


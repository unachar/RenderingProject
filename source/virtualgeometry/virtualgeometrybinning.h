#pragma once
#include "virtualgeometrytraversal.h"
#include <array>
#include <string>
#include <vector>

namespace VirtualGeometryBinning
{
    struct IndirectCommand
    {
        uint32_t FirstCluster = 0;
        uint32_t ClusterCount = 0;
        D3D12_DISPATCH_MESH_ARGUMENTS Dispatch{};
    };

    static_assert(sizeof(IndirectCommand) == 20);

    struct Settings
    {
        bool Enabled = true;
        uint32_t MaxMaterialBins = 4096;
    };

    struct PhaseStatistics
    {
        uint32_t ActiveBins = 0;
        uint32_t Clusters = 0;
        uint32_t OverflowClusters = 0;
        uint32_t InvalidMaterials = 0;
        uint32_t RejectedClusters = 0;
        bool HasSample = false;
    };

    struct Statistics
    {
        std::array<PhaseStatistics, 3> Phases;
        uint64_t BufferBytes = 0;
    };

    Settings& GetSettings();
    const Statistics& GetStatistics();
    const std::string& UnavailableReason();
    // bypassReason：rasterAvailable = false のときに表示する理由（nullptr なら既定の文言）
    void BeginFrame(bool rasterAvailable, const char* bypassReason = nullptr);
    bool Active();
    void Prepare(RenderGraph& graph, VirtualGeometryTraversal::RasterPhase phase);
    GpuSceneBuffer& VisibleBuffer();
    GpuSceneBuffer& ArgumentBuffer();
    GpuSceneBuffer& CounterBuffer();
    uint32_t MaximumCommands();
    // マテリアルごとの専用 PSO（MaterialGraphSpecialization）：BeginFrame の前に、専用 PSO で描く GPU マテリアル番号を渡す。
    // そのビンはコンパクトなコマンド列から外れ、ArgumentBuffer の SpecializedCommandOffset(k) に 1 コマンドずつ書かれる
    inline constexpr uint32_t MaxSpecializedMaterials = 64;
    void SetSpecializedMaterials(const std::vector<uint32_t>& materials);
    // このフレームで実際に分けたマテリアル（BeginFrame で決まる。順番 = k）
    const std::vector<uint32_t>& SpecializedMaterials();
    uint64_t SpecializedCommandOffset(uint32_t index);
    void Shutdown();
} // 名前空間 VirtualGeometryBinning の終わり。

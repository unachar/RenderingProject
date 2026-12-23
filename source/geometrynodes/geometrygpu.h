#pragma once
// GPU による評価。処理の手順（どのカーネルをどの順に流すか）は共通で、GpuDevice の実装だけが API ごとに違う。
//   エンジン：D3D12（geometrygpud3d12.cpp） / 検証ツール：Vulkan（tools/geometry_nodes/vulkandevice.cpp）
#include "geometrysdf.h"

namespace GeoNodes
{
    class GpuBuffer
    {
      public:
        virtual ~GpuBuffer() = default;
        size_t Bytes = 0;
        uint32_t Stride = 4;
    };
    using GpuBufferPtr = std::shared_ptr<GpuBuffer>;

    enum class GpuKernel : uint8_t
    {
        Field, SurfaceSample, SurfaceCount, SurfaceEmit, Scan, Scatter, Compact, Cull, Count
    };
    struct GpuKernelInfo
    {
        const char* File; // shader/hlsl/<File>.hlsl
        uint32_t Srvs, Uavs;
    };
    const GpuKernelInfo& KernelInfo(GpuKernel kernel);

    class GpuDevice
    {
      public:
        virtual ~GpuDevice() = default;
        // data が無ければ 0 で埋める。確保できなければ nullptr
        virtual GpuBufferPtr CreateBuffer(size_t bytes, uint32_t stride, const void* data = nullptr) = 0;
        // 前の Dispatch の書き込みが見えることを保証する（UAV バリアは実装側が入れる）
        virtual bool Dispatch(GpuKernel kernel, const std::vector<GpuBufferPtr>& srvs, const std::vector<GpuBufferPtr>& uavs,
                              const void* constants, uint32_t constantBytes, uint32_t x, uint32_t y, uint32_t z) = 0;
        // 積んだ処理を実行して待ち、読み戻す
        virtual bool Read(const GpuBufferPtr& buffer, size_t offset, size_t bytes, void* out) = 0;
        virtual size_t MemoryBudget() const = 0;
    };

    // 命令列を GPU のバッファへ置いたもの
    struct GpuProgram
    {
        GpuBufferPtr Code, Ramps, Grids;
        uint32_t Instructions = 0;
        std::vector<uint32_t> Outputs;
        std::vector<GpuBufferPtr> Srvs(const GpuBufferPtr& inputs) const { return {Code, Ramps, Grids, inputs}; }
    };
    bool UploadProgram(GpuDevice& device, const Program& program, GpuProgram& out);

    // 累積和。total に合計を返す（4 バイトだけ読み戻す）
    GpuBufferPtr GpuScan(GpuDevice& device, const GpuBufferPtr& values, uint32_t count, uint32_t& total);

    struct GpuSurface
    {
        GpuBufferPtr Vertices; // エンジンの Vertex（48 バイト）の三角形リスト
        uint32_t VertexCount = 0;
        float VoxelSize = 0;
    };
    // SDF をそのまま描画用の頂点バッファにする。形状は CPU へ読み戻さない（頂点数だけ読む）
    bool GpuExtractSurface(GpuDevice& device, const Program& distance, const Bounds& box, float voxelSize, const Float4& color, GpuSurface& out, std::string& error);

    struct GpuInstances
    {
        GpuBufferPtr Data; // 1 個につき float4 が 5 本
        uint32_t Count = 0;
    };
    struct ScatterSettings
    {
        uint32_t Seed = 0;
        bool AlignToNormal = true;
        float ScaleMin = 1, ScaleMax = 1, Density = 1;
        uint32_t MaxInstances = 1'000'000;
    };
    // density は位置と法線だけに依存する Field
    bool GpuScatter(GpuDevice& device, const Mesh& mesh, const FieldPtr& density, const ScatterSettings& settings, GpuInstances& out, std::string& error);
    GpuInstances UploadInstances(GpuDevice& device, const std::vector<Matrix>& transforms);

    // 多数の要素の Field を GPU で評価する。出力は 2 本まで。対応できない式では false（呼び出し側が CPU で計算する）
    bool GpuEvaluateField(GpuDevice& device, const Program& program, const std::vector<Float3>& positions, const std::vector<Float3>* normals,
                          const std::vector<GArray>& arrays, std::vector<std::vector<Float4>>& out);

    // Evaluate（geometryfield.h）が大きな計算を GPU へ回すための登録。nullptr で解除
    void SetFieldAccelerator(std::shared_ptr<GpuDevice> device);
    std::shared_ptr<GpuDevice> FieldAccelerator();
}

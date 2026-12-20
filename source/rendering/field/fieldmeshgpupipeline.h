#pragma once

#include "fieldmeshbudget.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

struct ID3D12Device;
struct ID3D12RootSignature;
struct ID3D12PipelineState;

namespace UnifiedField::FieldMeshGpuPipeline
{
    enum class Family : std::uint8_t { Classify, Scan, Emit, Compact, Count };
    enum class Pass : std::uint8_t
    {
        Classify, ScanCells, ScanBlockSums, ScatterOffsets, ValidateReservations, EmitMesh,
        ValidateCompaction, CompactMesh, Count
    };
    enum class ViewKind : std::uint8_t { StructuredSrv, StructuredUav, RawUav };

    inline constexpr std::uint32_t ConstantsRootSlot = 0;
    inline constexpr std::uint32_t ConstantsRegister = 0;
    inline constexpr std::uint32_t ConstantsDwords = 4;
    inline constexpr std::uint32_t MaxViewCount = 6;

    struct ViewBinding
    {
        ViewKind kind{};
        std::uint32_t shaderRegister = 0;
        std::uint32_t rootSlot = 0;
        std::uint32_t strideBytes = 0;
        std::uint32_t rawMinBytes = 0;
    };

    struct FamilyDescription
    {
        std::array<ViewBinding, MaxViewCount> views{};
        std::uint32_t viewCount = 0;
    };

    struct ShaderDescription
    {
        Family family{};
        const char* source = nullptr;
        const char* entry = nullptr;
        const char* cso = nullptr;
        std::uint32_t threadsX = 0;
    };

    namespace Detail
    {
        namespace Budget = FieldMeshBudget;

        constexpr ViewBinding Srv(std::uint32_t shaderRegister, std::uint32_t slot, std::uint32_t stride)
        {
            return {ViewKind::StructuredSrv, shaderRegister, slot, stride, 0};
        }

        constexpr ViewBinding Uav(std::uint32_t shaderRegister, std::uint32_t slot, std::uint32_t stride)
        {
            return {ViewKind::StructuredUav, shaderRegister, slot, stride, 0};
        }

        constexpr ViewBinding Raw(std::uint32_t shaderRegister, std::uint32_t slot, std::uint32_t bytes)
        {
            return {ViewKind::RawUav, shaderRegister, slot, 0, bytes};
        }

        // One standalone descriptor table per view (space0, descriptor count
        // one); leases need not be contiguous. SRV parameters then UAVs.
        inline constexpr std::array<FamilyDescription, static_cast<std::size_t>(Family::Count)> Families{{
            // NodeSamples, CellWork.
            FamilyDescription{{Srv(0, 1, sizeof(float)), Uav(0, 2, sizeof(Budget::WorkRecord))}, 2},
            // Work, Local, BlockTotals, BlockBases, Offsets, ScanStatus.
            FamilyDescription{{Srv(0, 1, sizeof(Budget::WorkRecord)), Uav(0, 2, sizeof(std::uint32_t)),
                               Uav(1, 3, sizeof(std::uint32_t)), Uav(2, 4, sizeof(std::uint32_t)),
                               Uav(3, 5, sizeof(std::uint32_t)), Raw(4, 6, sizeof(Budget::ScanStatusRecord))}, 6},
            // NodeSamples, Candidates, Offsets, Triangles, ActualWork, ReservationStatus.
            FamilyDescription{{Srv(0, 1, sizeof(float)), Srv(1, 2, sizeof(Budget::WorkRecord)),
                               Srv(2, 3, sizeof(std::uint32_t)), Uav(0, 4, sizeof(Budget::TriangleRecord)),
                               Uav(1, 5, sizeof(Budget::WorkRecord)), Raw(2, 6, sizeof(Budget::ValidationStatus))}, 6},
            // ActualWork, CandidateOffsets, ActualOffsets, Source, PackedTriangles, CompactStatus.
            FamilyDescription{{Srv(0, 1, sizeof(Budget::WorkRecord)), Srv(1, 2, sizeof(std::uint32_t)),
                               Srv(2, 3, sizeof(std::uint32_t)), Srv(3, 4, sizeof(Budget::TriangleRecord)),
                               Uav(0, 5, sizeof(Budget::TriangleRecord)), Raw(1, 6, sizeof(Budget::CompactionStatusRecord))}, 6},
        }};

        inline constexpr const char ClassifySource[] = "shader/hlsl/UnifiedFieldMeshClassifyCS.hlsl";
        inline constexpr const char ScanSource[] = "shader/hlsl/UnifiedFieldMeshScanCS.hlsl";
        inline constexpr const char EmitSource[] = "shader/hlsl/UnifiedFieldMeshEmitCS.hlsl";
        inline constexpr const char CompactSource[] = "shader/hlsl/UnifiedFieldMeshCompactCS.hlsl";

        inline constexpr std::array<ShaderDescription, static_cast<std::size_t>(Pass::Count)> Shaders{{
            {Family::Classify, ClassifySource, "main",
             "shader/hlsl/build/UnifiedFieldMeshClassifyCS.main.cso", Budget::ThreadsPerGroup},
            {Family::Scan, ScanSource, "ScanCells",
             "shader/hlsl/build/UnifiedFieldMeshScanCS.ScanCells.cso", Budget::ScanThreadsPerGroup},
            {Family::Scan, ScanSource, "ScanBlockSums",
             "shader/hlsl/build/UnifiedFieldMeshScanCS.ScanBlockSums.cso", Budget::ScanThreadsPerGroup},
            {Family::Scan, ScanSource, "ScatterOffsets",
             "shader/hlsl/build/UnifiedFieldMeshScanCS.ScatterOffsets.cso", Budget::ScanThreadsPerGroup},
            {Family::Emit, EmitSource, "ValidateReservations",
             "shader/hlsl/build/UnifiedFieldMeshEmitCS.ValidateReservations.cso", Budget::ThreadsPerGroup},
            {Family::Emit, EmitSource, "EmitMesh",
             "shader/hlsl/build/UnifiedFieldMeshEmitCS.EmitMesh.cso", Budget::ThreadsPerGroup},
            {Family::Compact, CompactSource, "ValidateCompaction",
             "shader/hlsl/build/UnifiedFieldMeshCompactCS.ValidateCompaction.cso", Budget::ThreadsPerGroup},
            {Family::Compact, CompactSource, "CompactMesh",
             "shader/hlsl/build/UnifiedFieldMeshCompactCS.CompactMesh.cso", Budget::ThreadsPerGroup},
        }};
    }

    [[nodiscard]] constexpr const FamilyDescription* Describe(Family id) noexcept
    {
        const auto index = static_cast<std::size_t>(id);
        return index < Detail::Families.size() ? &Detail::Families[index] : nullptr;
    }

    [[nodiscard]] constexpr const ShaderDescription* Describe(Pass id) noexcept
    {
        const auto index = static_cast<std::size_t>(id);
        return index < Detail::Shaders.size() ? &Detail::Shaders[index] : nullptr;
    }

    enum class Status : std::uint8_t
    {
        Ready, NotInitialized, UnsupportedDevice, DeviceMismatch, MissingShader, StaleShader,
        UnverifiedFallback, ShaderLoadFailed, RootSignatureFailed, PipelineFailed, AllocationFailed
    };

    struct InitResult
    {
        Status status = Status::NotInitialized;
        Pass failedPass = Pass::Count;
    };

    struct NativePass
    {
        ID3D12RootSignature* root = nullptr;
        ID3D12PipelineState* pso = nullptr;
        explicit operator bool() const noexcept { return root && pso; }
    };

    // Render-thread owned, opt-in and never a global initialization. Invoke
    // Initialize for a requested device; both success and ordinary failures
    // are cached until an explicit Reset. Any failure means use CPU fallback.
    // Get returns borrowed pointers only for that same device. Reset/destruction
    // require the caller to have retired all work referencing cached objects.
    class Cache
    {
    public:
        Cache() noexcept;
        ~Cache();
        Cache(const Cache&) = delete;
        Cache& operator=(const Cache&) = delete;

        [[nodiscard]] InitResult Initialize(ID3D12Device* device) noexcept;
        [[nodiscard]] NativePass Get(ID3D12Device* device, Pass pass) const noexcept;
        void Reset() noexcept;

    private:
        struct State;
        std::unique_ptr<State> m_State;
    };
}

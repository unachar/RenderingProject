#pragma once
#include <d3d12.h>
#include <wrl.h>
#include <array>
#include <vector>
#include <cstdint>
#include <span>

// Preserve update order. Merge only adjoining runs; a gap can contain unrelated live geometry.
struct GpuSceneUploadRange
{
    uint32_t First, Count;
};

class GpuSceneUploadRanges
{
  public:
    void Add(uint32_t first, uint32_t count);
    std::span<const GpuSceneUploadRange> View() const { return m_Ranges; }
    void Clear() { m_Ranges.clear(); }

  private:
    std::vector<GpuSceneUploadRange> m_Ranges;
};

// 破棄時期は GraphicsDevice の既存フレームフェンスに従う。BeginFrame は、そのスワップチェーン
// フレームのアロケーターを安全に再利用できる状態になってから呼ぶ。
class GpuSceneBuffer
{
  public:
    static constexpr uint32_t FrameCount = 3;
    void BeginFrame(uint32_t frame);
    bool Ensure(ID3D12Device* device, uint32_t count, uint32_t stride, uint32_t frame, const wchar_t* name,
                bool unorderedAccess = false);
    uint64_t Stage(ID3D12Device* device, uint32_t frame, const void* data, uint32_t count,
                   std::span<const uint32_t> changes);
    uint64_t StageRanges(ID3D12Device* device, uint32_t frame, const void* data, uint32_t count,
                         std::span<const GpuSceneUploadRange> changes);
    void Copy(ID3D12GraphicsCommandList* commands, uint32_t frame);

    ID3D12Resource* Resource() const
    {
        return m_Resource.Get();
    }

    uint32_t Capacity() const
    {
        return m_Capacity;
    }

    uint64_t MemoryBytes() const;
    D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COPY_DEST;

  private:
    struct CopyRange
    {
        uint64_t Destination, Source, Size;
    };

    uint64_t StageCopies(ID3D12Device* device, uint32_t frame, const void* data, uint64_t bytes);

    Microsoft::WRL::ComPtr<ID3D12Resource> m_Resource;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_Upload;
    std::array<std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>>, FrameCount> m_Retired;
    std::array<uint64_t, FrameCount> m_UploadBytes{};
    std::array<bool, FrameCount> m_TrimIdleUpload{};
    std::vector<CopyRange> m_Copies;
    uint32_t m_Capacity = 0;
    uint32_t m_Stride = 0;
    bool m_NeedsFullUpload = false;
};

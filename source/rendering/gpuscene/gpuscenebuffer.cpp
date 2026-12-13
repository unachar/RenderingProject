#include "pch.h"
#include "gpuscenebuffer.h"
#include "rendererstate.h"
static_assert(GpuSceneBuffer::FrameCount == RendererState::g_kFRAME_COUNT);

namespace
{
    void ThrowIfFailed(HRESULT result)
    {
        if (FAILED(result))
        {
            throw runtime_error("GPU scene buffer allocation/map failed");
        }
    }

    ComPtr<ID3D12Resource> CreateBuffer(ID3D12Device* device, uint64_t bytes, D3D12_HEAP_TYPE heapType,
                                        D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags)
    {
        ComPtr<ID3D12Resource> resource;
        const auto heap = CD3DX12_HEAP_PROPERTIES(heapType);
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes, flags);
        ThrowIfFailed(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12FixBufferState(&heap, &description, state), nullptr,
                                                      IID_PPV_ARGS(&resource)));
        return resource;
    }
} // 名前空間

void GpuSceneUploadRanges::Add(uint32_t first, uint32_t count)
{
    if (!count)
    {
        return;
    }
    if (count > UINT32_MAX - first)
    {
        throw overflow_error("GPU scene upload range overflow");
    }
    if (!m_Ranges.empty() && m_Ranges.back().First + m_Ranges.back().Count == first)
    {
        m_Ranges.back().Count += count;
        return;
    }
    m_Ranges.push_back({first, count});
}

void GpuSceneBuffer::BeginFrame(uint32_t frame)
{
    m_Retired.at(frame).clear();
    // Only trim a previously idle slot after its fence has completed, never during recording.
    if (m_TrimIdleUpload[frame])
    {
        m_Upload[frame].Reset();
        m_UploadBytes[frame] = 0;
        m_TrimIdleUpload[frame] = false;
    }
    m_Copies.clear();
}

bool GpuSceneBuffer::Ensure(ID3D12Device* device, uint32_t count, uint32_t stride, uint32_t frame, const wchar_t* name,
                            bool unorderedAccess)
{
    if (m_Resource && count <= m_Capacity)
    {
        return false;
    }
    uint32_t capacity = max(1024u, m_Capacity);
    while (capacity < count)
    {
        if (capacity > UINT32_MAX / 2)
        {
            throw overflow_error("GPU scene capacity overflow");
        }
        capacity *= 2;
    }
    auto resource =
        CreateBuffer(device, uint64_t(capacity) * stride, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
                     unorderedAccess ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    resource->SetName(name);
    if (m_Resource)
    {
        m_Retired.at(frame).push_back(m_Resource);
    }
    m_Resource = resource;
    m_Capacity = capacity;
    m_Stride = stride;
    State = D3D12_RESOURCE_STATE_COPY_DEST;
    m_NeedsFullUpload = true;
    return true;
}

uint64_t GpuSceneBuffer::Stage(ID3D12Device* device, uint32_t frame, const void* data, uint32_t count,
                               span<const uint32_t> changes)
{
    if (m_NeedsFullUpload)
    {
        return StageRanges(device, frame, data, count, {});
    }
    m_Copies.clear();
    uint64_t offset = 0;
    for (uint32_t id : changes)
    {
        const uint64_t target = uint64_t(id) * m_Stride;
        if (!m_Copies.empty() && m_Copies.back().Destination + m_Copies.back().Size == target)
        {
            m_Copies.back().Size += m_Stride;
        }
        else
        {
            m_Copies.push_back({target, offset, m_Stride});
        }
        offset += m_Stride;
    }
    return StageCopies(device, frame, data, offset);
}

uint64_t GpuSceneBuffer::StageRanges(ID3D12Device* device, uint32_t frame, const void* data, uint32_t count,
                                     span<const GpuSceneUploadRange> changes)
{
    m_Copies.clear();
    uint64_t bytes = 0;
    if (m_NeedsFullUpload && count)
    {
        bytes = uint64_t(count) * m_Stride;
        m_Copies.push_back({0, 0, bytes});
    }
    else
    {
        for (const auto& range : changes)
        {
            if (uint64_t(range.First) + range.Count > count)
            {
                throw out_of_range("GPU scene upload exceeds the CPU buffer");
            }
            if (!range.Count)
            {
                continue;
            }
            const uint64_t size = uint64_t(range.Count) * m_Stride;
            m_Copies.push_back({uint64_t(range.First) * m_Stride, bytes, size});
            bytes += size;
        }
    }
    constexpr uint64_t idleUploadLimit = 4ull * 1024 * 1024;
    m_TrimIdleUpload.at(frame) = bytes == 0 && m_UploadBytes[frame] > idleUploadLimit;
    return StageCopies(device, frame, data, bytes);
}

uint64_t GpuSceneBuffer::StageCopies(ID3D12Device* device, uint32_t frame, const void* data, uint64_t bytes)
{
    if (!bytes)
    {
        return 0;
    }
    if (m_UploadBytes.at(frame) < bytes)
    {
        if (m_Upload[frame])
        {
            m_Retired[frame].push_back(m_Upload[frame]);
        }
        uint64_t capacity = 65536;
        while (capacity < bytes)
        {
            capacity *= 2;
        }
        m_Upload[frame] = CreateBuffer(device, capacity, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                       D3D12_RESOURCE_FLAG_NONE);
        m_UploadBytes[frame] = capacity;
    }
    void* mapped = nullptr;
    const D3D12_RANGE noRead{0, 0};
    ThrowIfFailed(m_Upload[frame]->Map(0, &noRead, &mapped));
    const auto* source = static_cast<const uint8_t*>(data);
    auto* destination = static_cast<uint8_t*>(mapped);
    for (const auto& range : m_Copies)
    {
        memcpy(destination + range.Source, source + range.Destination, static_cast<size_t>(range.Size));
    }
    const D3D12_RANGE written{0, static_cast<SIZE_T>(bytes)};
    m_Upload[frame]->Unmap(0, &written);
    return bytes;
}

void GpuSceneBuffer::Copy(ID3D12GraphicsCommandList* commands, uint32_t frame)
{
    for (const auto& range : m_Copies)
    {
        commands->CopyBufferRegion(m_Resource.Get(), range.Destination, m_Upload.at(frame).Get(), range.Source,
                                   range.Size);
    }
    // A staged plan may be abandoned before the graph is recorded. Retry the full copy in that case.
    if (!m_Copies.empty())
    {
        m_NeedsFullUpload = false;
    }
}

uint64_t GpuSceneBuffer::MemoryBytes() const
{
    uint64_t bytes = uint64_t(m_Capacity) * m_Stride;
    for (uint64_t upload : m_UploadBytes)
    {
        bytes += upload;
    }
    for (const auto& frame : m_Retired)
    {
        for (const auto& resource : frame)
        {
            bytes += resource->GetDesc().Width;
        }
    }
    return bytes;
}


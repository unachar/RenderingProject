#include "pch.h"
#include "rendererstate.h"
#include "lumensurfacecache.h"
#include "graphicsdevice.h"
#include "envflags.h"

namespace
{
    bool CreateBuffer(ID3D12Device* device, ComPtr<ID3D12Resource>& resource, UINT64 bytes, bool upload)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(
            (std::max)(bytes, 256ull), upload ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12FixBufferState(&heap, &desc, upload ? D3D12_RESOURCE_STATE_GENERIC_READ
                                                                : D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                                         nullptr, IID_PPV_ARGS(resource.ReleaseAndGetAddressOf())));
    }

    void Hash(uint64_t& hash, const void* data, size_t size)
    {
        // 8 バイト単位でミキシングしてメッシュ改訂ハッシュの CPU 負荷を下げる。
        const auto* bytes = static_cast<const uint8_t*>(data);
        size_t offset = 0;
        while (offset + sizeof(uint64_t) <= size)
        {
            uint64_t word = 0;
            memcpy(&word, bytes + offset, sizeof(uint64_t));
            hash ^= word;
            hash *= 1099511628211ull;
            offset += sizeof(uint64_t);
        }
        while (offset < size)
        {
            hash ^= bytes[offset];
            hash *= 1099511628211ull;
            ++offset;
        }
    }
} // 名前空間

bool LumenSurfaceCache::Prepare(ID3D12Device* device, UINT frame, const vector<RaytracingGeometry>& geometry,
                                const XMFLOAT3& camera, UINT width, UINT height, UINT spacing, UINT captureBudget,
                                UINT lightingBudget, UINT debugView, bool resetLighting, UINT sequence,
                                bool changingScene)
{
    if (!m_Atlases[0])
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        for (UINT i = 0; i < m_Atlases.size(); ++i)
        {
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(
                i == 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, AtlasWidth, AtlasHeight, 1, 1,
                1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                       D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS), nullptr,
                                                       IID_PPV_ARGS(&m_Atlases[i]))))
            {
                Reset();
                return false;
            }
            m_Atlases[i]->SetName(L"Lumen Surface Atlas");
        }
        if (!CreateBuffer(device, m_Bounds, Capacity * 32ull, false))
        {
            Reset();
            return false;
        }
    }
    const UINT columns = (width + spacing - 1) / spacing;
    const UINT rows = (height + spacing - 1) / spacing;
    const UINT count = columns * rows;
    if (count != m_ProbeCount)
    {
        if (m_Probes && !GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        // 4 x float4 のレコードとガイドを2フレーム分保持する（現在と再投影履歴）。
        if (!CreateBuffer(device, m_Probes, UINT64(count) * 2 * 4 * 16, false) ||
            !CreateBuffer(device, m_ProbeGuides, UINT64(count) * 2 * 32, false))
        {
            return false;
        }
        m_ProbeCount = count;
        m_ProbeHistory = false;
        m_Probes->SetName(L"Lumen Screen Probe Radiance");
        m_ProbeGuides->SetName(L"Lumen Screen Probe Guides");
    }

    auto ensureMappedUpload = [&](MappedUpload& upload, UINT64 bytes) -> bool {
        const UINT64 requiredBytes = (std::max)(bytes, 256ull);
        if (upload.Resource && upload.Mapped != nullptr && upload.Capacity >= requiredBytes)
        {
            return true;
        }
        upload.Release();
        if (!CreateBuffer(device, upload.Resource, requiredBytes, true))
        {
            return false;
        }
        D3D12_RANGE noRead{0, 0};
        if (FAILED(upload.Resource->Map(0, &noRead, &upload.Mapped)))
        {
            upload.Release();
            return false;
        }
        upload.Capacity = requiredBytes;
        return true;
    };

    // スケジューラを更新する前にアップロードバッファを常時マップ状態で確保し、
    // 失敗時にスケジューラのコピーやロールバックを不要にする。
    auto& uploads = m_Frames[frame];
    const UINT64 mapBytes = (std::max)(256ull, UINT64(geometry.size()) * sizeof(UINT));
    if (!ensureMappedUpload(uploads.Map, mapBytes) ||
        !ensureMappedUpload(uploads.Work, Capacity * 2ull * sizeof(XMUINT4)) ||
        !ensureMappedUpload(uploads.Parameters, 256ull))
    {
        return false;
    }

    m_Inputs.clear();
    if (m_Inputs.capacity() < geometry.size())
    {
        m_Inputs.reserve(geometry.size());
    }
    for (const auto& mesh : geometry)
    {
        uint64_t revision = 14695981039346656037ull;
        Hash(revision, &mesh.World, sizeof(mesh.World));
        Hash(revision, &mesh.VertexView, sizeof(mesh.VertexView));
        Hash(revision, &mesh.IndexView, sizeof(mesh.IndexView));
        Hash(revision, &mesh.BaseColor, sizeof(mesh.BaseColor));
        Hash(revision, mesh.Noise.data(), sizeof(mesh.Noise));
        Hash(revision, &mesh.NoiseNormalScale, sizeof(mesh.NoiseNormalScale));
        Hash(revision, &mesh.Emission, sizeof(mesh.Emission));
        Hash(revision, &mesh.Metallic, sizeof(mesh.Metallic));
        Hash(revision, &mesh.UsesAssetMaterial, sizeof(mesh.UsesAssetMaterial));
        const auto texture = mesh.Texture.Get();
        const auto emission = mesh.EmissionTexture.Get();
        Hash(revision, &texture, sizeof(texture));
        Hash(revision, &emission, sizeof(emission));
        Hash(revision, &mesh.TextureResidentMip, sizeof(mesh.TextureResidentMip));
        Hash(revision, &mesh.EmissionResidentMip, sizeof(mesh.EmissionResidentMip));
        // 発光の動的ベイク（カメラ距離 / Time）：テクスチャは同じでも中身が変わる
        Hash(revision, &mesh.EmissionRevision, sizeof(mesh.EmissionRevision));
        const XMFLOAT3 offset{mesh.World._41 - camera.x, mesh.World._42 - camera.y, mesh.World._43 - camera.z};
        const float distance = offset.x * offset.x + offset.y * offset.y + offset.z * offset.z;
        uint64_t owner = 0;
        if (!mesh.Deforming && mesh.Transmission <= 0.001f)
        {
            owner = mesh.SurfaceOwner;
        }
        m_Inputs.push_back({owner, revision, distance});
    }

    m_Scheduler.Prepare(m_Inputs, captureBudget, lightingBudget, m_Schedule);
    m_LookupSlots.assign(m_Schedule.Slots.begin(), m_Schedule.Slots.end());
    for (auto& slot : m_LookupSlots)
    {
        if (slot != Lumen::InvalidSlot &&
            !Lumen::CanReuseSurfaceLighting(sequence, m_LastUpdate[slot], m_LastSceneChange, changingScene))
        {
            slot = Lumen::InvalidSlot;
        }
    }
    for (const auto work : m_Schedule.Updates)
    {
        m_LastUpdate[work.Slot] = sequence;
    }

    m_Work.clear();
    const size_t totalWorkCount = m_Schedule.Captures.size() + m_Schedule.Updates.size();
    if (m_Work.capacity() < totalWorkCount)
    {
        m_Work.reserve(totalWorkCount);
    }
    const auto append = [&](const vector<Lumen::Work>& list) {
        for (const auto entry : list)
        {
            const auto& mesh = geometry[entry.Instance];
            m_Work.push_back({entry.Instance, entry.Slot,
                              mesh.VertexView.SizeInBytes / (std::max)(mesh.VertexView.StrideInBytes, 1u), 0});
        }
    };
    append(m_Schedule.Captures);
    append(m_Schedule.Updates);

    m_Clear = m_Clear || resetLighting;
    const bool gridStable = columns == m_ProbeColumns && rows == m_ProbeRows && spacing == m_ProbeSpacing;
    const bool probeHistory = m_ProbeHistory && gridStable && !resetLighting;
    const UINT parity = m_ProbeParity ^ 1u;
    m_Constants.Counts = {1, static_cast<UINT>(m_Schedule.Captures.size()),
                          static_cast<UINT>(m_Schedule.Updates.size()), parity | (probeHistory ? 2u : 0u)};
    m_Constants.Grid = {columns, rows, spacing, Capacity};
    static const bool singleBounce = ReadEnvironmentFlagOnce("DX12_LUMEN_SINGLE_BOUNCE");
    // 既定は深度バッファによる再接続判定。DX12_LUMEN_RAY_VISIBILITY で TLAS のレイ判定に戻す。
    static const bool rayVisibility = ReadEnvironmentFlagOnce("DX12_LUMEN_RAY_VISIBILITY");
    m_Constants.Settings = {changingScene ? 2.f : 16.f, static_cast<float>(debugView), rayVisibility ? 1.f : 0.f,
                            singleBounce ? 0.f : 1.f};

    if (!m_LookupSlots.empty())
    {
        memcpy(uploads.Map.Mapped, m_LookupSlots.data(), m_LookupSlots.size() * sizeof(UINT));
    }
    if (!m_Work.empty())
    {
        memcpy(uploads.Work.Mapped, m_Work.data(), m_Work.size() * sizeof(XMUINT4));
    }
    memcpy(uploads.Parameters.Mapped, &m_Constants, sizeof(m_Constants));

    m_ProbeParity = parity;
    m_ProbeColumns = columns;
    m_ProbeRows = rows;
    m_ProbeSpacing = spacing;
    m_ProbeHistory = true;
    return true;
}

void LumenSurfaceCache::WriteDescriptors(ID3D12Device* device, UINT frame, D3D12_CPU_DESCRIPTOR_HANDLE start,
                                         UINT increment)
{
    auto target = [&](UINT index) {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(start, index, increment);
    };
    for (UINT i = 0; i < 3; ++i)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.StructureByteStride = i == 0 ? 4 : 16;
        const auto& upload = i == 0 ? m_Frames[frame].Map : m_Frames[frame].Work;
        auto* resource = upload.Resource.Get();
        desc.Buffer.NumElements =
            resource ? static_cast<UINT>(upload.Capacity / desc.Buffer.StructureByteStride) : 1;
        device->CreateShaderResourceView(resource, &desc, target(i));
    }
    for (UINT i = 0; i < 11; ++i)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
        ID3D12Resource* resource = nullptr;
        if (i < 8)
        {
            UINT atlas = i;
            if (i >= 4 && i < 6)
            {
                atlas = 4 + (m_Read ^ (i - 4));
            }
            else if (i >= 6)
            {
                atlas = 6 + (m_Read ^ (i - 6));
            }
            resource = m_Atlases[atlas].Get();
            desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            desc.Format = i == 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
        }
        else
        {
            switch (i)
            {
                case 8:
                    resource = m_Bounds.Get();
                    break;
                case 9:
                    resource = m_Probes.Get();
                    break;
                default:
                    resource = m_ProbeGuides.Get();
                    break;
            }
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.StructureByteStride = i == 9 ? 16 : 32;
            desc.Buffer.NumElements =
                resource ? static_cast<UINT>(resource->GetDesc().Width / desc.Buffer.StructureByteStride) : 1;
        }
        device->CreateUnorderedAccessView(resource, nullptr, &desc, target(3 + i));
    }
}

D3D12_GPU_VIRTUAL_ADDRESS LumenSurfaceCache::ConstantsAddress(UINT frame) const
{
    return m_Frames[frame].Parameters.Resource->GetGPUVirtualAddress();
}

void LumenSurfaceCache::Barrier(ID3D12GraphicsCommandList* commands) const
{
    // 全キャッシュ段階はグラフィックスキューの UAV を使う。取得、照明、利用側の順序を保証する。
    const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(nullptr);
    commands->ResourceBarrier(1, &barrier);
}

void LumenSurfaceCache::ClearBarrier(ID3D12GraphicsCommandList* commands) const
{
    const D3D12_RESOURCE_BARRIER barriers[] = {
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[4].Get()),
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[5].Get()),
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[6].Get()),
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[7].Get()),
    };
    commands->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
}

void LumenSurfaceCache::BoundsBarrier(ID3D12GraphicsCommandList* commands) const
{
    const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(m_Bounds.Get());
    commands->ResourceBarrier(1, &barrier);
}

void LumenSurfaceCache::CaptureBarrier(ID3D12GraphicsCommandList* commands) const
{
    D3D12_RESOURCE_BARRIER barriers[8];
    for (UINT i = 0; i < 8; ++i)
    {
        barriers[i] = CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[i].Get());
    }
    commands->ResourceBarrier(8, barriers);
}

void LumenSurfaceCache::ProbeBarrier(ID3D12GraphicsCommandList* commands) const
{
    const D3D12_RESOURCE_BARRIER barriers[] = {
        CD3DX12_RESOURCE_BARRIER::UAV(m_Probes.Get()),
        CD3DX12_RESOURCE_BARRIER::UAV(m_ProbeGuides.Get()),
    };
    commands->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
}

void LumenSurfaceCache::BeginLighting(ID3D12GraphicsCommandList* commands)
{
    // このフレームに書き込みがなければ、現在の読み取りアトラスを保持し、コピーも交換もしない。
    if (m_Constants.Counts.z == 0)
    {
        return;
    }
    // クリアと取得は両方のアトラスに書くため、交換後の書き込みアトラスで不足するのは
    // 前回の照明パスで更新したスロットだけ。毎フレームの 2 x 3 MiB コピーを避け、その行だけコピーする。
    if (m_Clear)
    {
        m_FullCopy = false;
        m_DirtySlots.clear();
    }
    const bool full = m_FullCopy;
    if (!full && m_DirtySlots.empty())
    {
        return;
    }
    // Re-capture zeros both banks. Lighting fully replaces both irradiance values at every
    // valid texel. Invalid texels remain identical since capture is the only producer of
    // validity. Neither pass reads the destination irradiance bank to calculate an update.
    // Trim only the ends of each dirty run: partial overlap must not fragment GPU copy calls.
    struct CopyRange
    {
        UINT First, Last;
    };
    std::array<CopyRange, (Capacity + 1) / 2> ranges;
    size_t rangeCount = 0;
    if (!full)
    {
        std::array<bool, Capacity> replaced{};
        for (const auto work : m_Schedule.Captures)
        {
            replaced[work.Slot] = true;
        }
        for (const auto work : m_Schedule.Updates)
        {
            replaced[work.Slot] = true;
        }
        std::sort(m_DirtySlots.begin(), m_DirtySlots.end());
        size_t i = 0;
        while (i < m_DirtySlots.size())
        {
            UINT first = Capacity, last = 0;
            UINT slot;
            do
            {
                slot = m_DirtySlots[i++];
                if (!replaced[slot])
                {
                    first = (std::min)(first, slot);
                    last = slot;
                }
            } while (i < m_DirtySlots.size() && m_DirtySlots[i] <= slot + 1);
            if (first != Capacity)
            {
                ranges[rangeCount++] = {first, last};
            }
        }
        if (rangeCount == 0)
        {
            // The eliminated COPY transitions also ordered previous shader accesses. A
            // capture already ordered all eight UAVs; otherwise order the four lighting UAVs.
            if (m_Constants.Counts.y == 0)
            {
                ClearBarrier(commands);
            }
            return;
        }
    }
    D3D12_RESOURCE_BARRIER before[4];
    D3D12_RESOURCE_BARRIER after[4];
    UINT barrierIndex = 0;
    for (UINT base : {4u, 6u})
    {
        auto* source = m_Atlases[base + m_Read].Get();
        auto* destination = m_Atlases[base + (m_Read ^ 1u)].Get();
        before[barrierIndex] = CD3DX12_RESOURCE_BARRIER::Transition(source, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                    D3D12_RESOURCE_STATE_COPY_SOURCE);
        after[barrierIndex] = CD3DX12_RESOURCE_BARRIER::Transition(source, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ++barrierIndex;
        before[barrierIndex] = CD3DX12_RESOURCE_BARRIER::Transition(destination, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                    D3D12_RESOURCE_STATE_COPY_DEST);
        after[barrierIndex] = CD3DX12_RESOURCE_BARRIER::Transition(destination, D3D12_RESOURCE_STATE_COPY_DEST,
                                                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ++barrierIndex;
    }
    commands->ResourceBarrier(4, before);
    for (UINT base : {4u, 6u})
    {
        auto* source = m_Atlases[base + m_Read].Get();
        auto* destination = m_Atlases[base + (m_Read ^ 1u)].Get();
        if (full)
        {
            commands->CopyResource(destination, source);
            continue;
        }
        const CD3DX12_TEXTURE_COPY_LOCATION dst(destination, 0);
        const CD3DX12_TEXTURE_COPY_LOCATION src(source, 0);
        for (size_t i = 0; i < rangeCount; ++i)
        {
            const auto [rangeStart, rangeEnd] = ranges[i];
            const D3D12_BOX box{0, rangeStart * CardSize, 0, AtlasWidth, (rangeEnd + 1) * CardSize, 1};
            commands->CopyTextureRegion(&dst, 0, rangeStart * CardSize, 0, &src, &box);
        }
    }
    commands->ResourceBarrier(4, after);
    m_FullCopy = false;
}

void LumenSurfaceCache::EndLighting(ID3D12GraphicsCommandList* commands)
{
    m_Clear = false;
    if (m_Constants.Counts.z == 0)
    {
        return;
    }
    const UINT writeIndex = m_Read ^ 1u;
    const D3D12_RESOURCE_BARRIER barriers[] = {
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[4 + writeIndex].Get()),
        CD3DX12_RESOURCE_BARRIER::UAV(m_Atlases[6 + writeIndex].Get()),
    };
    commands->ResourceBarrier(static_cast<UINT>(std::size(barriers)), barriers);
    // 現在のフレームは前のアトラスを読み、次のフレームで更新済みの内容を使う。
    m_Read = writeIndex;
    m_DirtySlots.clear();
    for (const auto work : m_Schedule.Updates)
    {
        m_DirtySlots.push_back(work.Slot);
    }
}

UINT LumenSurfaceCache::ResidentMeshes() const
{
    return static_cast<UINT>(std::count_if(m_Schedule.Slots.begin(), m_Schedule.Slots.end(), [](UINT slot) {
        return slot != Lumen::InvalidSlot;
    }));
}

UINT64 LumenSurfaceCache::MemoryBytes() const
{
    return m_Atlases[0] ? UINT64(AtlasWidth) * AtlasHeight * (16 + 7 * 8) + Capacity * 32ull +
                              UINT64(m_ProbeCount) * 2 * (64 + 32)
                        : 0;
}

void LumenSurfaceCache::Reset()
{
    *this = LumenSurfaceCache{};
}



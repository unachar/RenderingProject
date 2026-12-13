#pragma once
#include "samplerfeedbackrequests.h"
#include <d3dx12.h>
#include <wrl/client.h>

namespace SamplerFeedback
{
// One reserved material and one in-flight feedback capture per instance.
// Use a ring for overlapping frames. The caller owns the paired resource,
// the matching CPU/shader-visible UAV descriptors and the submission fence.
// Follow https://microsoft.github.io/DirectX-Specs/d3d/SamplerFeedback.html
class FeedbackMap
{
  public:
    static bool Supported(ID3D12Device8* device)
    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
        D3D12_FEATURE_DATA_SHADER_MODEL shader{D3D_SHADER_MODEL_6_5};
        return device &&
               SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) &&
               options.TiledResourcesTier >= D3D12_TILED_RESOURCES_TIER_2 &&
               SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7))) &&
               options7.SamplerFeedbackTier >= D3D12_SAMPLER_FEEDBACK_TIER_0_9 &&
               SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader, sizeof(shader))) &&
               shader.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
    }

    // The feedback SRV must expose the entire chain, without ResourceMinLODClamp
    // (tier 0.9). Use a separate clamped sample or a verified resident mip for
    // actual shading. On failure, stay on the existing whole-mip streaming path.
    HRESULT Initialize(ID3D12Device8* device, ID3D12Resource* target, UINT firstPinnedMip,
                       D3D12_CPU_DESCRIPTOR_HANDLE cpuUav)
    {
        if (!Supported(device))
            return DXGI_ERROR_UNSUPPORTED;
        if (m_Map || !target || !cpuUav.ptr || firstPinnedMip == 0)
            return E_INVALIDARG;
        const auto texture = target->GetDesc();
        if (texture.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || texture.DepthOrArraySize != 1 ||
            texture.Layout != D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE || texture.SampleDesc.Count != 1 ||
            !std::has_single_bit(texture.Width) || !std::has_single_bit(texture.Height) ||
            (texture.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) || firstPinnedMip >= texture.MipLevels)
            return E_INVALIDARG;

        D3D12_TILE_SHAPE tile{};
        D3D12_PACKED_MIP_INFO packed{};
        device->GetResourceTiling(target, nullptr, &packed, &tile, nullptr, 0, nullptr);
        if (firstPinnedMip > packed.NumStandardMips || tile.WidthInTexels < 4 || tile.HeightInTexels < 4 ||
            !std::has_single_bit(tile.WidthInTexels) || !std::has_single_bit(tile.HeightInTexels))
            return E_INVALIDARG;
        m_Width = UINT(texture.Width) / tile.WidthInTexels;
        m_Height = texture.Height / tile.HeightInTexels;
        if (firstPinnedMip > UINT(std::bit_width(m_Width)) || firstPinnedMip > UINT(std::bit_width(m_Height)))
            return E_INVALIDARG;
        m_FirstPinned = firstPinnedMip;

        D3D12_RESOURCE_DESC1 desc{};
        desc.Dimension = texture.Dimension;
        desc.Width = texture.Width;
        desc.Height = texture.Height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = texture.MipLevels;
        desc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        desc.SamplerFeedbackMipRegion = {tile.WidthInTexels, tile.HeightInTexels, 1};
        CD3DX12_HEAP_PROPERTIES local(D3D12_HEAP_TYPE_DEFAULT), readback(D3D12_HEAP_TYPE_READBACK);
        HRESULT hr = device->CreateCommittedResource2(&local, D3D12_HEAP_FLAG_NONE, &desc,
                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, nullptr,
                                                     IID_PPV_ARGS(&m_Map));
        if (FAILED(hr))
            return hr;
        // A readback heap must stay in COPY_DEST. Decode into a tightly packed
        // default buffer in RESOLVE_DEST, then copy (no texture row padding).
        auto bytes = CD3DX12_RESOURCE_DESC::Buffer(m_Width * m_Height);
        hr = device->CreateCommittedResource(&local, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, IID_PPV_ARGS(&m_Decoded));
        if (FAILED(hr))
            return hr;
        hr = device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &bytes, D3D12_RESOURCE_STATE_COPY_DEST,
                                             nullptr, IID_PPV_ARGS(&m_Readback));
        if (FAILED(hr))
            return hr;
        device->CreateSamplerFeedbackUnorderedAccessView(target, m_Map.Get(), cpuUav);
        return S_OK;
    }

    // Bind the descriptor heap before Clear. The matching shader-visible UAV
    // must have been copied from cpuUav (a non-shader-visible descriptor).
    void Clear(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE gpuUav,
               D3D12_CPU_DESCRIPTOR_HANDLE cpuUav) const
    {
        constexpr UINT ignored[4]{};
        list->ClearUnorderedAccessViewUint(gpuUav, cpuUav, m_Map.Get(), ignored, 0, nullptr);
        const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(m_Map.Get());
        list->ResourceBarrier(1, &barrier);
    }

    void Decode(ID3D12GraphicsCommandList1* list) const
    {
        using Barrier = CD3DX12_RESOURCE_BARRIER;
        const auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        const auto source = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
        const auto dest = D3D12_RESOURCE_STATE_RESOLVE_DEST;
        const auto common = D3D12_RESOURCE_STATE_COMMON;
        const auto copy = D3D12_RESOURCE_STATE_COPY_SOURCE;
        D3D12_RESOURCE_BARRIER before[] = {Barrier::Transition(m_Map.Get(), uav, source),
                                           Barrier::Transition(m_Decoded.Get(), common, dest)};
        list->ResourceBarrier(2, before);
        list->ResolveSubresourceRegion(m_Decoded.Get(), UINT_MAX, 0, 0, m_Map.Get(), UINT_MAX, nullptr,
                                       DXGI_FORMAT_R8_UINT, D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);
        D3D12_RESOURCE_BARRIER after[] = {Barrier::Transition(m_Map.Get(), source, uav),
                                          Barrier::Transition(m_Decoded.Get(), dest, copy)};
        list->ResourceBarrier(2, after);
        list->CopyBufferRegion(m_Readback.Get(), 0, m_Decoded.Get(), 0, m_Width * m_Height);
        auto reset = Barrier::Transition(m_Decoded.Get(), copy, common);
        list->ResourceBarrier(1, &reset);
    }

    // Nonblocking; pass the fence value signalled AFTER this capture. Don't
    // overwrite this slot until the previous capture has been consumed.
    template <class IsResident = ColdStart>
    HRESULT Collect(ID3D12Fence* fence, UINT64 serial, std::span<Tile> requests, size_t& count,
                    IsResident resident = {}) const
    {
        count = 0;
        if (!m_Readback || !fence || serial == 0)
            return E_INVALIDARG;
        const auto done = fence->GetCompletedValue();
        if (done == UINT64_MAX)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (done < serial)
            return E_PENDING;

        D3D12_RANGE range{0, m_Width * m_Height};
        void* data = nullptr;
        const HRESULT hr = m_Readback->Map(0, &range, &data);
        if (FAILED(hr))
            return hr;
        count = PlanTiles({static_cast<const uint8_t*>(data), range.End}, m_Width, m_Height, m_FirstPinned,
                          requests, resident);
        D3D12_RANGE empty{};
        m_Readback->Unmap(0, &empty);
        return S_OK;
    }

  private:
    Microsoft::WRL::ComPtr<ID3D12Resource> m_Map, m_Decoded, m_Readback;
    UINT m_Width = 0, m_Height = 0, m_FirstPinned = 0;
};
} // namespace SamplerFeedback

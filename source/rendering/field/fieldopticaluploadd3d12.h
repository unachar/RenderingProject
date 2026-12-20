#pragma once

#include "fieldopticaltexture.h"

#include <d3d12.h>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace UnifiedField::FieldOpticalUploadD3D12
{
    using FieldOpticalTexture::PackedTexture;

    // Texture3D<float4>: linear emitted radiance/metre in RGB, extinction/metre in A.
    inline constexpr DXGI_FORMAT Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    inline constexpr std::size_t TexelBytes = sizeof(FieldOpticalTexture::Texel);
    static_assert(TexelBytes == 8 && std::is_trivially_copyable_v<FieldOpticalTexture::Texel>);
    inline constexpr UINT MaxNodes = FieldOpticalTexture::MaxNodes;
    inline constexpr UINT MaxRowPitch = ((MaxNodes * TexelBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1)
        / D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    inline constexpr UINT64 MaxStagingBytes = UINT64(MaxRowPitch) * MaxNodes * MaxNodes;
    inline constexpr auto ShaderRead = static_cast<D3D12_RESOURCE_STATES>(
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    enum class Status
    {
        Ok, InvalidArgument, DeviceRemoved, DeviceMismatch, InvalidPayload, InvalidResource,
        InvalidFootprint, InvalidStaging
    };

    struct Footprint
    {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed{};
        UINT64 bytes = 0;
    };

    // mapped points at the start of this slice, NOT at the buffer base.
    // The CPU pointer and GPU byte offset identify the same range of the
    // caller's mapped UPLOAD buffer. This range must not alias PackedTexture.
    struct UploadSlice
    {
        ID3D12Resource* resource = nullptr;
        unsigned char* mapped = nullptr;
        std::size_t bytes = 0;
        UINT64 offset = 0;
    };

    namespace Detail
    {
        inline bool ValidExtent(UINT64 n) noexcept { return n >= 2 && n <= MaxNodes; }

        inline bool TextureDesc(const D3D12_RESOURCE_DESC& d) noexcept
        {
            return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D &&
                ValidExtent(d.Width) && ValidExtent(d.Height) && ValidExtent(d.DepthOrArraySize) &&
                d.MipLevels == 1 && d.Format == Format && d.SampleDesc.Count == 1 &&
                d.SampleDesc.Quality == 0 && d.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN &&
                d.Flags == D3D12_RESOURCE_FLAG_NONE;
        }

        inline bool UploadBuffer(const D3D12_RESOURCE_DESC& d) noexcept
        {
            return d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && d.Width > 0 &&
                d.Height == 1 && d.DepthOrArraySize == 1 && d.MipLevels == 1 &&
                d.Format == DXGI_FORMAT_UNKNOWN && d.SampleDesc.Count == 1 &&
                d.SampleDesc.Quality == 0 && d.Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR &&
                d.Flags == D3D12_RESOURCE_FLAG_NONE;
        }

        inline bool DeviceMatches(ID3D12DeviceChild* object, ID3D12Device* expected) noexcept
        {
            ID3D12Device* parent = nullptr;
            if (FAILED(object->GetDevice(IID_PPV_ARGS(&parent))) || !parent)
                return false;
            const bool match = parent == expected;
            parent->Release();
            return match;
        }

        inline bool HeapMatches(ID3D12Resource* object, D3D12_HEAP_TYPE type) noexcept
        {
            D3D12_HEAP_PROPERTIES properties{};
            return !FAILED(object->GetHeapProperties(&properties, nullptr)) && properties.Type == type;
        }

        inline void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* texture,
                               D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept
        {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            barrier.Transition = {texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
            list->ResourceBarrier(1, &barrier);
        }
    }

    // Use with a caller-owned DEFAULT resource, initial COPY_DEST state.
    // This does not allocate a texture or descriptor.
    [[nodiscard]] inline Status Describe(const PackedTexture& payload, D3D12_RESOURCE_DESC& out) noexcept
    {
        const auto& n = payload.Layout().nodes;
        if (!Detail::ValidExtent(n[0]) || !Detail::ValidExtent(n[1]) || !Detail::ValidExtent(n[2]) ||
            payload.Bytes() != std::size_t(n[0]) * n[1] * n[2] * TexelBytes)
            return Status::InvalidPayload;

        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        d.Width = n[0];
        d.Height = n[1];
        d.DepthOrArraySize = static_cast<UINT16>(n[2]);
        d.MipLevels = 1;
        d.Format = Format;
        d.SampleDesc = {1, 0};
        d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        d.Flags = D3D12_RESOURCE_FLAG_NONE;
        out = d;
        return Status::Ok;
    }

    // Base-zero copy footprint for one linear RGBA16F mip, including the
    // driver-required row and slice padding. The final row need not have
    // trailing padding. The caller can suballocate this byte count at a
    // 512-byte-aligned offset and retain ownership of that range.
    [[nodiscard]] inline Status Measure(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
                                       Footprint& out) noexcept
    {
        if (!device)
            return Status::InvalidArgument;
        if (FAILED(device->GetDeviceRemovedReason()))
            return Status::DeviceRemoved;
        if (!Detail::TextureDesc(desc))
            return Status::InvalidResource;

        Footprint measured;
        UINT rows = 0;
        UINT64 rowBytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &measured.placed, &rows, &rowBytes, &measured.bytes);
        const auto& fp = measured.placed.Footprint;
        if (measured.placed.Offset != 0 || fp.Format != Format || fp.Width != desc.Width ||
            fp.Height != desc.Height || fp.Depth != desc.DepthOrArraySize || rows != desc.Height ||
            rowBytes != desc.Width * TexelBytes || fp.RowPitch < rowBytes || fp.RowPitch > MaxRowPitch ||
            fp.RowPitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT != 0)
            return Status::InvalidFootprint;

        const UINT64 allRows = UINT64(rows) * fp.Depth;
        const UINT64 lastMeaningfulByteEnd = (allRows - 1) * fp.RowPitch + rowBytes;
        if (measured.bytes < lastMeaningfulByteEnd || measured.bytes > allRows * fp.RowPitch ||
            measured.bytes > MaxStagingBytes)
            return Status::InvalidFootprint;
        out = measured;
        return Status::Ok;
    }

    // DIRECT list only. The caller tracks the actual whole-subresource state
    // 'before' and keeps the list, DEFAULT texture and mapped UPLOAD range
    // alive and exclusive to their appropriate work until its fence retires.
    // UPLOAD buffers stay in GENERIC_READ; this records no transition for
    // them. The destination finishes in ShaderRead. The caller, not this
    // adapter, submits, handles device removal and tracks residency and SRVs.
    // On validation failure neither an upload byte nor a command is written.
    // Ok means *recorded*, not executed or published.
    [[nodiscard]] inline Status StageAndRecord(ID3D12Device* device, ID3D12GraphicsCommandList* list,
        const PackedTexture& payload, const UploadSlice& upload, ID3D12Resource* target,
        D3D12_RESOURCE_STATES before) noexcept
    {
        if (!device || !list || !target || !upload.resource || !upload.mapped || upload.resource == target ||
            list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
            (before != D3D12_RESOURCE_STATE_COMMON && before != D3D12_RESOURCE_STATE_COPY_DEST && before != ShaderRead))
            return Status::InvalidArgument;
        if (FAILED(device->GetDeviceRemovedReason()))
            return Status::DeviceRemoved;
        if (!Detail::DeviceMatches(list, device) || !Detail::DeviceMatches(target, device) ||
            !Detail::DeviceMatches(upload.resource, device))
            return Status::DeviceMismatch;

        D3D12_RESOURCE_DESC expected{};
        if (const auto status = Describe(payload, expected); status != Status::Ok)
            return status;
        const auto destDesc = target->GetDesc();
        const auto uploadDesc = upload.resource->GetDesc();
        if (!Detail::TextureDesc(destDesc) || destDesc.Width != expected.Width || destDesc.Height != expected.Height ||
            destDesc.DepthOrArraySize != expected.DepthOrArraySize || !Detail::UploadBuffer(uploadDesc) ||
            !Detail::HeapMatches(target, D3D12_HEAP_TYPE_DEFAULT) ||
            !Detail::HeapMatches(upload.resource, D3D12_HEAP_TYPE_UPLOAD))
            return Status::InvalidResource;

        Footprint layout;
        if (const auto status = Measure(device, destDesc, layout); status != Status::Ok)
            return status;
        if (upload.offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT != 0 || upload.bytes < layout.bytes ||
            upload.offset > uploadDesc.Width || layout.bytes > uploadDesc.Width - upload.offset)
            return Status::InvalidStaging;

        // RGBA16F words already have Windows-native little-endian order.
        // Write only texels, not inter-row padding or neighbouring leases.
        const auto& fp = layout.placed.Footprint;
        const std::size_t rowBytes = fp.Width * TexelBytes;
        const std::size_t rowCount = std::size_t(fp.Height) * fp.Depth;
        const auto* data = reinterpret_cast<const unsigned char*>(payload.Texels().data());
        if (fp.RowPitch == rowBytes)
        {
            std::memcpy(upload.mapped, data, payload.Bytes());
        }
        else
        {
            for (std::size_t row = 0; row < rowCount; ++row)
                std::memcpy(upload.mapped + row * fp.RowPitch, data + row * rowBytes, rowBytes);
        }

        if (before != D3D12_RESOURCE_STATE_COPY_DEST)
            Detail::Transition(list, target, before, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dest{}, src{};
        dest.pResource = target;
        dest.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dest.SubresourceIndex = 0;
        src.pResource = upload.resource;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = layout.placed;
        src.PlacedFootprint.Offset = upload.offset;
        list->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
        Detail::Transition(list, target, D3D12_RESOURCE_STATE_COPY_DEST, ShaderRead);
        return Status::Ok;
    }
}

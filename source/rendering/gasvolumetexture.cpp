#include "pch.h"
#include "gasvolumetexture.h"
#include "graphicsdevice.h"
#include "renderprofiler.h"
#include "science/matter/gasfield.h"
#include "science/matter/mattersimulation.h"
#include <DirectXPackedVector.h>
#include <array>
#include <cstring>

namespace
{
    constexpr D3D12_RESOURCE_STATES kRead =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    ComPtr<ID3D12Resource> g_Volume;
    std::array<int, 3> g_VolumeCells{};
    DirectX::BoundingBox g_Bounds;

    ComPtr<ID3D12Resource> g_Upload;
    BYTE* g_UploadMapped = nullptr;
    UINT64 g_UploadCapacity = 0;
    UINT64 g_UploadFence = 0;

    // Simulated time of the field state in the texture; a rebuilt field restarts from 0.
    double g_UploadedSeconds = -1.0;
    const Science::GasField* g_UploadedField = nullptr;

    std::vector<float> g_Extinction;

    bool EnsureUploadBuffer(ID3D12Device* device, UINT64 bytes)
    {
        if (g_UploadCapacity >= bytes)
        {
            return true;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        ComPtr<ID3D12Resource> buffer;
        const D3D12_RANGE noRead{0, 0};
        void* mapped = nullptr;
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&buffer))) ||
            FAILED(buffer->Map(0, &noRead, &mapped)))
        {
            return false;
        }
        buffer->SetName(L"Gas Field Extinction Upload");
        if (g_Upload)
        {
            g_Upload->Unmap(0, nullptr);
        }
        g_Upload = std::move(buffer);
        g_UploadMapped = static_cast<BYTE*>(mapped);
        g_UploadCapacity = bytes;
        return true;
    }

    bool EnsureVolume(ID3D12Device* device, const std::array<int, 3>& cells)
    {
        if (g_Volume && g_VolumeCells == cells)
        {
            return true;
        }
        // Frames in flight may still sample the old texture.
        if (g_Volume && !GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        g_Volume.Reset();
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16_FLOAT, cells[0], cells[1],
                                                      static_cast<UINT16>(cells[2]), 1);
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12FixBufferState(&heap, &desc, kRead), nullptr,
                                                   IID_PPV_ARGS(&g_Volume))))
        {
            return false;
        }
        g_Volume->SetName(L"Gas Field Extinction");
        g_VolumeCells = cells;
        return true;
    }
}

bool GasVolumeTexture::Wanted()
{
    const auto* field = Science::MatterSimulation::SceneGasField();
    return field && field->Valid();
}

void GasVolumeTexture::Upload(ID3D12Device* device, ID3D12GraphicsCommandList* commands)
{
    const auto* field = Science::MatterSimulation::SceneGasField();
    if (!field || !field->Valid())
    {
        g_UploadedField = nullptr;
        g_UploadedSeconds = -1.0;
        return;
    }
    const double seconds = field->Diagnostics().SimulatedSeconds;
    const bool changed = field != g_UploadedField || seconds != g_UploadedSeconds;
    if (!device || !commands || !changed || GraphicsDevice::GetCompletedFence() < g_UploadFence)
    {
        return;
    }
    const auto cells = field->Cells();
    if (cells[0] <= 0 || cells[1] <= 0 || cells[2] <= 0 || cells[2] > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION ||
        cells[0] > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION || cells[1] > D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION)
    {
        return;
    }
    const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16_FLOAT, cells[0], cells[1],
                                                  static_cast<UINT16>(cells[2]), 1);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    if (bytes == 0 || bytes == UINT64_MAX || !EnsureUploadBuffer(device, bytes) || !EnsureVolume(device, cells))
    {
        return;
    }

    field->CondensateExtinction(g_Extinction);
    const size_t width = static_cast<size_t>(cells[0]);
    const size_t rows = static_cast<size_t>(cells[1]) * cells[2];
    if (g_Extinction.size() != width * rows)
    {
        return;
    }
    BYTE* destination = g_UploadMapped + layout.Offset;
    for (size_t row = 0; row < rows; ++row)
    {
        auto* texels = reinterpret_cast<DirectX::PackedVector::HALF*>(destination + row * layout.Footprint.RowPitch);
        const float* values = g_Extinction.data() + row * width;
        for (size_t x = 0; x < width; ++x)
        {
            // Clamp to the largest finite half so a dense cell stays opaque instead of becoming infinity.
            texels[x] = DirectX::PackedVector::XMConvertFloatToHalf(std::clamp(values[x], 0.0f, 65504.0f));
        }
    }

    RenderProfiler::ScopedEvent profile("Gas Field Upload", commands);
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(g_Volume.Get(), kRead, D3D12_RESOURCE_STATE_COPY_DEST);
    commands->ResourceBarrier(1, &barrier);
    const CD3DX12_TEXTURE_COPY_LOCATION target(g_Volume.Get(), 0);
    const CD3DX12_TEXTURE_COPY_LOCATION staging(g_Upload.Get(), layout);
    commands->CopyTextureRegion(&target, 0, 0, 0, &staging, nullptr);
    barrier = CD3DX12_RESOURCE_BARRIER::Transition(g_Volume.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kRead);
    commands->ResourceBarrier(1, &barrier);
    g_UploadFence = GraphicsDevice::GetPendingSubmissionFence();
    g_UploadedField = field;
    g_UploadedSeconds = seconds;
    g_Bounds = field->Domain();
}

ID3D12Resource* GasVolumeTexture::Resource()
{
    return g_UploadedField ? g_Volume.Get() : nullptr;
}

const DirectX::BoundingBox& GasVolumeTexture::Bounds()
{
    return g_Bounds;
}

void GasVolumeTexture::Shutdown()
{
    if (g_Upload)
    {
        g_Upload->Unmap(0, nullptr);
    }
    g_Upload.Reset();
    g_UploadMapped = nullptr;
    g_UploadCapacity = 0;
    g_UploadFence = 0;
    g_Volume.Reset();
    g_VolumeCells = {};
    g_UploadedField = nullptr;
    g_UploadedSeconds = -1.0;
    g_Extinction.clear();
}

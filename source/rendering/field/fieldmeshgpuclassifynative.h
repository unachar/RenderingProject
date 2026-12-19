#pragma once

#include "fieldmeshgpuclassifystorage.h"
#include "../editordescriptors.h"
#include "../frameconstants.h"
#include "../gpumemorybudget.h"
#include "../graphicsdevice.h"

#include <cstring>
#include <wrl/client.h>

namespace UnifiedField::FieldMeshGpuStorage
{
    // Deliberately opt-in: no global owner, no rebinding, and no rendering
    // hook. Construct on the render thread, alongside the job slot and PSOs.
    class NativeBackend
    {
    public:
        using Buffer = Microsoft::WRL::ComPtr<ID3D12Resource>;
        using Descriptor = std::shared_ptr<EditorDescriptorLease>;

        NativeBackend() noexcept : m_Device(GraphicsDevice::GetDevice()) {}
        [[nodiscard]] ID3D12Device* Device() const noexcept { return m_Device.Get(); }
        [[nodiscard]] bool Healthy() const noexcept { return m_Device && SUCCEEDED(m_Device->GetDeviceRemovedReason()); }
        [[nodiscard]] ID3D12DescriptorHeap* Heap() const noexcept
        {
            return m_Device.Get() == GraphicsDevice::GetDevice() ? FrameConstants::GetCbvHeap() : nullptr;
        }

        [[nodiscard]] static unsigned DescriptorCapacity() { return EditorDescriptors::Available(); }
        [[nodiscard]] static MemoryWindow Memory() noexcept
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (!GpuMemoryBudget::Adapter ||
                FAILED(GpuMemoryBudget::Adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)) ||
                !info.Budget)
                return {0,false};
            const auto percent = GpuMemoryBudget::Options.Enabled ?
                std::clamp(GpuMemoryBudget::Options.TargetPercent,50u,95u) : 100u;
            const std::uint64_t target = (info.Budget/100u)*percent + ((info.Budget%100u)*percent)/100u;
            return {target > info.CurrentUsage ? target-info.CurrentUsage : 0,true};
        }

        [[nodiscard]] AllocationInfo Query(const BufferSpec& spec) const noexcept
        {
            const auto desc = Describe(spec);
            const auto value = m_Device->GetResourceAllocationInfo(0,1,&desc);
            return {value.SizeInBytes,value.Alignment};
        }

        [[nodiscard]] Buffer MakeBuffer(const BufferSpec& spec) const noexcept
        {
            const auto desc = Describe(spec);
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = spec.heap;
            heap.CreationNodeMask = heap.VisibleNodeMask = 1;
            const auto state = spec.heap == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ :
                spec.heap == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
            Buffer buffer;
            if (FAILED(m_Device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,
                                                          IID_PPV_ARGS(buffer.GetAddressOf()))))
                return {};
            return buffer;
        }

        [[nodiscard]] Descriptor MakeView(const ViewSpec& spec, const Buffer& buffer) const
        {
            if (!Heap())
                return {};
            const auto view = EditorDescriptors::AllocateUnsubmitted();
            if (!view)
                return {};
            if (spec.kind == Pipeline::ViewKind::StructuredSrv)
            {
                D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
                desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
                desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                desc.Format = DXGI_FORMAT_UNKNOWN;
                desc.Buffer.NumElements = spec.count;
                desc.Buffer.StructureByteStride = spec.stride;
                m_Device->CreateShaderResourceView(buffer.Get(),&desc,view->Cpu);
            }
            else
            {
                D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
                desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
                desc.Buffer.NumElements = spec.count;
                desc.Buffer.StructureByteStride = spec.stride;
                const bool raw = spec.kind == Pipeline::ViewKind::RawUav;
                desc.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
                desc.Buffer.Flags = raw ? D3D12_BUFFER_UAV_FLAG_RAW : D3D12_BUFFER_UAV_FLAG_NONE;
                m_Device->CreateUnorderedAccessView(buffer.Get(),nullptr,&desc,view->Cpu);
            }
            return view;
        }

        static ID3D12Resource* Get(const Buffer& buffer) noexcept { return buffer.Get(); }
        static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(const Descriptor& view) noexcept { return view->Gpu; }
        static void MarkReferenced(Descriptor& view) noexcept { view->MarkReferenced(); }

        static bool Write(const Buffer& buffer,const void* source,std::size_t bytes) noexcept
        {
            if (!buffer || !source || bytes != buffer->GetDesc().Width)
                return false;
            const D3D12_RANGE noRead{0,0}, written{0,bytes};
            void* memory = nullptr;
            if (FAILED(buffer->Map(0,&noRead,&memory)))
                return false;
            if (memory)
                std::memcpy(memory,source,bytes);
            buffer->Unmap(0,memory ? &written : &noRead);
            return memory != nullptr;
        }

        static bool Read(const Buffer& buffer,void* destination,std::size_t bytes) noexcept
        {
            if (!buffer || !destination || bytes != buffer->GetDesc().Width)
                return false;
            const D3D12_RANGE readable{0,bytes}, noWrite{0,0};
            void* memory = nullptr;
            if (FAILED(buffer->Map(0,&readable,&memory)))
                return false;
            if (memory)
                std::memcpy(destination,memory,bytes);
            buffer->Unmap(0,&noWrite);
            return memory != nullptr;
        }

    private:
        static D3D12_RESOURCE_DESC Describe(const BufferSpec& spec) noexcept
        {
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = spec.bytes;
            desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            desc.Flags = spec.flags;
            return desc;
        }

        Microsoft::WRL::ComPtr<ID3D12Device> m_Device;
    };
}

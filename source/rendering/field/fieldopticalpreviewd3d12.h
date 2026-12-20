#pragma once

#include "pch.h"
#include "fieldopticalpreviewjob.h"
#include "fieldopticaluploadd3d12.h"
#include "../editordescriptors.h"
#include "../frameconstants.h"
#include "../persistentpsocache.h"

#include <algorithm>
#include <memory>

namespace UnifiedField::FieldOpticalPreviewD3D12
{
    namespace Job = FieldOpticalPreviewJob;
    namespace Upload = FieldOpticalUploadD3D12;

    struct Config
    {
        ID3D12Device* device = nullptr;
        ID3D12DescriptorHeap* editorHeap = nullptr;
        // Verified bytecode of UnifiedFieldOpticalFroxelPreviewCS.hlsl:
        // Preview (cs_6_0) only. Compiled/loaded by the host off its hot path.
        D3D12_SHADER_BYTECODE shader{};
        // Caller-observed headroom or a conservative explicit reservation.
        // Zero means no room. The owner's fixed combined cap also applies.
        UINT64 physicalHeadroom = 0;
        // Optional, independently loaded SparseV1 artifact. Never try to
        // create its PSO against the old root or fall back to source compilation.
        D3D12_SHADER_BYTECODE sparseShader{};
    };

    namespace Detail
    {
        using Microsoft::WRL::ComPtr;

        struct Resources
        {
            ComPtr<ID3D12Device> device;
            ComPtr<ID3D12DescriptorHeap> heap;
            ComPtr<ID3D12RootSignature> root;
            ComPtr<ID3D12PipelineState> pipeline;
            ComPtr<ID3D12RootSignature> sparseRoot;
            ComPtr<ID3D12PipelineState> sparsePipeline;
            ComPtr<ID3D12Resource> optical, output, upload, readback;
            std::shared_ptr<EditorDescriptorLease> srv, uav;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            unsigned char* mappedUpload = nullptr;
            const unsigned char* mappedReadback = nullptr;
            ~Resources()
            {
                const D3D12_RANGE noWrite{0,0};
                if (mappedReadback) readback->Unmap(0, &noWrite);
                if (mappedUpload) upload->Unmap(0, nullptr);
            }
        };

        inline bool Supports(ID3D12Device* device) noexcept
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support{Upload::Format, D3D12_FORMAT_SUPPORT1_NONE,
                                                      D3D12_FORMAT_SUPPORT2_NONE};
            constexpr auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_TEXTURE3D |
                D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
            return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
                (support.Support1 & required) == required &&
                (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
        }

        inline bool MakePipeline(Resources& r, D3D12_SHADER_BYTECODE shader, bool sparse = false)
        {
            CD3DX12_DESCRIPTOR_RANGE viewRanges[2];
            viewRanges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
            viewRanges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
            CD3DX12_ROOT_PARAMETER roots[4];
            roots[0].InitAsConstants(sizeof(Job::Constants) / sizeof(std::uint32_t), 0);
            roots[1].InitAsDescriptorTable(1, &viewRanges[0]);
            roots[2].InitAsDescriptorTable(1, &viewRanges[1]);
            if (sparse)
                roots[3].InitAsConstants(sizeof(Job::SparseConstants) / sizeof(std::uint32_t), 1);
            const auto linear = CD3DX12_STATIC_SAMPLER_DESC(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
            const CD3DX12_ROOT_SIGNATURE_DESC spec(sparse ? 4u : 3u, roots, 1, &linear);
            ComPtr<ID3DBlob> serialized;
            ComPtr<ID3D12RootSignature> root;
            if (FAILED(D3D12SerializeRootSignature(&spec, D3D_ROOT_SIGNATURE_VERSION_1,
                                                   serialized.GetAddressOf(), nullptr)) || !serialized ||
                FAILED(PersistentPsoCache::CreateRootSignature(r.device.Get(), 0, serialized->GetBufferPointer(),
                       serialized->GetBufferSize(), IID_PPV_ARGS(root.GetAddressOf()))) || !root)
                return false;
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = root.Get();
            desc.CS = shader;
            ComPtr<ID3D12PipelineState> pso;
            if (FAILED(PersistentPsoCache::Compute(r.device.Get(), desc, pso)) || !pso)
                return false;
            if (sparse)
            {
                r.sparseRoot = std::move(root);
                r.sparsePipeline = std::move(pso);
            }
            else
            {
                r.root = std::move(root);
                r.pipeline = std::move(pso);
            }
            return true;
        }

        inline bool MakeResource(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE heapType,
                                 D3D12_RESOURCE_STATES initial, ComPtr<ID3D12Resource>& out) noexcept
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(heapType);
            return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial, nullptr,
                                                               IID_PPV_ARGS(out.GetAddressOf()))) && out;
        }

        inline bool OutputFootprint(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
                                    D3D12_PLACED_SUBRESOURCE_FOOTPRINT& out) noexcept
        {
            UINT rows = 0;
            UINT64 rowBytes = 0, bytes = 0;
            device->GetCopyableFootprints(&desc, 0, 1, 0, &out, &rows, &rowBytes, &bytes);
            const auto& f = out.Footprint;
            // Full staging is exactly 128x80x8; a cropped CopyTextureRegion
            // writes only the current preview rectangle into these rows.
            return out.Offset == 0 && f.Format == Upload::Format && f.Width == Job::MaxWidth &&
                f.Height == Job::MaxHeight && f.Depth == 1 && f.RowPitch == Job::ReadbackPitch &&
                rows == Job::MaxHeight && rowBytes == Job::ReadbackPitch && bytes == Job::ReadbackBytes;
        }

        inline bool MapResources(Resources& r) noexcept
        {
            const D3D12_RANGE noRead{0,0}, canRead{0,Job::ReadbackBytes};
            void* mapped = nullptr;
            if (FAILED(r.upload->Map(0, &noRead, &mapped)))
                return false;
            if (!mapped)
            {
                r.upload->Unmap(0, &noRead);
                return false;
            }
            r.mappedUpload = static_cast<unsigned char*>(mapped);
            mapped = nullptr;
            if (FAILED(r.readback->Map(0, &canRead, &mapped)))
                return false;
            if (!mapped)
            {
                r.readback->Unmap(0, &noRead);
                return false;
            }
            r.mappedReadback = static_cast<const unsigned char*>(mapped);
            return true;
        }

        inline bool MakeViews(Resources& r)
        {
            r.srv = EditorDescriptors::AllocateUnsubmitted();
            r.uav = EditorDescriptors::AllocateUnsubmitted();
            if (!r.srv || !r.uav || !r.srv->Gpu.ptr || !r.uav->Gpu.ptr ||
                !r.srv->Cpu.ptr || !r.uav->Cpu.ptr || r.srv->Gpu.ptr == r.uav->Gpu.ptr)
                return false;
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = Upload::Format;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture3D.MipLevels = 1;
            r.device->CreateShaderResourceView(r.optical.Get(), &srv, r.srv->Cpu);
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = Upload::Format;
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            r.device->CreateUnorderedAccessView(r.output.Get(), nullptr, &uav, r.uav->Cpu);
            return true;
        }

        class Backend
        {
          public:
            using Storage = std::unique_ptr<Resources>;
            using Config = FieldOpticalPreviewD3D12::Config;
            using Commands = ID3D12GraphicsCommandList*;

            static Job::Status Init(Storage& storage, const Config& c)
            {
                auto* const device = c.device;
                if (!device || !c.editorHeap || c.editorHeap != FrameConstants::GetCbvHeap() ||
                    !Upload::Detail::DeviceMatches(c.editorHeap, device))
                    return Job::Status::Unsupported;
                if (FAILED(device->GetDeviceRemovedReason()))
                    return Job::Status::DeviceLost;
                if (!Supports(device))
                    return Job::Status::Unsupported;
                if (!c.shader.pShaderBytecode || !c.shader.BytecodeLength)
                    return Job::Status::MissingPipeline;

                const auto heapDesc = c.editorHeap->GetDesc();
                if (heapDesc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
                    (heapDesc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0 ||
                    EditorDescriptors::Available() < 2)
                    return Job::Status::DescriptorUnavailable;

                const auto optical = CD3DX12_RESOURCE_DESC::Tex3D(Upload::Format, Job::Nodes, Job::Nodes, Job::Nodes, 1);
                const auto display = CD3DX12_RESOURCE_DESC::Tex2D(Upload::Format, Job::MaxWidth, Job::MaxHeight,
                    1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                const auto upload = CD3DX12_RESOURCE_DESC::Buffer(Job::UploadBytes);
                const auto readback = CD3DX12_RESOURCE_DESC::Buffer(Job::ReadbackBytes);
                UINT64 remaining = (std::min)(c.physicalHeadroom, Job::HardPhysicalBytes);
                for (const auto* desc : {&optical,&display,&upload,&readback})
                {
                    const auto charged = device->GetResourceAllocationInfo(0, 1, desc);
                    if (!charged.Alignment || !charged.SizeInBytes || charged.SizeInBytes > remaining)
                        return Job::Status::BudgetExceeded;
                    remaining -= charged.SizeInBytes;
                }
                try
                {
                    auto next = std::make_unique<Resources>();
                    next->device = device;
                    next->heap = c.editorHeap;
                    Upload::Footprint opticalCopy;
                    if (Upload::Measure(device, optical, opticalCopy) != Upload::Status::Ok ||
                        opticalCopy.bytes != Job::UploadBytes || !OutputFootprint(device, display, next->footprint))
                        return Job::Status::AllocationFailed;
                    if (!MakePipeline(*next, c.shader))
                        return Job::Status::MissingPipeline;
                    // Sparse uses the same four allocations and two views.
                    // No additional resource is charged against the fixed cap.
                    if (c.sparseShader.pShaderBytecode && c.sparseShader.BytecodeLength)
                    {
                        try { (void)MakePipeline(*next,c.sparseShader,true); }
                        catch (...) {} // Preserve the verified dense pair.
                    }
                    if (!MakeResource(device, optical, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST,
                                      next->optical) ||
                        !MakeResource(device, display, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                      next->output) ||
                        !MakeResource(device, upload, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                      next->upload) ||
                        !MakeResource(device, readback, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                      next->readback) || !MapResources(*next))
                        return Job::Status::AllocationFailed;
                    if (!MakeViews(*next))
                        return Job::Status::DescriptorUnavailable;
                    if (FAILED(device->GetDeviceRemovedReason()))
                        return Job::Status::DeviceLost;
                    storage = std::move(next);
                    return Job::Status::Ready;
                }
                catch (...) { return Job::Status::AllocationFailed; }
            }

            static bool Healthy(const Storage& r) noexcept
            {
                return r && SUCCEEDED(r->device->GetDeviceRemovedReason());
            }

            static Job::Status Record(const Storage& r, Commands list, const Job::PackedTexture& packed,
                                      const Job::Constants& constants, bool uploadNew, bool first) noexcept
            {
                return RecordPass(r,list,packed,constants,nullptr,uploadNew,first);
            }

            static Job::Status RecordWithProof(const Storage& r,Commands list,const Job::PackedTexture& packed,
                                               const Job::Constants& constants,const Job::SparseConstants& sparse,
                                               bool uploadNew,bool first) noexcept
            {
                return RecordPass(r,list,packed,constants,&sparse,uploadNew,first);
            }

          private:
            static Job::Status RecordPass(const Storage& r,Commands list,const Job::PackedTexture& packed,
                                          const Job::Constants& constants,const Job::SparseConstants* proof,
                                          bool uploadNew,bool first) noexcept
            {
                // Root signature requires the caller's already-bound engine
                // descriptor heap. No SetDescriptorHeaps or unrelated context
                // edits are performed; caller rebinds its next PSO/root normally.
                const UINT w = constants.extentSteps[0], h = constants.extentSteps[1];
                if (!r || !list || !w || w > Job::MaxWidth || !h || h > Job::MaxHeight ||
                    (first && !uploadNew) || r->heap.Get() != FrameConstants::GetCbvHeap() ||
                    list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
                    !Upload::Detail::DeviceMatches(list, r->device.Get()))
                    return Job::Status::RecordFailed;
                if (!Healthy(r))
                    return Job::Status::DeviceLost;

                const bool sparse = r->sparseRoot && r->sparsePipeline && proof && proof->Usable(constants);
                if (uploadNew)
                {
                    const Upload::UploadSlice slice{r->upload.Get(), r->mappedUpload, Job::UploadBytes, 0};
                    const auto before = first ? D3D12_RESOURCE_STATE_COPY_DEST : Upload::ShaderRead;
                    // StageAndRecord validates everything before writing any
                    // data. After this succeeds, the rest of recording cannot
                    // fail synchronously; a device error is handled on Poll.
                    if (Upload::StageAndRecord(r->device.Get(), list, packed, slice, r->optical.Get(),
                                               before) != Upload::Status::Ok)
                        return Job::Status::RecordFailed;
                }

                r->srv->MarkReferenced();
                r->uav->MarkReferenced();
                Upload::Detail::Transition(list, r->output.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                Job::BindPass(list,sparse ? r->sparseRoot.Get() : r->root.Get(),
                    sparse ? r->sparsePipeline.Get() : r->pipeline.Get(),
                    r->srv->Gpu,r->uav->Gpu,constants,sparse ? proof : nullptr);
                list->Dispatch((w * h + Job::Threads - 1) / Job::Threads, 1, 1);
                Upload::Detail::Transition(list, r->output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                           D3D12_RESOURCE_STATE_COPY_SOURCE);

                D3D12_TEXTURE_COPY_LOCATION from{}, to{};
                from.pResource = r->output.Get();
                from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                from.SubresourceIndex = 0;
                to.pResource = r->readback.Get();
                to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                to.PlacedFootprint = r->footprint;
                const D3D12_BOX active{0, 0, 0, w, h, 1};
                list->CopyTextureRegion(&to, 0, 0, 0, &from, &active);
                return Job::Status::Recorded;
            }

          public:
            static Job::ReadbackView View(const Storage& r) noexcept
            {
                return {r->mappedReadback, Job::ReadbackBytes}; // Poll verified the actual submission fence.
            }
        };
    }

    // Opt-in owner; no global instance, shader compilation, rendering hook,
    // fence wait, or NVIDIA dependency. Use the same owner across frames.
    using Owner = Job::Owner<Detail::Backend>;
}

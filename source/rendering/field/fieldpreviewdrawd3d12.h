#pragma once

#include <d3d12.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

namespace UnifiedField::FieldPreviewDrawD3D12
{
    inline constexpr UINT TargetCount=6;
    // Native GBuffer attachment ordering; types match RendererState.
    inline constexpr std::array<DXGI_FORMAT,TargetCount> TargetFormats{
        DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_FLOAT,
        DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT};
    inline constexpr DXGI_FORMAT DepthFormat=DXGI_FORMAT_D32_FLOAT;
    inline constexpr UINT SphereStride=48;
    inline constexpr UINT ConstantsRoot=0, SphereTableRoot=1;

    struct Constants
    {
        // Upload the three transposed CPU row matrices, as for normal camera constants.
        float view[16], projection[16], inverseViewProjection[16];
        float viewport[4], albedoDepthError[4], materialAO[4], emissionAndRange[4], shadow[4], sphereTolerance[4];
        UINT sphereProgram[4];
    };
    static_assert(sizeof(Constants)==304 && std::is_trivially_copyable_v<Constants>);
    inline constexpr UINT ConstantAllocation=(sizeof(Constants)+D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT-1u) &
        ~(D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT-1u);

    struct ColorView
    {
        ID3D12Resource* resource=nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE handle{};
        D3D12_RENDER_TARGET_VIEW_DESC view{};
    };

    struct DepthView
    {
        ID3D12Resource* resource=nullptr;
        D3D12_CPU_DESCRIPTOR_HANDLE handle{};
        D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    };

    struct SphereBinding
    {
        ID3D12DescriptorHeap* heap=nullptr;
        ID3D12Resource* resource=nullptr;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        UINT slot=0;
        UINT programFirst=0; // Same SRV-relative first index stored in b0.
        UINT programCount=1;
    };

    struct CameraBinding
    {
        ID3D12Resource* upload=nullptr;
        UINT64 byteOffset=0;
    };

    struct PipelineBinding
    {
        ID3D12RootSignature* root=nullptr;
        ID3D12PipelineState* pso=nullptr;
        // Metadata of this actual PSO. The native interface cannot recover it.
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC* creation=nullptr;
    };

    struct BorrowedFrame
    {
        bool developerEnabled=false;
        ID3D12Device* device=nullptr;
        ID3D12GraphicsCommandList* list=nullptr;
        PipelineBinding pipeline;
        CameraBinding camera;
        SphereBinding spheres;
        std::array<ColorView,TargetCount> targets;
        DepthView depth;
        D3D12_VIEWPORT viewport{};
        D3D12_RECT scissor{};
    };

    enum class Status { Disabled, Invalid, Recorded };

    namespace Detail
    {
        inline bool DeviceMatches(ID3D12DeviceChild* child,ID3D12Device* device) noexcept
        {
            if(!child)
                return false;
            ID3D12Device* parent=nullptr;
            if(FAILED(child->GetDevice(IID_PPV_ARGS(&parent))) || !parent)
                return false;
            const bool matches=parent==device;
            parent->Release();
            return matches;
        }

        inline bool Pipeline(const PipelineBinding& b) noexcept
        {
            if(!b.root || !b.pso || !b.creation)
                return false;
            const auto& p=*b.creation;
            if(p.pRootSignature!=b.root || p.InputLayout.NumElements || p.StreamOutput.NumEntries ||
               p.StreamOutput.NumStrides || p.PrimitiveTopologyType!=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE ||
               p.NumRenderTargets!=TargetCount || p.DSVFormat!=DepthFormat || p.SampleDesc.Count!=1 ||
               p.SampleDesc.Quality!=0 || p.SampleMask!=(std::numeric_limits<UINT>::max)() ||
               !p.DepthStencilState.DepthEnable || p.DepthStencilState.DepthWriteMask!=D3D12_DEPTH_WRITE_MASK_ALL ||
               p.DepthStencilState.DepthFunc!=D3D12_COMPARISON_FUNC_GREATER || p.DepthStencilState.StencilEnable ||
               p.RasterizerState.FillMode!=D3D12_FILL_MODE_SOLID || p.RasterizerState.CullMode!=D3D12_CULL_MODE_NONE ||
               !p.RasterizerState.DepthClipEnable || p.BlendState.AlphaToCoverageEnable)
                return false;
            for(UINT i=0;i<TargetCount;++i)
            {
                const auto& blend=p.BlendState.RenderTarget[p.BlendState.IndependentBlendEnable?i:0];
                if(p.RTVFormats[i]!=TargetFormats[i] || blend.BlendEnable || blend.LogicOpEnable ||
                   blend.RenderTargetWriteMask!=D3D12_COLOR_WRITE_ENABLE_ALL)
                    return false;
            }
            return true;
        }

        inline bool PlainBuffer(const D3D12_RESOURCE_DESC& d) noexcept
        {
            return d.Dimension==D3D12_RESOURCE_DIMENSION_BUFFER && d.Width>0 && d.Height==1 &&
                d.DepthOrArraySize==1 && d.MipLevels==1 && d.Format==DXGI_FORMAT_UNKNOWN &&
                d.SampleDesc.Count==1 && d.SampleDesc.Quality==0;
        }

        inline bool Camera(const CameraBinding& b,D3D12_GPU_VIRTUAL_ADDRESS& address) noexcept
        {
            const auto desc=b.upload->GetDesc();
            D3D12_HEAP_PROPERTIES props{};
            constexpr UINT align=D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
            if(!PlainBuffer(desc) || FAILED(b.upload->GetHeapProperties(&props,nullptr)) || props.Type!=D3D12_HEAP_TYPE_UPLOAD ||
               b.byteOffset%align!=0 || b.byteOffset>desc.Width || ConstantAllocation>desc.Width-b.byteOffset)
                return false;
            const auto base=b.upload->GetGPUVirtualAddress();
            if(!base || base%align!=0 || b.byteOffset>(std::numeric_limits<D3D12_GPU_VIRTUAL_ADDRESS>::max)()-base)
                return false;
            address=base+b.byteOffset;
            return true;
        }

        inline bool Sphere(ID3D12Device* device,const SphereBinding& b,D3D12_GPU_DESCRIPTOR_HANDLE& handle) noexcept
        {
            const auto desc=b.resource->GetDesc();
            const auto heap=b.heap->GetDesc();
            const auto& view=b.view;
            if(!PlainBuffer(desc) || (desc.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)!=0 ||
               heap.Type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
               (heap.Flags&D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)==0 || b.slot>=heap.NumDescriptors ||
               view.ViewDimension!=D3D12_SRV_DIMENSION_BUFFER || view.Format!=DXGI_FORMAT_UNKNOWN ||
               view.Shader4ComponentMapping!=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING ||
               view.Buffer.Flags!=D3D12_BUFFER_SRV_FLAG_NONE || view.Buffer.StructureByteStride!=SphereStride ||
               !view.Buffer.NumElements || b.programCount!=1 || b.programFirst>=view.Buffer.NumElements)
                return false;
            const auto poolSize=desc.Width/SphereStride;
            if(view.Buffer.FirstElement>poolSize || view.Buffer.NumElements>poolSize-view.Buffer.FirstElement)
                return false;
            const auto start=b.heap->GetGPUDescriptorHandleForHeapStart().ptr;
            const auto increment=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            if(!start || !increment)
                return false;
            const UINT64 offset=UINT64(b.slot)*increment;
            if(offset>(std::numeric_limits<UINT64>::max)()-start)
                return false;
            handle.ptr=start+offset;
            return true;
        }

        inline bool Texture(const D3D12_RESOURCE_DESC& d,UINT width,UINT height) noexcept
        {
            return d.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Width==width && d.Height==height &&
                   d.DepthOrArraySize==1 && d.MipLevels==1 && d.SampleDesc.Count==1 && d.SampleDesc.Quality==0;
        }

        inline bool Dimensions(const BorrowedFrame& f,UINT& width,UINT& height) noexcept
        {
            const auto d=f.targets[0].resource->GetDesc();
            // The current ScenePasses route owns one full, origin-zero internal viewport.
            // Reject an unrelated viewport/subresource instead of rebinding the wrong scene.
            if(!d.Width || d.Width>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || !d.Height ||
               d.Height>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || f.viewport.TopLeftX!=0.0f || f.viewport.TopLeftY!=0.0f ||
               f.viewport.Width!=float(d.Width) || f.viewport.Height!=float(d.Height) ||
               f.viewport.MinDepth!=0.0f || f.viewport.MaxDepth!=1.0f || f.scissor.left!=0 || f.scissor.top!=0 ||
               f.scissor.right!=static_cast<LONG>(d.Width) || f.scissor.bottom!=static_cast<LONG>(d.Height))
                return false;
            width=static_cast<UINT>(d.Width);
            height=d.Height;
            return true;
        }

        inline bool Targets(const BorrowedFrame& f) noexcept
        {
            UINT width=0,height=0;
            if(!Dimensions(f,width,height))
                return false;
            for(UINT i=0;i<TargetCount;++i)
            {
                const auto& target=f.targets[i];
                const auto desc=target.resource->GetDesc();
                if(!target.handle.ptr || target.resource==f.depth.resource || target.handle.ptr==f.depth.handle.ptr ||
                   target.resource==f.spheres.resource || target.resource==f.camera.upload ||
                   !Texture(desc,width,height) || desc.Format!=TargetFormats[i] ||
                   (desc.Flags&D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)==0 ||
                   target.view.ViewDimension!=D3D12_RTV_DIMENSION_TEXTURE2D || target.view.Format!=TargetFormats[i] ||
                   target.view.Texture2D.MipSlice!=0 || target.view.Texture2D.PlaneSlice!=0)
                    return false;
                for(UINT earlier=0;earlier<i;++earlier)
                    if(target.resource==f.targets[earlier].resource || target.handle.ptr==f.targets[earlier].handle.ptr)
                        return false;
            }
            const auto d=f.depth.resource->GetDesc();
            return f.depth.handle.ptr && Texture(d,width,height) && d.Format==DXGI_FORMAT_R32_TYPELESS &&
                   (d.Flags&D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)!=0 && f.depth.resource!=f.camera.upload &&
                   f.depth.resource!=f.spheres.resource && f.depth.view.Format==DepthFormat &&
                   f.depth.view.ViewDimension==D3D12_DSV_DIMENSION_TEXTURE2D &&
                   f.depth.view.Flags==D3D12_DSV_FLAG_NONE && f.depth.view.Texture2D.MipSlice==0;
        }

        inline D3D12_RESOURCE_BARRIER Barrier(ID3D12Resource* resource,D3D12_RESOURCE_STATES after) noexcept
        {
            D3D12_RESOURCE_BARRIER b{};
            b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition={resource,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,after};
            return b;
        }
    }

    // Record only after opaque ScenePasses (both deferred modes), before Velocity.
    // ScenePasses owns actual resource state and descriptors: all seven outputs start
    // and finish in PIXEL_SHADER_RESOURCE; sphere SRV and CB are already shader-readable.
    // Caller owns exclusive lifetime until the submit fence and ensures no distinct
    // resources are overlapping aliases on a placed heap. D3D12 cannot introspect a
    // descriptor to recover its view/resource; handle/metadata provenance is caller-owned.
    // Root must expose b0 as root CBV and one t0 table, indices ConstantsRoot/SphereTableRoot.
    // No allocations, resets, clears, copies or submit. Unbind OM before transitioning
    // back. The following pass owns rebinding viewport/root/heap/PSO/IA.
    [[nodiscard]] inline Status TryRecord(const BorrowedFrame& f) noexcept
    {
        if(!f.developerEnabled)
            return Status::Disabled;
        if(!f.device || !f.list || f.list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT ||
           FAILED(f.device->GetDeviceRemovedReason()) || !Detail::Pipeline(f.pipeline) ||
           !Detail::DeviceMatches(f.list,f.device) || !Detail::DeviceMatches(f.pipeline.root,f.device) ||
           !Detail::DeviceMatches(f.pipeline.pso,f.device) || !Detail::DeviceMatches(f.camera.upload,f.device) ||
           !Detail::DeviceMatches(f.spheres.heap,f.device) || !Detail::DeviceMatches(f.spheres.resource,f.device) ||
           !Detail::DeviceMatches(f.depth.resource,f.device) || f.camera.upload==f.spheres.resource)
            return Status::Invalid;
        for(const auto& target:f.targets)
            if(!Detail::DeviceMatches(target.resource,f.device))
                return Status::Invalid;
        D3D12_GPU_VIRTUAL_ADDRESS cbv=0;
        D3D12_GPU_DESCRIPTOR_HANDLE srv{};
        if(!Detail::Camera(f.camera,cbv) || !Detail::Sphere(f.device,f.spheres,srv) || !Detail::Targets(f))
            return Status::Invalid;

        std::array<D3D12_RESOURCE_BARRIER,TargetCount+1> begin{},end{};
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE,TargetCount> rtvs{};
        for(UINT i=0;i<TargetCount;++i)
        {
            begin[i]=Detail::Barrier(f.targets[i].resource,D3D12_RESOURCE_STATE_RENDER_TARGET);
            rtvs[i]=f.targets[i].handle;
        }
        begin[TargetCount]=Detail::Barrier(f.depth.resource,D3D12_RESOURCE_STATE_DEPTH_WRITE);
        for(UINT i=0;i<=TargetCount;++i)
        {
            end[i]=begin[i];
            end[i].Transition.StateBefore=begin[i].Transition.StateAfter;
            end[i].Transition.StateAfter=begin[i].Transition.StateBefore;
        }

        f.list->ResourceBarrier(TargetCount+1,begin.data());
        f.list->SetPipelineState(f.pipeline.pso);
        f.list->SetGraphicsRootSignature(f.pipeline.root);
        ID3D12DescriptorHeap* heaps[]={f.spheres.heap};
        f.list->SetDescriptorHeaps(1,heaps);
        f.list->SetGraphicsRootConstantBufferView(ConstantsRoot,cbv);
        f.list->SetGraphicsRootDescriptorTable(SphereTableRoot,srv);
        f.list->RSSetViewports(1,&f.viewport);
        f.list->RSSetScissorRects(1,&f.scissor);
        f.list->OMSetRenderTargets(TargetCount,rtvs.data(),FALSE,&f.depth.handle);
        f.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        f.list->DrawInstanced(3,1,0,0);
        f.list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
        f.list->ResourceBarrier(TargetCount+1,end.data());
        return Status::Recorded;
    }
}

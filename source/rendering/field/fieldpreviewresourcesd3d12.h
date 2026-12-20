#pragma once

#include "pch.h"
#include "fieldpreviewresources.h"
#include "../editordescriptors.h"
#include "../frameconstants.h"
#include "../graphicsdevice.h"
#include "../persistentpsocache.h"

#include <cstddef>
#include <cstring>

namespace UnifiedField::FieldPreviewResourcesD3D12
{
    namespace Detail
    {
        class NativeResources final
        {
          public:
            static constexpr UINT FrameCount=RendererState::g_kFRAME_COUNT;

            static ID3D12Device* CurrentDevice() noexcept { return GraphicsDevice::GetDevice(); }
            static ID3D12GraphicsCommandList* CurrentList() noexcept { return GraphicsDevice::GetCommandList(); }
            static ID3D12DescriptorHeap* CurrentHeap() noexcept { return FrameConstants::GetCbvHeap(); }
            static UINT FrameIndex() noexcept { return GraphicsDevice::GetFrameIndex(); }
            static UINT64 PendingFence() noexcept { return GraphicsDevice::GetPendingSubmissionFence(); }
            static UINT64 CompletedFence() noexcept { return GraphicsDevice::GetCompletedFence(); }

            NativeResources()=default;
            NativeResources(const NativeResources&)=delete;
            NativeResources& operator=(const NativeResources&)=delete;

            ~NativeResources()
            {
                if(m_CameraMap)
                    m_Camera->Unmap(0,nullptr);
                if(m_SphereMap)
                    m_Spheres->Unmap(0,nullptr);
            }

            [[nodiscard]] bool Init()
            {
                m_Device=CurrentDevice();
                m_Heap=CurrentHeap();
                if(!m_Device || !m_Heap || FAILED(m_Device->GetDeviceRemovedReason()))
                    return false;
                const auto heapDesc=m_Heap->GetDesc();
                if(heapDesc.Type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
                   (heapDesc.Flags&D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)==0 ||
                   heapDesc.NumDescriptors<FrameCount || EditorDescriptors::Available()<FrameCount)
                    return false;

                if(!CreatePipeline() ||
                   !CreateUpload(UINT64(FrameCount)*Draw::ConstantAllocation,m_Camera,m_CameraMap) ||
                   !CreateUpload(UINT64(FrameCount)*Draw::SphereStride,m_Spheres,m_SphereMap))
                    return false;

                for(UINT i=0;i<FrameCount;++i)
                {
                    auto lease=EditorDescriptors::AllocateUnsubmitted();
                    if(!lease || lease->Index>=heapDesc.NumDescriptors || !lease->Cpu.ptr || !lease->Gpu.ptr)
                        return false;
                    const auto view=MakeSphereView(i);
                    m_Device->CreateShaderResourceView(m_Spheres.Get(),&view,lease->Cpu);
                    m_Descriptors[i]=std::move(lease);
                }
                return SUCCEEDED(m_Device->GetDeviceRemovedReason());
            }

            [[nodiscard]] ID3D12Device* Device() const noexcept { return m_Device.Get(); }
            [[nodiscard]] ID3D12DescriptorHeap* Heap() const noexcept { return m_Heap.Get(); }

            [[nodiscard]] Draw::PipelineBinding Pipeline() noexcept
            {
                return {m_Root.Get(),m_Pso.Get(),&m_Pipeline};
            }

            [[nodiscard]] Draw::CameraBinding Camera(UINT slot) noexcept
            {
                return {m_Camera.Get(),UINT64(slot)*Draw::ConstantAllocation};
            }

            [[nodiscard]] Draw::SphereBinding Spheres(UINT slot) noexcept
            {
                return {m_Heap.Get(),m_Spheres.Get(),MakeSphereView(slot),m_Descriptors[slot]->Index,0,1};
            }

            void Write(UINT slot,const Draw::Constants& camera,const FieldGraph::PackedNode& node) noexcept
            {
                std::memcpy(m_CameraMap+std::size_t(slot)*Draw::ConstantAllocation,&camera,sizeof(camera));
                std::memcpy(m_SphereMap+std::size_t(slot)*Draw::SphereStride,&node,sizeof(node));
            }

            void MarkReferenced(UINT slot) noexcept { m_Descriptors[slot]->MarkReferenced(); }

          private:
            [[nodiscard]] bool CreatePipeline()
            {
                // Require the build artifacts for the reviewed entry points.
                // Do not runtime-compile or fall back to a same-name shader.
                if(FAILED(D3DReadFileToBlob(L"shader/hlsl/build/postProcessVS.cso",&m_Vs)) ||
                   FAILED(D3DReadFileToBlob(L"shader/hlsl/build/UnifiedFieldSphereGBufferPS.main.cso",&m_Ps)) ||
                   !m_Vs || !m_Ps || !m_Vs->GetBufferSize() || !m_Ps->GetBufferSize())
                    return false;

                D3D12_DESCRIPTOR_RANGE range{};
                range.RangeType=D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                range.NumDescriptors=1;
                range.BaseShaderRegister=0;
                range.RegisterSpace=0;
                range.OffsetInDescriptorsFromTableStart=0;
                std::array<D3D12_ROOT_PARAMETER,2> params{};
                auto& camera=params[Draw::ConstantsRoot];
                camera.ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
                camera.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
                camera.Descriptor={0,0};
                auto& sphere=params[Draw::SphereTableRoot];
                sphere.ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                sphere.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
                sphere.DescriptorTable={1,&range};

                D3D12_ROOT_SIGNATURE_DESC rootDesc{};
                rootDesc.NumParameters=static_cast<UINT>(params.size());
                rootDesc.pParameters=params.data();
                rootDesc.Flags=D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
                Microsoft::WRL::ComPtr<ID3DBlob> signature,error;
                // Version 1.0 bindings permit the frame slot bytes to be
                // populated after recording and before its first execution.
                if(FAILED(D3D12SerializeRootSignature(&rootDesc,D3D_ROOT_SIGNATURE_VERSION_1,
                                                       &signature,&error)) ||
                   !signature || FAILED(PersistentPsoCache::CreateRootSignature(
                        m_Device.Get(),0,signature->GetBufferPointer(),signature->GetBufferSize(),
                        IID_PPV_ARGS(m_Root.GetAddressOf()))))
                    return false;

                m_Pipeline.pRootSignature=m_Root.Get();
                m_Pipeline.VS=CD3DX12_SHADER_BYTECODE(m_Vs.Get());
                m_Pipeline.PS=CD3DX12_SHADER_BYTECODE(m_Ps.Get());
                m_Pipeline.BlendState=CD3DX12_BLEND_DESC(D3D12_DEFAULT);
                m_Pipeline.RasterizerState=CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
                m_Pipeline.DepthStencilState=CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
                ApplyPipelineContract(m_Pipeline);
                return SUCCEEDED(PersistentPsoCache::Graphics(m_Device.Get(),m_Pipeline,m_Pso)) && m_Pso;
            }

            [[nodiscard]] bool CreateUpload(UINT64 width,Microsoft::WRL::ComPtr<ID3D12Resource>& buffer,
                                            std::byte*& memory) noexcept
            {
                D3D12_HEAP_PROPERTIES heap{};
                heap.Type=D3D12_HEAP_TYPE_UPLOAD;
                heap.CreationNodeMask=heap.VisibleNodeMask=1;
                D3D12_RESOURCE_DESC desc{};
                desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
                desc.Width=width;
                desc.Height=desc.DepthOrArraySize=desc.MipLevels=1;
                desc.SampleDesc={1,0};
                desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if(FAILED(m_Device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
                                                           D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,
                                                           IID_PPV_ARGS(buffer.GetAddressOf()))) || !buffer)
                    return false;
                const D3D12_RANGE noRead{0,0};
                void* mapped=nullptr;
                if(FAILED(buffer->Map(0,&noRead,&mapped)))
                    return false;
                if(!mapped)
                {
                    buffer->Unmap(0,&noRead);
                    return false;
                }
                memory=static_cast<std::byte*>(mapped);
                return true;
            }

            Microsoft::WRL::ComPtr<ID3D12Device> m_Device;
            Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_Heap;
            Microsoft::WRL::ComPtr<ID3DBlob> m_Vs,m_Ps;
            Microsoft::WRL::ComPtr<ID3D12RootSignature> m_Root;
            Microsoft::WRL::ComPtr<ID3D12PipelineState> m_Pso;
            Microsoft::WRL::ComPtr<ID3D12Resource> m_Camera,m_Spheres;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC m_Pipeline{};
            std::array<std::shared_ptr<EditorDescriptorLease>,FrameCount> m_Descriptors{};
            std::byte* m_CameraMap=nullptr;
            std::byte* m_SphereMap=nullptr;
        };
    }

    // Do not initialize when disabled. Call ShutdownAfterGpuIdle before the
    // existing editor descriptor pool is reset/renderer device is released.
    using Owner=Detail::OwnerBase<Detail::NativeResources>;
}

#pragma once

#include "fieldgraph.h"
#include "fieldpreviewdrawd3d12.h"

#include <array>
#include <limits>
#include <memory>

namespace UnifiedField::FieldPreviewResourcesD3D12
{
    struct Sphere
    {
        // Stage/world coordinates, independent of camera position or frame.
        float x=0, y=0, z=0, radius=1;
        UINT material=0;
    };

    namespace Detail
    {
        namespace Draw=FieldPreviewDrawD3D12;

        // Seeds the parts of the production PSO the draw contract requires.
        // The native factory supplies valid D3D default enum state first.
        inline void ApplyPipelineContract(D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) noexcept
        {
            desc.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID;
            desc.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
            desc.RasterizerState.DepthClipEnable=1;
            desc.BlendState.AlphaToCoverageEnable=0;
            desc.BlendState.IndependentBlendEnable=0;
            auto& blend=desc.BlendState.RenderTarget[0];
            blend.BlendEnable=0;
            blend.LogicOpEnable=0;
            blend.RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
            desc.DepthStencilState.DepthEnable=1;
            desc.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ALL;
            desc.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_GREATER;
            desc.DepthStencilState.StencilEnable=0;
            desc.SampleMask=(std::numeric_limits<UINT>::max)();
            desc.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            desc.NumRenderTargets=Draw::TargetCount;
            for(UINT i=0;i<Draw::TargetCount;++i)
                desc.RTVFormats[i]=Draw::TargetFormats[i];
            desc.DSVFormat=Draw::DepthFormat;
            desc.SampleDesc={1,0};
        }

        [[nodiscard]] inline D3D12_SHADER_RESOURCE_VIEW_DESC MakeSphereView(UINT frameSlot) noexcept
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC view{};
            view.Format=DXGI_FORMAT_UNKNOWN;
            view.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
            view.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            view.Buffer.FirstElement=frameSlot;
            view.Buffer.NumElements=1;
            view.Buffer.StructureByteStride=Draw::SphereStride;
            view.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_NONE;
            return view;
        }

        [[nodiscard]] inline bool Pack(const Sphere& s,FieldGraph::PackedNode& result) noexcept
        {
            // Restrict this diagnostic to the proof domain of UnifiedFieldAnalyticSphere.
            if(!(s.radius>=1.0f/4096.0f && s.radius<=65536.0f) ||
               !(std::abs(s.x)<=65536.0f && std::abs(s.y)<=65536.0f && std::abs(s.z)<=65536.0f))
                return false;
            FieldGraph::Node node{};
            node.id=0;
            node.op=FieldGraph::Op::Sphere;
            node.kind=FieldKind::SignedSurface;
            node.material=s.material;
            node.a={s.x,s.y,s.z,s.radius};
            FieldGraph::Program program;
            if(!FieldGraph::Compile({&node,1},node.id,program).Succeeded() || program.Nodes().size()!=1)
                return false;
            result=program.Nodes()[0];
            return true;
        }

        [[nodiscard]] inline bool ValidConstants(const Draw::Constants& c) noexcept
        {
            const auto matrix=[](const float (&values)[16]) {
                bool any=false;
                for(float value:values)
                {
                    if(!std::isfinite(value))
                        return false;
                    any=any || value!=0.0f;
                }
                return any;
            };
            const auto allUnit=[](const float (&values)[4]) {
                for(float value:values)
                    if(!(value>=0.0f && value<=1.0f))
                        return false;
                return true;
            };
            if(!matrix(c.view) || !matrix(c.projection) || !matrix(c.inverseViewProjection) ||
               !allUnit(c.albedoDepthError) || !allUnit(c.materialAO) || !allUnit(c.shadow) ||
               !(c.emissionAndRange[3]>0.0f && c.emissionAndRange[3]<=65536.0f) ||
               !(c.sphereTolerance[0]>0.0f && c.sphereTolerance[0]<=1.0f))
                return false;
            const float originCap=c.sphereTolerance[1];
            const float directionCap=c.sphereTolerance[2];
            const bool reference=originCap==0.0f && directionCap==0.0f;
            // Some GPU implementations flush subnormals. Reject them so an
            // actual certificate can never turn into the reference zero pair.
            constexpr float minNormal=(std::numeric_limits<float>::min)();
            if(!reference && !(originCap>=minNormal && originCap<=1024.0f &&
                               directionCap>=minNormal && directionCap<=2.0f))
                return false;
            for(unsigned i=0;i<3;++i)
                if(!(c.emissionAndRange[i]>=0.0f && c.emissionAndRange[i]<=65504.0f))
                    return false;
            return true;
        }

        // Single render-thread owner. Backend is separate so scratch Linux
        // verification can run the exact ring and actual Draw::TryRecord.
        template<class Backend> class OwnerBase final
        {
          public:
            OwnerBase()=default;
            OwnerBase(const OwnerBase&)=delete;
            OwnerBase& operator=(const OwnerBase&)=delete;

            ~OwnerBase()
            {
                // A recorded owner needs explicit shutdown before the renderer
                // (including its descriptor pool) is destroyed. At process
                // teardown retain the tiny diagnostic allocation rather than
                // release COM resources which might still be referenced by GPU
                // commands, or call into already-destroyed renderer statics.
                if(m_HasRecorded)
                    (void)m_Resources.release();
            }

            [[nodiscard]] bool Initialize(bool developerEnabled) noexcept
            {
                if(!developerEnabled)
                    return false;
                if(m_Attempted)
                    return m_Resources!=nullptr;
                m_Attempted=true;
                try
                {
                    auto resources=std::make_unique<Backend>();
                    if(!resources->Init())
                        return false;
                    m_Resources=std::move(resources);
                    return true;
                }
                catch(...)
                {
                    // Optional preview never prevents the engine from starting.
                    return false;
                }
            }

            // Caller provides active post-opaque color/depth/viewport and all
            // material/camera constants (including a projection error bound).
            // The owner exclusively provides root/PSO/resources and the b0/t0 ABI.
            // Null device/list default to GraphicsDevice's current direct ones.
            [[nodiscard]] Draw::Status Record(Draw::BorrowedFrame frame,const Draw::Constants& constants,
                                              const Sphere& sphere) noexcept
            {
                if(!frame.developerEnabled)
                    return Draw::Status::Disabled;
                if(!m_Resources)
                    return Draw::Status::Invalid;
                auto& resources=*m_Resources;
                auto* device=Backend::CurrentDevice();
                auto* list=Backend::CurrentList();
                if(!device || device!=resources.Device() || !list || Backend::CurrentHeap()!=resources.Heap() ||
                   (frame.device && frame.device!=device) || (frame.list && frame.list!=list) ||
                   FAILED(device->GetDeviceRemovedReason()))
                    return Draw::Status::Invalid;

                const UINT slot=Backend::FrameIndex();
                const UINT64 pending=Backend::PendingFence();
                const UINT64 completed=Backend::CompletedFence();
                // PendingSubmission is a reservation, never completion. In
                // particular a queue Drain or partial Execute must not recycle
                // the slot. Both are covered by the eventual real frame signal.
                if(slot>=m_SlotFence.size() || !pending || pending==(std::numeric_limits<UINT64>::max)() ||
                   completed>=pending || m_SlotFence[slot]>completed || m_LastRecordedFence>=pending)
                    return Draw::Status::Invalid;

                FieldGraph::PackedNode node{};
                if(!ValidConstants(constants) || !Pack(sphere,node))
                    return Draw::Status::Invalid;
                auto packet=constants;
                packet.viewport[0]=frame.viewport.TopLeftX;
                packet.viewport[1]=frame.viewport.TopLeftY;
                packet.viewport[2]=frame.viewport.Width;
                packet.viewport[3]=frame.viewport.Height;
                packet.sphereProgram[0]=0; // One descriptor exposes exactly the current slot as local row zero.
                packet.sphereProgram[1]=1;
                packet.sphereProgram[2]=packet.sphereProgram[3]=0;
                // y/z describe the ray domain used by the caller's depth error bound.
                packet.sphereTolerance[3]=0.0f;

                frame.device=device;
                frame.list=list;
                frame.pipeline=resources.Pipeline();
                frame.camera=resources.Camera(slot);
                frame.spheres=resources.Spheres(slot);
                const auto result=Draw::TryRecord(frame);
                if(result!=Draw::Status::Recorded)
                    return result;
                // No submission is possible during Record on this render
                // thread. The volatile upload is therefore filled only after
                // all draw validation has passed, but before GPU execution.
                resources.Write(slot,packet,node);
                resources.MarkReferenced(slot);
                m_SlotFence[slot]=pending;
                m_LastRecordedFence=pending;
                m_HasRecorded=true;
                return result;
            }

            // Terminal shutdown only: render thread must have stopped recording
            // and no previously opened list may be submitted after this call.
            // The caller verifies WaitForGpuIdle succeeded for THIS device,
            // or this device actually reports removal. No owner method waits.
            [[nodiscard]] bool ShutdownAfterGpuIdle(bool verifiedDrain) noexcept
            {
                if(m_Resources && m_HasRecorded)
                {
                    auto* device=m_Resources->Device();
                    const bool removed=FAILED(device->GetDeviceRemovedReason());
                    if(!removed && !(verifiedDrain && Backend::CurrentDevice()==device))
                        return false;
                }
                m_Resources.reset();
                m_SlotFence.fill(0);
                m_LastRecordedFence=0;
                m_Attempted=m_HasRecorded=false;
                return true;
            }

          private:
            std::unique_ptr<Backend> m_Resources;
            std::array<UINT64,Backend::FrameCount> m_SlotFence{};
            UINT64 m_LastRecordedFence=0;
            bool m_Attempted=false;
            bool m_HasRecorded=false;
        };
    }
}

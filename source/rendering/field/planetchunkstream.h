#pragma once
#include "fieldpreviewdrawd3d12.h"
#include "planetpreviewgeometry.h"
#include "dxccompiler.h"
#include "../graphicslog.h"
#include "../graphicsdevice.h"

namespace UnifiedField::PlanetChunkStream
{
    namespace Draw = FieldPreviewDrawD3D12;
    namespace Geo = PlanetPreviewGeometry;
    using Microsoft::WRL::ComPtr;

    // Shared by selection, generation and vertex pulling. All work runs on
    // the graphics queue so a later frame cannot overwrite an in-use tile.
    class Stream
    {
        static constexpr UINT Slots = 21 * 6 * 144;
        static constexpr UINT RockSlots = 5 * 6 * 144;
        struct Constants
        {
            XMFLOAT4X4 viewProjection;
            XMFLOAT3 focus;
            float altitudeMetric;
            UINT slots, reset;
            float radius;
            UINT seed;
            XMFLOAT3 eyeFromFocus;
            float metresPerUnit;
        };
        static_assert(sizeof(Constants) == 28 * sizeof(UINT));
        ComPtr<ID3D12RootSignature> root;
        ComPtr<ID3D12PipelineState> reset, select, generate, draw, stones;
        ComPtr<ID3D12CommandSignature> dispatchSignature, drawSignature;
        ComPtr<ID3D12Resource> pool, arguments;
        ComPtr<ID3D12Resource> readback;
        UINT64 pending = 0;
        char statistics[160]{};
        bool first = true;

        // One optional snapshot. Never map an in-flight copy or wait for a
        // fence. The indirect draw and dispatch do not depend on these values.
        void SampleCounts(ID3D12GraphicsCommandList* list)
        {
            if (!readback || pending > GraphicsDevice::GetCompletedFence()) return;
            if (pending)
            {
                void* data = nullptr;
                D3D12_RANGE range{0,48};
                if (SUCCEEDED(readback->Map(0,&range,&data)))
                {
                    const auto* counts = static_cast<const UINT*>(data);
                    sprintf_s(statistics, "GPU チャンク  描画 %u  生成 %u  解放 %u  岩・小石あり %u",
                              counts[5],counts[0],counts[3],counts[9]);
                    D3D12_RANGE written{0,0};
                    readback->Unmap(0,&written);
                }
            }
            pending = GraphicsDevice::GetPendingSubmissionFence();
            if (!pending) return;
            D3D12_RESOURCE_BARRIER copy = CD3DX12_RESOURCE_BARRIER::Transition(arguments.Get(),
                D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,D3D12_RESOURCE_STATE_COPY_SOURCE);
            list->ResourceBarrier(1,&copy);
            list->CopyBufferRegion(readback.Get(),0,arguments.Get(),0,48);
            std::swap(copy.Transition.StateBefore,copy.Transition.StateAfter);
            list->ResourceBarrier(1,&copy);
        }

        static bool Compile(const char* entry, const char* target, ComPtr<ID3DBlob>& code)
        {
            ComPtr<ID3DBlob> error;
            HRESULT hr = D3DCompileFromFile(L"shader/hlsl/PlanetChunkStream.hlsl", nullptr,
                D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target, 0, 0, &code, &error);
            if (FAILED(hr))
                WriteGraphicsLog("Planet GPU %s: %s\n", entry,
                    error ? static_cast<const char*>(error->GetBufferPointer()) : "compile failed");
            return SUCCEEDED(hr) && code;
        }

    public:
        const char* Statistics() const { return statistics; }

        bool Initialize(ID3D12Device* device)
        {
            CD3DX12_ROOT_PARAMETER params[4];
            params[0].InitAsConstants(28, 0);
            params[1].InitAsUnorderedAccessView(0);
            params[2].InitAsUnorderedAccessView(1);
            params[3].InitAsShaderResourceView(0);
            CD3DX12_ROOT_SIGNATURE_DESC desc(4, params);
            ComPtr<ID3DBlob> blob;
            if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
                FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                   IID_PPV_ARGS(&root))))
                return false;
            auto compute = [&](const char* entry, ComPtr<ID3D12PipelineState>& out) {
                ComPtr<ID3DBlob> code;
                if (!Compile(entry, "cs_6_0", code)) return false;
                D3D12_COMPUTE_PIPELINE_STATE_DESC p{};
                p.pRootSignature = root.Get();
                p.CS = {code->GetBufferPointer(), code->GetBufferSize()};
                return SUCCEEDED(device->CreateComputePipelineState(&p, IID_PPV_ARGS(&out)));
            };
            ComPtr<ID3DBlob> vs, ps;
            if (!compute("Reset", reset) || !compute("SelectChunks", select) || !compute("Generate", generate) ||
                !Compile("DrawVS", "vs_6_0", vs) || !Compile("DrawPS", "ps_6_0", ps))
                return false;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
            p.pRootSignature = root.Get();
            p.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
            p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
            p.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
            p.SampleMask = UINT_MAX;
            p.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
            p.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
            p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
            p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            p.NumRenderTargets = Draw::TargetCount;
            std::copy(Draw::TargetFormats.begin(), Draw::TargetFormats.end(), p.RTVFormats);
            p.DSVFormat = Draw::DepthFormat;
            p.SampleDesc.Count = 1;
            if (FAILED(device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&draw)))) return false;
            ComPtr<ID3DBlob> stoneVS;
            if (!Compile("StoneVS", "vs_6_0", stoneVS)) return false;
            p.VS = {stoneVS->GetBufferPointer(), stoneVS->GetBufferSize()};
            if (FAILED(device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&stones)))) return false;

            auto signature = [&](D3D12_INDIRECT_ARGUMENT_TYPE type, UINT stride, auto& out) {
                D3D12_INDIRECT_ARGUMENT_DESC arg{};
                arg.Type = type;
                D3D12_COMMAND_SIGNATURE_DESC command{stride, 1, &arg, 0};
                return SUCCEEDED(device->CreateCommandSignature(&command, nullptr, IID_PPV_ARGS(&out)));
            };
            auto buffer = [&](UINT bytes, ComPtr<ID3D12Resource>& out) {
                CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_DEFAULT);
                auto resource = CD3DX12_RESOURCE_DESC::Buffer(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &resource,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out)));
            };
            CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_READBACK);
            auto snapshot = CD3DX12_RESOURCE_DESC::Buffer(48);
            (void)device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&snapshot,
                D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback));
            return signature(D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH, sizeof(D3D12_DISPATCH_ARGUMENTS), dispatchSignature)
                && signature(D3D12_INDIRECT_ARGUMENT_TYPE_DRAW, sizeof(D3D12_DRAW_ARGUMENTS), drawSignature)
                && buffer(Slots * (20 + 25 * 16) + RockSlots * 16 * 16, pool) && buffer(48, arguments);
        }

        bool Record(const Draw::BorrowedFrame& frame, FXMMATRIX view, CXMMATRIX projection, XMFLOAT3 eye)
        {
            const float nearClip = XMVectorGetZ(projection.r[3]);
            constexpr auto earth = Geo::EarthSurfaceWindow;
            const double x = eye.x, y = eye.y - Geo::CentreScene().y, z = eye.z;
            const double scale = std::max({std::abs(x), std::abs(y), std::abs(z)});
            const double focal = frame.viewport.Height * std::abs(XMVectorGetY(projection.r[1])) * 0.5;
            if (!(scale > 0 && std::isfinite(scale) && focal > 0 && nearClip > 0)) return false;
            const double height = (std::hypot(x,y,z) * Geo::MetresPerSceneUnit - earth.radius -
                                   PlanetRelief::EarthLike({x,y,z},earth.seed)) / Geo::MetresPerSceneUnit;
            Constants c{};
            XMMATRIX rotation = view;
            rotation.r[3] = XMVectorSet(0,0,0,1);
            XMStoreFloat4x4(&c.viewProjection, rotation * projection);
            c.focus = {float(x/scale),float(y/scale),float(z/scale)};
            c.radius = float(-Geo::CentreScene().y);
            c.metresPerUnit = float(Geo::MetresPerSceneUnit);
            // Use the same rounded cube focus as the shader, but compute the
            // residual in double precision before projecting local geometry.
            const double r = -Geo::CentreScene().y / std::hypot(double(c.focus.x),double(c.focus.y),double(c.focus.z));
            c.eyeFromFocus = {float(x-r*c.focus.x),float(y-r*c.focus.y),float(z-r*c.focus.z)};
            // Split when a projected cell exceeds 96 px (four cells per chunk).
            c.altitudeMetric = float(768.0 * (std::max)(height, double(nearClip)) / (focal * c.radius));
            c.slots = Slots;
            c.reset = first;
            c.seed = earth.seed;

            auto* list = frame.list;
            const auto data = pool->GetGPUVirtualAddress();
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRoot32BitConstants(0, 28, &c, 0);
            list->SetComputeRootUnorderedAccessView(1, data);
            list->SetComputeRootUnorderedAccessView(2, arguments->GetGPUVirtualAddress());
            list->SetPipelineState(reset.Get());
            list->Dispatch(1,1,1);
            auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(arguments.Get());
            list->ResourceBarrier(1, &barrier);
            list->SetPipelineState(select.Get());
            list->Dispatch(1,1,Slots / 144);
            constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            D3D12_RESOURCE_BARRIER indirect = CD3DX12_RESOURCE_BARRIER::Transition(
                arguments.Get(), uav, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            barrier = CD3DX12_RESOURCE_BARRIER::UAV(pool.Get());
            list->ResourceBarrier(1, &barrier);
            list->ResourceBarrier(1, &indirect);
            list->SetPipelineState(generate.Get());
            list->ExecuteIndirect(dispatchSignature.Get(),1,arguments.Get(),0,nullptr,0);

            D3D12_RESOURCE_BARRIER targets[Draw::TargetCount+2]{};
            D3D12_CPU_DESCRIPTOR_HANDLE handles[Draw::TargetCount]{};
            for (UINT i=0; i<Draw::TargetCount; ++i)
            {
                targets[i] = Draw::Detail::Barrier(frame.targets[i].resource,D3D12_RESOURCE_STATE_RENDER_TARGET);
                handles[i] = frame.targets[i].handle;
            }
            targets[Draw::TargetCount] = Draw::Detail::Barrier(frame.depth.resource,D3D12_RESOURCE_STATE_DEPTH_WRITE);
            targets[Draw::TargetCount+1] = CD3DX12_RESOURCE_BARRIER::Transition(pool.Get(),uav,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            list->ResourceBarrier(_countof(targets),targets);
            list->SetGraphicsRootSignature(root.Get());
            list->SetGraphicsRoot32BitConstants(0,28,&c,0);
            list->SetGraphicsRootShaderResourceView(3,data);
            list->SetPipelineState(draw.Get());
            list->RSSetViewports(1,&frame.viewport);
            list->RSSetScissorRects(1,&frame.scissor);
            list->OMSetRenderTargets(Draw::TargetCount,handles,FALSE,&frame.depth.handle);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->ExecuteIndirect(drawSignature.Get(),1,arguments.Get(),16,nullptr,0);
            list->SetPipelineState(stones.Get());
            list->ExecuteIndirect(drawSignature.Get(),1,arguments.Get(),32,nullptr,0);
            SampleCounts(list);
            list->OMSetRenderTargets(0,nullptr,FALSE,nullptr);
            for (auto& b : targets) std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
            std::swap(indirect.Transition.StateBefore,indirect.Transition.StateAfter);
            list->ResourceBarrier(_countof(targets),targets);
            list->ResourceBarrier(1,&indirect);
            first = false;
            return true;
        }
    };
}

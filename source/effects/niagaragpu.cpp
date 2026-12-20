#include "pch.h"
#include "niagaragpu.h"
#include "niagaragpugraph.h"
#include "graphicsdevice.h"
#include <cmath>
#include <bit>
#include <cstring>
#include <iomanip>
#include <sstream>
#include "persistentpsocache.h"

namespace Niagara
{
    namespace
    {
        // Explicit packing avoids depending on the compiler's layout of the editable Particle type.
        struct GPUReferenceParticle
        {
            XMFLOAT4 PositionAge;
            XMFLOAT4 VelocityLifetime;
            XMFLOAT4 Color;
            XMFLOAT4 SizeInitialSeed;
            XMFLOAT4 InitialColor;
            XMFLOAT4 Impact;
            XMFLOAT4 ImpactVelocity;
            XMFLOAT4 Custom;
        };

        static_assert(sizeof(GPUReferenceParticle) == 128);
        static_assert(offsetof(GPUReferenceParticle, VelocityLifetime) == 16);
        static_assert(offsetof(GPUReferenceParticle, Color) == 32);
        static_assert(offsetof(GPUReferenceParticle, SizeInitialSeed) == 48);
        static_assert(offsetof(GPUReferenceParticle, InitialColor) == 64);

        struct GPUDispatch
        {
            std::vector<size_t> Indices;
            size_t First = 0;
            size_t UniformOffset = 0;
            ID3D12PipelineState* Pipeline = nullptr;
        };

        struct GPUState
        {
            ComPtr<ID3D12Device> Device;
            ComPtr<ID3D12CommandQueue> Queue;
            ComPtr<ID3D12CommandAllocator> Allocator;
            ComPtr<ID3D12GraphicsCommandList> List;
            ComPtr<ID3D12Fence> Fence;
            ComPtr<ID3D12RootSignature> Root;
            ComPtr<ID3D12Resource> Upload, Buffer, Readback;
            uint8_t* MappedUpload = nullptr;
            uint8_t* MappedReadback = nullptr;
            std::unordered_map<std::string, ComPtr<ID3D12PipelineState>> Pipelines;
            std::unordered_map<uint64_t, ID3D12PipelineState*> PipelinesByHash;
            std::vector<GPUDispatch> ScratchDispatches;
            std::vector<GPUReferenceParticle> ScratchPacked;
            std::vector<std::array<float, 4>> ScratchUniforms;
            HANDLE Event = nullptr;
            uint64_t Submitted = 0;
            size_t Capacity = 0;

            ~GPUState()
            {
                if (Upload && MappedUpload)
                {
                    Upload->Unmap(0, nullptr);
                    MappedUpload = nullptr;
                }
                if (Readback && MappedReadback)
                {
                    const D3D12_RANGE noWrite{0, 0};
                    Readback->Unmap(0, &noWrite);
                    MappedReadback = nullptr;
                }
                if (Event)
                {
                    CloseHandle(Event);
                }
            }
        };

        std::unique_ptr<GPUState> state;

        bool Result(HRESULT result, const char* operation, std::string& diagnostic)
        {
            if (SUCCEEDED(result))
            {
                return true;
            }
            diagnostic = std::string("Niagara GPU ") + operation + " failed (" + std::to_string(result) + ").";
            return false;
        }

        bool Wait(GPUState& gpu, std::string& diagnostic)
        {
            if (gpu.Fence->GetCompletedValue() == UINT64_MAX)
            {
                diagnostic = "Niagara GPU device was removed; playback stopped.";
                return false;
            }
            if (gpu.Fence->GetCompletedValue() >= gpu.Submitted)
            {
                return true;
            }
            ResetEvent(gpu.Event);
            if (!Result(gpu.Fence->SetEventOnCompletion(gpu.Submitted, gpu.Event), "fence event", diagnostic))
            {
                return false;
            }
            const auto wait = WaitForSingleObject(gpu.Event, 1000);
            if (wait != WAIT_OBJECT_0 || gpu.Fence->GetCompletedValue() < gpu.Submitted ||
                gpu.Fence->GetCompletedValue() == UINT64_MAX)
            {
                diagnostic =
                    "Niagara GPU did not complete within 1 second; playback stopped and in-flight resources retained.";
                return false;
            }
            return true;
        }

        bool Initialize(std::string& diagnostic)
        {
            auto* device = GraphicsDevice::GetDevice();
            if (!device)
            {
                diagnostic = "Niagara GPU needs an initialized DirectX 12 device.";
                return false;
            }
            if (state && state->Device.Get() == device)
            {
                return Wait(*state, diagnostic);
            }
            if (state)
            {
                if (!Wait(*state, diagnostic))
                {
                    return false;
                }
                state.reset();
            }
            auto candidate = std::make_unique<GPUState>();
            candidate->Device = device;
            D3D12_COMMAND_QUEUE_DESC queue{};
            queue.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            if (!Result(device->CreateCommandQueue(&queue, IID_PPV_ARGS(&candidate->Queue)), "queue", diagnostic) ||
                !Result(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                                       IID_PPV_ARGS(&candidate->Allocator)),
                        "allocator", diagnostic) ||
                !Result(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, candidate->Allocator.Get(),
                                                  nullptr, IID_PPV_ARGS(&candidate->List)),
                        "command list", diagnostic) ||
                !Result(candidate->List->Close(), "initial close", diagnostic) ||
                !Result(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&candidate->Fence)), "fence",
                        diagnostic))
            {
                return false;
            }
            candidate->Event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!candidate->Event)
            {
                diagnostic = "Niagara GPU cannot create fence event.";
                return false;
            }
            D3D12_ROOT_PARAMETER parameters[3]{};
            parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            parameters[0].Descriptor.ShaderRegister = 0;
            parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameters[1].Constants.ShaderRegister = 0;
            parameters[1].Constants.Num32BitValues = 4;
            parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
            parameters[2].Descriptor.ShaderRegister = 0;
            D3D12_ROOT_SIGNATURE_DESC description{};
            description.NumParameters = 3;
            description.pParameters = parameters;
            ComPtr<ID3DBlob> serialized, errors;
            if (!Result(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
                        "root serialization", diagnostic) ||
                !Result(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                    IID_PPV_ARGS(&candidate->Root)),
                        "root signature", diagnostic))
            {
                return false;
            }
            state = std::move(candidate);
            return true;
        }

        bool Allocate(GPUState& gpu, size_t bytes, std::string& diagnostic)
        {
            if (gpu.Capacity >= bytes)
            {
                return true;
            }
            const size_t capacity = (bytes + 65535) & ~size_t(65535);
            const auto resource = CD3DX12_RESOURCE_DESC::Buffer(capacity);
            const auto uav = CD3DX12_RESOURCE_DESC::Buffer(capacity, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            const CD3DX12_HEAP_PROPERTIES upload(D3D12_HEAP_TYPE_UPLOAD), standard(D3D12_HEAP_TYPE_DEFAULT),
                readback(D3D12_HEAP_TYPE_READBACK);
            ComPtr<ID3D12Resource> newUpload, newBuffer, newReadback;
            if (!Result(gpu.Device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &resource,
                                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                            IID_PPV_ARGS(&newUpload)),
                        "upload buffer", diagnostic) ||
                !Result(gpu.Device->CreateCommittedResource(&standard, D3D12_HEAP_FLAG_NONE, &uav,
                                                            D3D12FixBufferState(&standard, &uav, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                            IID_PPV_ARGS(&newBuffer)),
                        "simulation buffer", diagnostic) ||
                !Result(gpu.Device->CreateCommittedResource(&readback, D3D12_HEAP_FLAG_NONE, &resource,
                                                            D3D12FixBufferState(&readback, &resource, D3D12_RESOURCE_STATE_COPY_DEST), nullptr,
                                                            IID_PPV_ARGS(&newReadback)),
                        "readback buffer", diagnostic))
            {
                return false;
            }
            void* mappedUpload = nullptr;
            void* mappedReadback = nullptr;
            const D3D12_RANGE noRead{0, 0};
            if (!Result(newUpload->Map(0, &noRead, &mappedUpload), "upload persistent map", diagnostic) ||
                !Result(newReadback->Map(0, nullptr, &mappedReadback), "readback persistent map", diagnostic))
            {
                if (mappedUpload)
                {
                    newUpload->Unmap(0, nullptr);
                }
                return false;
            }
            if (gpu.Upload && gpu.MappedUpload)
            {
                gpu.Upload->Unmap(0, nullptr);
            }
            if (gpu.Readback && gpu.MappedReadback)
            {
                gpu.Readback->Unmap(0, &noRead);
            }
            gpu.Upload = std::move(newUpload);
            gpu.Buffer = std::move(newBuffer);
            gpu.Readback = std::move(newReadback);
            gpu.MappedUpload = static_cast<uint8_t*>(mappedUpload);
            gpu.MappedReadback = static_cast<uint8_t*>(mappedReadback);
            gpu.Capacity = capacity;
            return true;
        }

        std::string Number(float value)
        {
            char buffer[48]{};
            const int length = snprintf(buffer, sizeof(buffer), "%.9e", static_cast<double>(value));
            if (length > 0 && length < static_cast<int>(sizeof(buffer)))
            {
                return std::string(buffer, static_cast<size_t>(length));
            }
            return "0.0";
        }

        void MixHash(uint64_t& hash, const void* data, size_t bytes)
        {
            const auto* raw = static_cast<const unsigned char*>(data);
            for (size_t i = 0; i < bytes; ++i)
            {
                hash = (hash ^ raw[i]) * 1099511628211ull;
            }
        }

        void MixStringHash(uint64_t& hash, const std::string& text)
        {
            const uint64_t len = text.size();
            MixHash(hash, &len, sizeof(len));
            MixHash(hash, text.data(), text.size());
        }

        // Structural hash of the emitter shader inputs so unchanged emitters skip per-step HLSL codegen.
        uint64_t HashEmitterShader(const System& system, const Emitter& emitter)
        {
            uint64_t hash = 14695981039346656037ull;
            MixHash(hash, &system.Seed, sizeof(system.Seed));
            const uint64_t paramCount = system.Parameters.size();
            MixHash(hash, &paramCount, sizeof(paramCount));
            for (const auto& parameter : system.Parameters)
            {
                MixStringHash(hash, parameter.Name);
            }
            const uint64_t moduleCount = emitter.Modules.size();
            MixHash(hash, &moduleCount, sizeof(moduleCount));
            for (const auto& module : emitter.Modules)
            {
                const uint8_t enabled = module.Enabled ? 1u : 0u;
                MixHash(hash, &enabled, sizeof(enabled));
                if (!module.Enabled)
                {
                    continue;
                }
                const int32_t kind = static_cast<int32_t>(module.Kind);
                const int32_t stage = static_cast<int32_t>(module.ExecutionStage);
                const int32_t target = static_cast<int32_t>(module.Target);
                MixHash(hash, &kind, sizeof(kind));
                MixHash(hash, &stage, sizeof(stage));
                MixHash(hash, &target, sizeof(target));
                const uint64_t curveCount = module.Curve.size();
                MixHash(hash, &curveCount, sizeof(curveCount));
                for (const auto& key : module.Curve)
                {
                    MixHash(hash, &key.Time, sizeof(key.Time));
                    MixHash(hash, key.Value.data(), sizeof(key.Value));
                }
                if (module.Kind == ModuleKind::CustomGraph && module.ExecutionStage == Stage::ParticleUpdate)
                {
                    MixHash(hash, &module.OutputPin, sizeof(module.OutputPin));
                    const uint64_t nodeCount = module.Graph.Nodes.size();
                    MixHash(hash, &nodeCount, sizeof(nodeCount));
                    for (const auto& node : module.Graph.Nodes)
                    {
                        MixHash(hash, &node.Id, sizeof(node.Id));
                        const int32_t nodeKind = static_cast<int32_t>(node.Kind);
                        MixHash(hash, &nodeKind, sizeof(nodeKind));
                        MixStringHash(hash, node.Name);
                        MixHash(hash, node.Value.data(), sizeof(node.Value));
                        MixHash(hash, &node.OutputPin, sizeof(node.OutputPin));
                        const uint64_t inCount = node.InputPins.size();
                        MixHash(hash, &inCount, sizeof(inCount));
                        if (!node.InputPins.empty())
                        {
                            MixHash(hash, node.InputPins.data(), node.InputPins.size() * sizeof(uint64_t));
                        }
                        const uint64_t splitCount = node.SplitPins.size();
                        MixHash(hash, &splitCount, sizeof(splitCount));
                        if (!node.SplitPins.empty())
                        {
                            MixHash(hash, node.SplitPins.data(), node.SplitPins.size() * sizeof(uint64_t));
                        }
                    }
                    const uint64_t linkCount = module.Graph.Links.size();
                    MixHash(hash, &linkCount, sizeof(linkCount));
                    for (const auto& link : module.Graph.Links)
                    {
                        MixHash(hash, &link.SourcePin, sizeof(link.SourcePin));
                        MixHash(hash, &link.TargetPin, sizeof(link.TargetPin));
                    }
                }
            }
            return hash;
        }

        std::string Vector(const std::array<float, 4>& value)
        {
            return "float4(" + Number(value[0]) + "," + Number(value[1]) + "," + Number(value[2]) + "," +
                   Number(value[3]) + ")";
        }

        std::array<float, 4> Values(const System& system, const Module& module)
        {
            for (const auto& parameter : system.Parameters)
            {
                if (parameter.Name == module.ParameterName)
                {
                    return parameter.Value;
                }
            }
            return module.Value;
        }

        std::string Curve(const Module& module, const std::string& fallback)
        {
            if (module.Curve.empty())
            {
                return fallback;
            }
            std::string expression = Vector(module.Curve.back().Value);
            for (size_t i = module.Curve.size() - 1; i > 0; --i)
            {
                const auto& a = module.Curve[i - 1];
                const auto& b = module.Curve[i];
                expression = "(t<=" + Number(b.Time) + "?lerp(" + Vector(a.Value) + "," + Vector(b.Value) +
                             ",saturate((t-" + Number(a.Time) + ")/" + Number(b.Time - a.Time) + ")):" + expression +
                             ")";
            }
            return "(t<=" + Number(module.Curve.front().Time) + "?" + Vector(module.Curve.front().Value) + ":" +
                   expression + ")";
        }

        std::string Shader(const System& system, const Emitter& emitter, std::string& diagnostic)
        {
            std::string shader = R"(
struct Particle { float4 PositionAge; float4 VelocityLifetime; float4 Color; float4 SizeInitialSeed; float4 InitialColor; float4 Impact; float4 ImpactVelocity; float4 Custom; };
RWStructuredBuffer<Particle> Particles : register(u0);
StructuredBuffer<float4> NiagaraParameters : register(t0);
cbuffer Settings : register(b0) { uint Count; float Time; float Dt; uint FirstParticle; };
[numthreads(64,1,1)] void CS(uint3 id:SV_DispatchThreadID) {
if(id.x>=Count) return;
uint particleIndex=FirstParticle+id.x; Particle p=Particles[particleIndex]; p.PositionAge.w+=Dt;
float t=saturate(p.PositionAge.w/max(p.VelocityLifetime.w,1.0/60.0));
)";
            for (size_t moduleIndex = 0; moduleIndex < emitter.Modules.size(); ++moduleIndex)
            {
                const auto& module = emitter.Modules[moduleIndex];
                if (!module.Enabled)
                {
                    continue;
                }
                const auto index = system.Parameters.size() + moduleIndex * 2;
                shader += "{float4 v=NiagaraParameters[" + std::to_string(index) + "];float4 s=NiagaraParameters[" +
                          std::to_string(index + 1) + "];";
                switch (module.Kind)
                {
                    case ModuleKind::CustomGraph:
                        if (module.ExecutionStage == Stage::ParticleUpdate)
                        {
                            std::string graph;
                            if (!GenerateGPUGraph(module, system, graph, diagnostic))
                            {
                                return {};
                            }
                            shader += graph;
                        }
                        break;
                    case ModuleKind::PointAttraction:
                        shader += "float3 q=v.xyz-p.PositionAge.xyz;float rSq=dot(q,q);"
                                  "if(rSq>1e-10&&rSq<s.x*s.x){float r=sqrt(rSq);"
                                  "p.VelocityLifetime.xyz+=q*(v.w*pow(1-r*rcp(s.x),s.y)*Dt*rcp(r));}";
                        break;
                    case ModuleKind::VortexForce:
                        shader += "float3 axis=normalize(v.xyz);float3 q=p.PositionAge.xyz-s.xyz;"
                                  "q-=axis*dot(q,axis);float rSq=dot(q,q);"
                                  "if(rSq>1e-10&&rSq<s.w*s.w){float r=sqrt(rSq);"
                                  "p.VelocityLifetime.xyz+=cross(axis,q)*(v.w*(1-r*rcp(s.w))*Dt*rcp(r));}";
                        break;
                    case ModuleKind::LimitVelocity:
                        shader += "float speedSq=dot(p.VelocityLifetime.xyz,p.VelocityLifetime.xyz);"
                                  "if(speedSq>v.x*v.x&&speedSq>1e-10)p.VelocityLifetime.xyz*=v.x*rsqrt(speedSq);";
                        break;
                    case ModuleKind::RenderRadialWave:
                        shader += "float3 q=p.PositionAge.xyz-v.xyz;float rSq=dot(q,q);"
                                  "if(rSq>1e-10&&rSq<s.w*s.w){float r=sqrt(rSq);float phase=(r*s.y-Time*s.x)*6.283185307+s.z;"
                                  "p.VelocityLifetime.xyz+=q*(sin(phase)*v.w*(1-r*rcp(s.w))*Dt*rcp(r));}";
                        break;
                    case ModuleKind::RenderSpeedColor:
                        shader += "float blend=saturate((length(p.VelocityLifetime.xyz)-v.w)/max(s.w-v.w,1e-5));"
                                  "p.Color.rgb=p.InitialColor.rgb*lerp(v.rgb,s.rgb,blend);";
                        break;
                    case ModuleKind::Gravity:
                        shader += "p.VelocityLifetime.xyz+=v.xyz*Dt;";
                        break;
                    case ModuleKind::Drag:
                        shader += "p.VelocityLifetime.xyz*=exp(-v.x*Dt);";
                        break;
                    case ModuleKind::CurlNoiseForce:
                        shader +=
                            "float phase=Time*s.y;"
                            "float3 q=p.PositionAge.xyz*s.x+phase*float3(1,1.31,0.79);"
                            "float3 wave=cos(q.yzx+q.zxy);"
                            "p.VelocityLifetime.xyz+=(wave.zxy-wave.yzx)*v.x*Dt;";
                        break;
                    case ModuleKind::Noise:
                        shader +=
                            "float seed=p.SizeInitialSeed.z*0.61803399;float3 q=p.PositionAge.xyz*s.x;"
                            "p.VelocityLifetime.xyz+=sin(float3(q.y+Time+seed,q.z+Time*1.13+seed,q.x+Time*0.91+seed))*v.xyz*Dt;";
                        break;
                    case ModuleKind::ColorOverLife:
                        shader += "p.Color=p.InitialColor*" + Curve(module, "lerp(v,s,t)") + ";";
                        break;
                    case ModuleKind::SplineFlow:
                        shader +=
                            "float duration=max(v.w,Dt); float progress=saturate(p.PositionAge.w/duration);"
                            "float3 up=float3(0,s.w,0);"
                            "float3 pos=lerp(s.xyz,v.xyz,progress)+up*(4*progress*(1-progress));"
                            "float3 motion=progress<1?(v.xyz-s.xyz+up*(4*(1-2*progress)))/duration:0;"
                            "p.PositionAge.xyz=pos-motion*Dt; p.VelocityLifetime.xyz=motion;";
                        break;
                    case ModuleKind::PulseScale:
                        shader +=
                            "float pulse=0.5-0.5*cos(6.283185307*p.PositionAge.w*v.z);"
                            "p.SizeInitialSeed.x=p.SizeInitialSeed.y*max(0,lerp(v.x,v.y,pulse));";
                        break;
                    case ModuleKind::ScaleOverLife:
                        shader +=
                            "p.SizeInitialSeed.x=max(0,p.SizeInitialSeed.y*(" + Curve(module, "lerp(v,s,t)") + ").x);";
                        break;
                    case ModuleKind::GroundCollision:
                        shader +=
                            "if(p.PositionAge.y<v.x){p.PositionAge.y=v.x;if(p.VelocityLifetime.y<0){"
                            "if(-p.VelocityLifetime.y>p.Impact.w){p.Impact=float4(0,1,0,-p.VelocityLifetime.y);"
                            "p.ImpactVelocity=p.VelocityLifetime;}p.VelocityLifetime.y=-p.VelocityLifetime.y*v.y;}}";
                        break;
                    default:
                        break;
                }
                shader += "}\n";
            }
            shader += "p.PositionAge.xyz+=p.VelocityLifetime.xyz*Dt;\n";
            for (size_t moduleIndex = 0; moduleIndex < emitter.Modules.size(); ++moduleIndex)
            {
                const auto& module = emitter.Modules[moduleIndex];
                if (module.Enabled && module.Kind == ModuleKind::SurfaceSlide)
                {
                    const auto index = system.Parameters.size() + moduleIndex * 2;
                    shader += "{float4 plane=NiagaraParameters[" + std::to_string(index) +
                              "];float friction=NiagaraParameters[" + std::to_string(index + 1) + "].x;"
                              "float normalLength=length(plane.xyz);"
                              "float3 normal=plane.xyz/max(normalLength,1e-5);"
                              "float distance=dot(normal,p.PositionAge.xyz)-plane.w;"
                              "float normalSpeed=dot(normal,p.VelocityLifetime.xyz);"
                              "if(normalLength>=1e-5&&distance<=0&&normalSpeed<=0){p.PositionAge.xyz-=normal*distance;"
                              "if(-normalSpeed>p.Impact.w){p.Impact=float4(normal,-normalSpeed);p.ImpactVelocity=p.VelocityLifetime;}"
                              "p.VelocityLifetime.xyz=(p.VelocityLifetime.xyz-normal*normalSpeed)*exp(-friction*Dt);}}\n";
                }
                else if (module.Enabled && module.Kind == ModuleKind::GroundCollision)
                {
                    const auto index = system.Parameters.size() + moduleIndex * 2;
                    shader += "{float4 collision=NiagaraParameters[" + std::to_string(index) +
                              "];"
                              "if(p.PositionAge.y<collision.x){p.PositionAge.y=collision.x;"
                              "if(p.VelocityLifetime.y<0){if(-p.VelocityLifetime.y>p.Impact.w){"
                              "p.Impact=float4(0,1,0,-p.VelocityLifetime.y);p.ImpactVelocity=p.VelocityLifetime;}"
                              "p.VelocityLifetime.y=-p.VelocityLifetime.y*collision.y;}}}\n";
                }
            }
            shader += "Particles[particleIndex]=p;}";
            return shader;
        }

        bool Pipeline(GPUState& gpu, const std::string& shader, ID3D12PipelineState*& pipeline, std::string& diagnostic)
        {
            if (auto found = gpu.Pipelines.find(shader); found != gpu.Pipelines.end())
            {
                pipeline = found->second.Get();
                return true;
            }
            ComPtr<ID3DBlob> bytecode, errors;
            const auto compile = D3DCompile(
                shader.data(), shader.size(), "Niagara reference simulation", nullptr, nullptr, "CS", "cs_5_1",
                D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
            if (!Result(compile, "compute compilation", diagnostic))
            {
                if (errors)
                {
                    diagnostic += " " + std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                                    errors->GetBufferSize());
                }
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
            description.pRootSignature = gpu.Root.Get();
            description.CS = {bytecode->GetBufferPointer(), bytecode->GetBufferSize()};
            ComPtr<ID3D12PipelineState> created;
            if (!Result(PersistentPsoCache::Compute(gpu.Device.Get(), description, created),
                        "compute pipeline", diagnostic))
            {
                return false;
            }
            // All earlier dispatches have finished before this cache may evict a pipeline.
            if (gpu.Pipelines.size() >= 64)
            {
                gpu.Pipelines.clear();
                gpu.PipelinesByHash.clear();
            }
            pipeline = created.Get();
            gpu.Pipelines.emplace(shader, std::move(created));
            return true;
        }
    }

    bool SupportsGPU(const Emitter& emitter, std::string& diagnostic)
    {
        diagnostic.clear();
        for (const auto& module : emitter.Modules)
        {
            if (module.Enabled && module.Kind == ModuleKind::CustomGraph &&
                module.ExecutionStage == Stage::ParticleUpdate)
            {
                for (const auto& node : module.Graph.Nodes)
                {
                    if (!SupportsGraphNode(node.Kind))
                    {
                        diagnostic = "GPU custom graph has an unsupported node: " +
                                     std::string(MaterialGraph::Definition(node.Kind).Name);
                        return false;
                    }
                }
            }
        }
        return true;
    }

    bool UpdateGPU(const std::vector<GPUEmitterUpdate>& updates, std::vector<Particle>& particles,
                   float time, float seconds, std::string& diagnostic)
    {
        diagnostic.clear();
        if (updates.empty() || particles.empty())
        {
            return true;
        }

        if (!Initialize(diagnostic))
        {
            return false;
        }
        auto& gpu = *state;
        auto& dispatches = gpu.ScratchDispatches;
        dispatches.resize(updates.size());
        for (auto& dispatch : dispatches)
        {
            dispatch.Indices.clear();
            dispatch.First = 0;
            dispatch.UniformOffset = 0;
            dispatch.Pipeline = nullptr;
        }

        uint64_t cachedEmitterId = 0;
        size_t cachedSlot = updates.size();
        for (size_t i = 0; i < particles.size(); ++i)
        {
            const uint64_t emitterId = particles[i].EmitterId;
            if (cachedSlot < updates.size() && cachedEmitterId == emitterId)
            {
                dispatches[cachedSlot].Indices.push_back(i);
                continue;
            }
            for (size_t u = 0; u < updates.size(); ++u)
            {
                if (updates[u].Source->Id == emitterId)
                {
                    cachedEmitterId = emitterId;
                    cachedSlot = u;
                    dispatches[u].Indices.push_back(i);
                    break;
                }
            }
        }

        auto& packed = gpu.ScratchPacked;
        using Uniform = std::array<float, 4>;
        auto& uniforms = gpu.ScratchUniforms;
        packed.clear();
        uniforms.clear();
        // CPU-only emitters share the particle array but never enter this upload.
        size_t gpuCount = 0;
        for (const auto& dispatch : dispatches)
        {
            gpuCount += dispatch.Indices.size();
        }
        const size_t capacity = packed.capacity();
        if (gpuCount > capacity)
        {
            // Amortize a slowly growing GPU population without reserving past the live population.
            const size_t limit = (std::min)(particles.size(), packed.max_size());
            const size_t growth = (std::min)(capacity / 2, limit - capacity);
            packed.reserve((std::max)(gpuCount, capacity + growth));
        }
        for (size_t i = 0; i < updates.size(); ++i)
        {
            auto& dispatch = dispatches[i];
            if (dispatch.Indices.empty())
            {
                continue;
            }
            const auto& emitter = *updates[i].Source;
            System resolved;
            resolved.Parameters = updates[i].Parameters;
            dispatch.First = packed.size();
            for (const size_t index : dispatch.Indices)
            {
                const auto& particle = particles[index];
                packed.push_back({{particle.Position.x, particle.Position.y, particle.Position.z, particle.Age},
                                  {particle.Velocity.x, particle.Velocity.y, particle.Velocity.z, particle.Lifetime},
                                  particle.Color,
                                  {particle.Size, particle.InitialSize, float(particle.Id % 10000),
                                   std::bit_cast<float>(static_cast<uint32_t>(particle.Id))},
                                  particle.InitialColor, {}, {}, {particle.Custom.x, particle.Custom.y, 0, 0}});
            }

            dispatch.UniformOffset = uniforms.size() * sizeof(Uniform);
            for (const auto& parameter : resolved.Parameters)
            {
                uniforms.push_back(parameter.Value);
            }
            for (const auto& module : emitter.Modules)
            {
                uniforms.push_back(Values(resolved, module));
                uniforms.push_back(module.Secondary);
            }
            if (uniforms.size() * sizeof(Uniform) == dispatch.UniformOffset)
            {
                uniforms.emplace_back();
            }
            const uint64_t emitterHash = HashEmitterShader(resolved, emitter);
            if (const auto cachedPipeline = gpu.PipelinesByHash.find(emitterHash);
                cachedPipeline != gpu.PipelinesByHash.end())
            {
                dispatch.Pipeline = cachedPipeline->second;
            }
            else
            {
                const auto shader = Shader(resolved, emitter, diagnostic);
                if (shader.empty() || !Pipeline(gpu, shader, dispatch.Pipeline, diagnostic))
                {
                    return false;
                }
                gpu.PipelinesByHash.emplace(emitterHash, dispatch.Pipeline);
            }
        }
        if (packed.empty())
        {
            return true;
        }

        const size_t bytes = packed.size() * sizeof(GPUReferenceParticle);
        const size_t parameterOffset = (bytes + 255) & ~size_t(255);
        const size_t uniformBytes = uniforms.size() * sizeof(Uniform);
        if (!Allocate(gpu, parameterOffset + uniformBytes, diagnostic))
        {
            return false;
        }
        std::memcpy(gpu.MappedUpload, packed.data(), bytes);
        if (uniformBytes)
        {
            std::memcpy(gpu.MappedUpload + parameterOffset, uniforms.data(), uniformBytes);
        }
        if (!Result(gpu.Allocator->Reset(), "allocator reset", diagnostic) ||
            !Result(gpu.List->Reset(gpu.Allocator.Get(), nullptr), "list reset", diagnostic))
        {
            return false;
        }
        gpu.List->CopyBufferRegion(gpu.Buffer.Get(), 0, gpu.Upload.Get(), 0, bytes);
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(gpu.Buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        gpu.List->ResourceBarrier(1, &barrier);
        gpu.List->SetComputeRootSignature(gpu.Root.Get());
        gpu.List->SetComputeRootUnorderedAccessView(0, gpu.Buffer->GetGPUVirtualAddress());

        struct Constants
        {
            uint32_t Count;
            float Time, Seconds;
            uint32_t FirstParticle;
        };
        for (const auto& dispatch : dispatches)
        {
            if (dispatch.Indices.empty())
            {
                continue;
            }
            const auto count = static_cast<uint32_t>(dispatch.Indices.size());
            const Constants constants{count, time, seconds, static_cast<uint32_t>(dispatch.First)};
            gpu.List->SetPipelineState(dispatch.Pipeline);
            gpu.List->SetComputeRootShaderResourceView(
                2, gpu.Upload->GetGPUVirtualAddress() + parameterOffset + dispatch.UniformOffset);
            gpu.List->SetComputeRoot32BitConstants(1, 4, &constants, 0);
            gpu.List->Dispatch((count + 63) / 64, 1, 1);
        }
        barrier = CD3DX12_RESOURCE_BARRIER::Transition(gpu.Buffer.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
        gpu.List->ResourceBarrier(1, &barrier);
        gpu.List->CopyBufferRegion(gpu.Readback.Get(), 0, gpu.Buffer.Get(), 0, bytes);
        barrier = CD3DX12_RESOURCE_BARRIER::Transition(gpu.Buffer.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                       D3D12_RESOURCE_STATE_COPY_DEST);
        gpu.List->ResourceBarrier(1, &barrier);
        if (!Result(gpu.List->Close(), "list close", diagnostic))
        {
            return false;
        }
        ID3D12CommandList* lists[]{gpu.List.Get()};
        gpu.Queue->ExecuteCommandLists(1, lists);
        ++gpu.Submitted;
        if (!Result(gpu.Queue->Signal(gpu.Fence.Get(), gpu.Submitted), "queue signal", diagnostic) ||
            !Wait(gpu, diagnostic))
        {
            return false;
        }
        const auto* results = reinterpret_cast<const GPUReferenceParticle*>(gpu.MappedReadback);
        // Packing and submission use this same dispatch order. Retain the per-dispatch
        // indices for scatter instead of materializing a second index for every particle.
        for (const auto& dispatch : dispatches)
        {
            size_t i = dispatch.First;
            for (const size_t index : dispatch.Indices)
            {
                auto& particle = particles[index];
                const auto& result = results[i++];
                particle.Position = {result.PositionAge.x, result.PositionAge.y, result.PositionAge.z};
                particle.Age = result.PositionAge.w;
                particle.Velocity = {result.VelocityLifetime.x, result.VelocityLifetime.y, result.VelocityLifetime.z};
                particle.Lifetime = result.VelocityLifetime.w;
                particle.Color = result.Color;
                particle.Size = result.SizeInitialSeed.x;
                particle.ImpactNormal = {result.Impact.x, result.Impact.y, result.Impact.z};
                particle.ImpactSpeed = result.Impact.w;
                particle.Custom = {result.Custom.x, result.Custom.y};
                particle.ImpactVelocity = {result.ImpactVelocity.x, result.ImpactVelocity.y, result.ImpactVelocity.z};
                if (!std::isfinite(particle.Position.x) || !std::isfinite(particle.Position.y) ||
                    !std::isfinite(particle.Position.z) || !std::isfinite(particle.Size) ||
                    !std::isfinite(particle.Color.x) || !std::isfinite(particle.Color.y) ||
                    !std::isfinite(particle.Color.z) || !std::isfinite(particle.Color.w))
                {
                    diagnostic = "Niagara GPU produced non-finite particle data; playback stopped.";
                    return false;
                }
            }
        }
        return true;
    }

    void ShutdownGPU()
    {
        if (!state)
        {
            return;
        }
        std::string diagnostic;
        if (Wait(*state, diagnostic))
        {
            state.reset();
        }
        else
        {
            Debug::Log("%s\n", diagnostic.c_str());
        }
    }
}


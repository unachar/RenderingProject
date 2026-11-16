#include "pch.h"
#include "vertexdeformation.h"
#include "vertexdeformationmath.h"
#include "componentmanager.h"
#include "graphicsdevice.h"
#include "modelmanager.h"
#include "materialmanager.h"
#include "texturemanager.h"
#include "frameconstants.h"
#include "world.h"
#include "renderprofiler.h"
#include "gpuscene/gpuscenechanges.h"
#include <map>
#include <set>
#include <tuple>
#include <cmath>

namespace
{
    using GeometryKey = tuple<EntityID, UINT, int>;
    constexpr UINT kPrimitiveMesh = UINT_MAX;
    constexpr UINT kFrameCount = 3;
    constexpr UINT kConstantSize = 256;

    struct MotionConstants
    {
        XMFLOAT4 AmplitudeAndPhase{};
        XMFLOAT4 Parameters{}; // 空間周波数、ノイズ時刻、方式、シードのビット列。
    };

    struct Constants
    {
        MotionConstants Current;
        MotionConstants Previous;
        XMUINT4 Geometry{};
        XMFLOAT4 Displacement{}; // amplitude, current U, current V, previous U
        XMFLOAT4 DisplacementPrevious{}; // previous V
    };

    static_assert(sizeof(Constants) <= kConstantSize);

    struct FrameGeometry
    {
        ComPtr<ID3D12Resource> Base;
        ComPtr<ID3D12Resource> HeightMap;
        ComPtr<ID3D12Resource> Current;
        ComPtr<ID3D12Resource> Previous;
        ComPtr<ID3D12Resource> ConstantBuffer;
        D3D12_VERTEX_BUFFER_VIEW View{};
        UINT64 Revision = 0;
        int StaticTexture = -1;
        float StaticScale = 0;
    };

    struct History
    {
        UINT64 BaseAddress = 0;
        MotionConstants Motion{};
        double Time = 0;
        bool Valid = false;
    };

    array<map<GeometryKey, FrameGeometry>, kFrameCount> g_Frames;
    map<GeometryKey, History> g_History;
    ComPtr<ID3D12RootSignature> g_Root;
    ComPtr<ID3D12PipelineState> g_Pipeline;
    UINT g_FrameIndex = 0;
    UINT g_Dispatches = 0;
    UINT64 g_Revision = 0;
    bool g_HasDisplacedPlane = false;

    bool Initialize()
    {
        if (g_Pipeline)
        {
            return true;
        }
        ID3D12Device* device = GraphicsDevice::GetDevice();
        if (!device)
        {
            return false;
        }
        CD3DX12_DESCRIPTOR_RANGE textureRange;
        textureRange.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1);
        CD3DX12_ROOT_PARAMETER parameters[5];
        parameters[0].InitAsShaderResourceView(0);
        parameters[1].InitAsUnorderedAccessView(0);
        parameters[2].InitAsUnorderedAccessView(1);
        parameters[3].InitAsConstantBufferView(0);
        parameters[4].InitAsDescriptorTable(1, &textureRange);
        const CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
        const CD3DX12_ROOT_SIGNATURE_DESC description(5, parameters, 1, &sampler);
        ComPtr<ID3DBlob> serialized, errors;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
            FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                               IID_PPV_ARGS(&g_Root))))
        {
            return false;
        }
        ComPtr<ID3DBlob> shader;
        if (FAILED(D3DCompileFromFile(L"shader/hlsl/VertexDeformationCS.hlsl", nullptr,
                                      D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_6_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors)))
        {
            if (errors)
            {
                Debug::Log("Vertex deformation: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
            }
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = g_Root.Get();
        pipeline.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        return SUCCEEDED(device->CreateComputePipelineState(&pipeline, IID_PPV_ARGS(&g_Pipeline)));
    }

    bool Allocate(FrameGeometry& geometry, ID3D12Resource* base, const D3D12_VERTEX_BUFFER_VIEW& view)
    {
        if (geometry.Base.Get() == base && geometry.View.SizeInBytes == view.SizeInBytes && geometry.Current)
        {
            return true;
        }
        FrameGeometry created;
        created.Base = base;
        created.View = view;
        const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto vertexDescription =
            CD3DX12_RESOURCE_DESC::Buffer(view.SizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto* device = GraphicsDevice::GetDevice();
        const array<ComPtr<ID3D12Resource>*, 2> outputs = {addressof(created.Current), addressof(created.Previous)};
        for (auto* output : outputs)
        {
            if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &vertexDescription,
                                                       D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, nullptr,
                                                       IID_PPV_ARGS(output->ReleaseAndGetAddressOf()))))
            {
                return false;
            }
        }
        created.Current->SetName(L"Procedural Current Vertices");
        created.Previous->SetName(L"Procedural Previous Vertices");
        const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto constantDescription = CD3DX12_RESOURCE_DESC::Buffer(kConstantSize);
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &constantDescription,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&created.ConstantBuffer))))
        {
            return false;
        }
        geometry = move(created);
        return true;
    }

    MotionConstants PackMotion(const ProceduralMotionComponent& motion)
    {
        MotionConstants result;
        const double cycles = motion.Time * motion.Speed;
        const float phase = isfinite(cycles) ? static_cast<float>(remainder(cycles, 1.0) * XM_2PI) : 0;
        const float noiseTime = isfinite(cycles) ? static_cast<float>(remainder(cycles, 8192.0)) : 0;
        const auto amplitude = [](float value) {
            return isfinite(value) ? clamp(value, -100.0f, 100.0f) : 0.0f;
        };
        result.AmplitudeAndPhase = {amplitude(motion.Amplitude.x), amplitude(motion.Amplitude.y),
                                    amplitude(motion.Amplitude.z), phase};
        float seedBits;
        memcpy(&seedBits, &motion.Seed, sizeof(seedBits));
        result.Parameters = {isfinite(motion.SpatialFrequency) ? clamp(motion.SpatialFrequency, 0.001f, 4.0f) : 0.3f,
                             noiseTime, static_cast<float>(motion.Method), seedBits};
        return result;
    }

    const MaterialRuntime* DisplacementMaterial(EntityID entity, size_t section)
    {
        if (!ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            return nullptr;
        }
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const AssetHandle handle = MaterialManager::Resolve(material, section).RuntimeHandle;
        const auto* runtime = handle ? MaterialManager::FindRuntime(handle) : nullptr;
        if (!runtime || !runtime->Editing.DisplacementMap || runtime->Editing.DisplacementScale == 0)
        {
            return nullptr;
        }
        return runtime;
    }

    void DispatchGeometry(ID3D12GraphicsCommandList* commandList, const GeometryKey& key, ID3D12Resource* base,
                          const D3D12_VERTEX_BUFFER_VIEW& view, const ProceduralMotionComponent& motion,
                          const MaterialRuntime* displacementRuntime, bool subdividePlane = false)
    {
        if (!base || view.StrideInBytes != sizeof(Vertex) || view.SizeInBytes == 0)
        {
            return;
        }
        auto* heap = FrameConstants::GetCbvHeap();
        if (!heap)
        {
            return;
        }
        const auto* displacement = displacementRuntime ? &displacementRuntime->Editing : nullptr;
        const int texture = displacementRuntime ? displacementRuntime->DisplacementTextureDescriptor : -1;
        auto heightMap = texture >= 0 ? TextureManager::GetTextureResource(texture) : nullptr;
        const auto errorMap = TextureManager::GetTextureResource(TextureManager::GetErrorTextureIndex());
        const bool useDisplacement = heightMap && heightMap.Get() != errorMap.Get();
        if (!motion.Enabled && !useDisplacement)
        {
            return;
        }
        // Plane の各三角形を GPU で 8×8 に分割し、面の内側でも高さをサンプルする。
        constexpr UINT planeGrid = 8;
        const bool basePlane = subdividePlane && view.SizeInBytes / view.StrideInBytes == 6;
        const UINT grid = useDisplacement && basePlane ? planeGrid : 1;
        if (view.SizeInBytes > UINT_MAX / (grid * grid))
        {
            return;
        }
        auto outputView = view;
        outputView.SizeInBytes *= grid * grid;
        FrameGeometry& geometry = g_Frames[g_FrameIndex][key];
        if (!Allocate(geometry, base, outputView))
        {
            return;
        }
        const bool staticDisplacement = useDisplacement && !motion.Enabled &&
            displacement->DisplacementScroll[0] == 0 && displacement->DisplacementScroll[1] == 0;
        if (staticDisplacement && geometry.StaticTexture == texture && geometry.HeightMap.Get() == heightMap.Get() &&
            geometry.StaticScale == displacement->DisplacementScale)
        {
            geometry.Revision = g_Revision;
            return;
        }

        History& history = g_History[key];
        Constants constants;
        constants.Current = motion.Enabled ? PackMotion(motion) : MotionConstants{};
        const bool reset = !history.Valid || history.BaseAddress != view.BufferLocation || motion.Time < history.Time;
        constants.Previous = reset ? constants.Current : history.Motion;
        constants.Geometry = {outputView.SizeInBytes / view.StrideInBytes, view.StrideInBytes,
                              useDisplacement ? 1u : 0u, grid};
        if (useDisplacement)
        {
            const double now = motion.Time;
            const double previous = reset ? now : history.Time;
            const auto offset = [&](size_t axis, double time) {
                return static_cast<float>(std::remainder(displacement->DisplacementScroll[axis] * time, 1.0));
            };
            constants.Displacement = {displacement->DisplacementScale, offset(0, now), offset(1, now), offset(0, previous)};
            constants.DisplacementPrevious.x = offset(1, previous);
        }
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(geometry.ConstantBuffer->Map(0, &noRead, &mapped)))
        {
            return;
        }
        memcpy(mapped, &constants, sizeof(constants));
        geometry.ConstantBuffer->Unmap(0, nullptr);

        D3D12_HEAP_PROPERTIES heapProperties{};
        base->GetHeapProperties(&heapProperties, nullptr);
        const bool uploadBase = heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD;
        vector<D3D12_RESOURCE_BARRIER> barriers;
        if (useDisplacement)
        {
            barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(heightMap.Get(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
        if (!uploadBase)
        {
            barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(
                base, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE));
        }
        barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(geometry.Current.Get(),
                                                                D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(geometry.Previous.Get(),
                                                                D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
        commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        commandList->SetComputeRootSignature(g_Root.Get());
        commandList->SetPipelineState(g_Pipeline.Get());
        commandList->SetComputeRootShaderResourceView(0, view.BufferLocation);
        commandList->SetComputeRootUnorderedAccessView(1, geometry.Current->GetGPUVirtualAddress());
        commandList->SetComputeRootUnorderedAccessView(2, geometry.Previous->GetGPUVirtualAddress());
        commandList->SetComputeRootConstantBufferView(3, geometry.ConstantBuffer->GetGPUVirtualAddress());
        ID3D12DescriptorHeap* heaps[]{heap};
        commandList->SetDescriptorHeaps(1, heaps);
        const UINT increment = GraphicsDevice::GetDevice()->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        const UINT descriptor = useDisplacement ? static_cast<UINT>(texture)
                                                : static_cast<UINT>(TextureManager::GetDefaultTextureIndex());
        commandList->SetComputeRootDescriptorTable(4,
            CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(), descriptor, increment));
        const UINT groups = (constants.Geometry.x + 63u) / 64u;
        commandList->Dispatch((min)(groups, 65535u), (groups + 65534u) / 65535u, 1);
        for (auto& barrier : barriers)
        {
            swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        }
        commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        history = {view.BufferLocation, constants.Current, motion.Time, true};
        geometry.Revision = g_Revision;
        geometry.HeightMap = std::move(heightMap);
        geometry.StaticTexture = staticDisplacement ? texture : -1;
        geometry.StaticScale = staticDisplacement ? displacement->DisplacementScale : 0;
        ++g_Dispatches;
    }

    bool Resolve(const GeometryKey& key, VertexDeformationView& output)
    {
        if (!VertexDeformation::IsRequested(get<0>(key)))
        {
            return false;
        }
        const auto found = g_Frames[g_FrameIndex].find(key);
        if (found == g_Frames[g_FrameIndex].end() || found->second.Revision != g_Revision)
        {
            return false;
        }
        const auto& geometry = found->second;
        output.CurrentResource = geometry.Current.Get();
        output.PreviousResource = geometry.Previous.Get();
        output.CurrentView = geometry.View;
        output.PreviousView = geometry.View;
        output.CurrentView.BufferLocation = geometry.Current->GetGPUVirtualAddress();
        output.PreviousView.BufferLocation = geometry.Previous->GetGPUVirtualAddress();
        output.GeometryRevision = geometry.Revision;
        return true;
    }
}

bool VertexDeformation::PreparePipeline()
{
    return Initialize();
}

bool VertexDeformation::HasDisplacedPlane()
{
    return g_HasDisplacedPlane;
}

bool VertexDeformation::IsRequested(EntityID entity)
{
    if (!Registry::IsAlive(entity) || ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        return false;
    }
    if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        if (motion.Enabled && motion.Target == Procedural::MotionTarget::MeshVertices)
        {
            return true;
        }
    }
    if (DisplacementMaterial(entity, 0))
    {
        return true;
    }
    if (ComponentManager::HasComponent<StaticModelComponent>(entity) &&
        ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        const auto& slots = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity).MaterialSlots;
        for (size_t i = 1; i < slots.size(); ++i)
        {
            if (DisplacementMaterial(entity, i))
            {
                return true;
            }
        }
    }
    return false;
}

void VertexDeformation::PrepareFrame(ID3D12GraphicsCommandList* commandList, UINT frameIndex)
{
    g_FrameIndex = frameIndex % kFrameCount;
    g_Dispatches = 0;
    ++g_Revision;
    if (!commandList || !Initialize())
    {
        return;
    }
    RenderProfiler::ScopedEvent profile("Procedural Vertices", commandList);
    set<GeometryKey> live;
    set<EntityID> candidates;
    bool hasDisplacedPlane = false;
    for (EntityID entity : World::GetView<ProceduralMotionComponent>())
    {
        candidates.insert(entity);
    }
    for (EntityID entity : World::GetView<MaterialComponent>())
    {
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        if (material.RuntimeHandle || !material.MaterialSlots.empty())
        {
            candidates.insert(entity);
        }
    }
    for (EntityID entity : candidates)
    {
        if (!IsRequested(entity))
        {
            continue;
        }
        ProceduralMotionComponent motion{};
        motion.Enabled = false;
        motion.Time = MaterialManager::GraphTime();
        if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
        {
            const auto& configured = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
            if (configured.Enabled && configured.Target == Procedural::MotionTarget::MeshVertices)
            {
                motion = configured;
            }
        }
        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            const auto& modelComponent = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
            const auto* model = ModelManager::GetStaticModel(modelComponent.ModelId);
            if (!model)
            {
                continue;
            }
            for (UINT meshIndex = 0; meshIndex < model->GetMeshCount(); ++meshIndex)
            {
                const auto& mesh = model->GetMeshData(meshIndex);
                const auto* displacement = DisplacementMaterial(entity, meshIndex);
                if (!motion.Enabled && !displacement)
                {
                    continue;
                }
                GeometryKey key(entity, meshIndex, -1);
                live.insert(key);
                DispatchGeometry(commandList, key, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion, displacement);
                for (int outlineMode = 0; outlineMode < kToonOutlineModeCount; ++outlineMode)
                {
                    if (!mesh.TeoVertexBuffers[outlineMode])
                    {
                        continue;
                    }
                    key = {entity, meshIndex, outlineMode};
                    live.insert(key);
                    DispatchGeometry(commandList, key, mesh.TeoVertexBuffers[outlineMode].Get(),
                                     mesh.TeoVertexBufferViews[outlineMode], motion, displacement);
                }
            }
        }
        else if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
            const GeometryKey key(entity, kPrimitiveMesh, -1);
            live.insert(key);
            const auto* displacement = DisplacementMaterial(entity, 0);
            const bool isPlane = mesh.PrimitiveType == static_cast<int>(ObjectType::PLANE);
            hasDisplacedPlane |= isPlane && displacement != nullptr;
            DispatchGeometry(commandList, key, mesh.VertexBuffer.Get(), mesh.VertexBufferView, motion,
                             displacement, isPlane);
        }
    }
    if (hasDisplacedPlane != g_HasDisplacedPlane)
    {
        g_HasDisplacedPlane = hasDisplacedPlane;
        for (EntityID entity : World::GetView<StaticModelComponent, MaterialComponent>())
        {
            if (IsRequested(entity))
            {
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
            }
        }
    }
    // フェンスが完了したのは現在のフレームスロットだけ。他のスロットは安全になるまで旧バッファを保持する。
    for (auto it = g_Frames[g_FrameIndex].begin(); it != g_Frames[g_FrameIndex].end();)
    {
        if (!live.count(it->first))
        {
            it = g_Frames[g_FrameIndex].erase(it);
        }
        else
        {
            ++it;
        }
    }
    for (auto it = g_History.begin(); it != g_History.end();)
    {
        if (!live.count(it->first))
        {
            it = g_History.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

bool VertexDeformation::TryResolveMesh(EntityID entity, VertexDeformationView& output)
{
    return Resolve({entity, kPrimitiveMesh, -1}, output);
}

bool VertexDeformation::TryResolveStaticMesh(EntityID entity, UINT meshIndex, VertexDeformationView& output,
                                             int outlineMode)
{
    return Resolve({entity, meshIndex, outlineMode}, output);
}

bool VertexDeformation::TryGetLocalBounds(EntityID entity, XMFLOAT3& center, XMFLOAT3& extents)
{
    if (!IsRequested(entity))
    {
        return false;
    }
    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto* model =
            ModelManager::GetStaticModel(ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId);
        if (!model)
        {
            return false;
        }
        center = model->GetAabbCenter();
        extents = model->GetAabbExtents();
    }
    else if (ComponentManager::HasComponent<MeshComponent>(entity))
    {
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        if (!mesh.HasLocalBounds)
        {
            return false;
        }
        center = mesh.LocalBoundsCenter;
        extents = mesh.LocalBoundsExtents;
    }
    else
    {
        return false;
    }
    float displacementPadding = 0;
    const auto* displacement = DisplacementMaterial(entity, 0);
    if (displacement)
    {
        displacementPadding = std::abs(displacement->Editing.DisplacementScale);
    }
    if (ComponentManager::HasComponent<MaterialComponent>(entity))
    {
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        for (size_t i = 1; i < material.MaterialSlots.size(); ++i)
        {
            if (const auto* section = DisplacementMaterial(entity, i))
            {
                displacementPadding = (std::max)(displacementPadding, std::abs(section->Editing.DisplacementScale));
            }
        }
    }
    extents.x += displacementPadding;
    extents.y += displacementPadding;
    extents.z += displacementPadding;
    if (!ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        return true;
    }
    const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
    const auto padding =
        Procedural::GetDeformationBoundsPadding({motion.Method,
                                                 {motion.Amplitude.x, motion.Amplitude.y, motion.Amplitude.z},
                                                 motion.Speed,
                                                 motion.SpatialFrequency,
                                                 motion.Seed});
    extents.x += padding.X;
    extents.y += padding.Y;
    extents.z += padding.Z;
    return true;
}

void VertexDeformation::ResetHistory(EntityID entity)
{
    for (auto& [key, history] : g_History)
    {
        if (get<0>(key) == entity)
        {
            history.Valid = false;
        }
    }
}

void VertexDeformation::Shutdown()
{
    g_Frames = {};
    g_History.clear();
    g_Pipeline.Reset();
    g_Root.Reset();
    g_Dispatches = 0;
    g_Revision = 0;
    g_HasDisplacedPlane = false;
}

UINT VertexDeformation::GetDispatchCount()
{
    return g_Dispatches;
}

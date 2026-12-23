#include "pch.h"
#include "envflags.h"
#include "camera.h"
#include "temporalhistorycontext.h"
#include <type_traits>
#include <map>
#include "materialmanager.h"
#include "raytracingscene.h"
#include "raytracing.h"
#include "materialsystem.h"
#include "world.h"
#include "modelmanager.h"
#include "sun.h"
#include "vertexdeformation.h"
#include "texturemanager.h"
#include "materialgraphshader.h"
#include "editorvisibility.h"
#include "proceduralinstances.h"

namespace
{
    // 発光の動的ベイクに渡す視点（GatherRaytracingGeometry の最初に 1 回だけ求める）
    struct DynamicEmissionView
    {
        bool Valid = false;
        XMFLOAT3 Camera{};
        XMFLOAT4X4 View{};
        float Time = 0.0f;
    };
    DynamicEmissionView g_DynamicEmissionView;

    void PrepareDynamicEmissionView()
    {
        auto& view = g_DynamicEmissionView;
        view = DynamicEmissionView{};
        const EntityID camera = Camera::GetCameraEntity();
        if (!ComponentManager::HasComponent<TransformComponent>(camera))
        {
            return;
        }
        view.Camera = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
        XMMATRIX viewMatrix = XMMatrixIdentity(), projection = XMMatrixIdentity();
        Camera::GetCameraMatrices(camera, viewMatrix, projection);
        XMStoreFloat4x4(&view.View, viewMatrix);
        view.Time = MaterialManager::GraphTime();
        view.Valid = true;
    }

    // マテリアルグラフの Emissive がカメラ距離 / Time で変わるとき、GI・反射・Lumen が読む発光を
    // オブジェクトごとに焼き直したテクスチャへ差し替える（ラスターの表面はもともと画素ごとに評価している）
    void ApplyDynamicEmission(RaytracingGeometry& geometry, EntityID entity, size_t slot)
    {
        if (!g_DynamicEmissionView.Valid)
        {
            return;
        }
        const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const AssetHandle handle = MaterialManager::SlotHandle(source, slot);
        MaterialManager::DynamicEmissionSource emission;
        if (handle == 0 || !MaterialManager::GetDynamicEmissionSource(handle, emission))
        {
            return;
        }
        const auto& view = g_DynamicEmissionView;
        MaterialGraphGpu::DynamicEmissionRequest request;
        // 視点に依存しない動的発光はマテリアルアセット単位で共有し、同一マテリアルを持つ複数オブジェクトの重複ベイクを省く。
        constexpr uint64_t kSharedMaterialKeyBit = 1ull << 62;
        if (emission.UsesView)
        {
            request.Key = (static_cast<uint64_t>(entity) << 32) | static_cast<uint64_t>(slot & 0xFFFFFFFFu);
        }
        else
        {
            request.Key = kSharedMaterialKeyBit | static_cast<uint64_t>(handle);
        }
        request.Program = emission.Program;
        request.ProgramHash = emission.Hash;
        request.UsesTime = emission.UsesTime;
        request.UsesView = emission.UsesView;
        request.Time = view.Time;
        if (emission.UsesView)
        {
            // オブジェクトの基準点 = ワールド行列の平行移動（オブジェクトの原点）
            const XMVECTOR center = XMVectorSet(geometry.World._41, geometry.World._42, geometry.World._43, 1.0f);
            request.Camera = {view.Camera.x, view.Camera.y, view.Camera.z};
            request.Distance = XMVectorGetX(XMVector3Length(center - XMLoadFloat3(&view.Camera)));
            request.Depth = XMVectorGetZ(XMVector3TransformCoord(center, XMLoadFloat4x4(&view.View)));
        }
        MaterialGraphGpu::DynamicEmissionTexture texture;
        if (!MaterialGraphGpu::RequestDynamicEmission(request, texture) || !texture.Texture)
        {
            return; // まだ焼けていない：このフレームは従来のベイク値
        }
        // 焼いた値は正規化していない HDR の発光なので、色 × 強度は 1 にする
        geometry.BakedEmission = geometry.Emission;
        geometry.Emission = XMFLOAT4{1.0f, 1.0f, 1.0f, 1.0f};
        geometry.EmissionTexture = texture.Texture;
        geometry.EmissionResidentMip = 0;
        geometry.EmissionRevision = texture.Revision;
    }

    // マテリアルグラフの不透明度マスク（Time で動く Dissolve など）でアルファテストの影を落とすとき、
    // 影レイが読むテクスチャを、マスクをオブジェクトごとに焼き直したテクスチャへ差し替える。
    // 影レイはグラフを評価できず、差し替えないとベイク時刻のマスク（ほぼ不透明）のまま影が落ちる。
    void ApplyDynamicShadowMask(RaytracingGeometry& geometry, EntityID entity, size_t slot)
    {
        geometry.ShadowTexture.Reset();
        if (!g_DynamicEmissionView.Valid || !Raytracing::UsesMaterialRayShadows())
        {
            return;
        }
        if (geometry.ShadowMode != static_cast<UINT>(MaterialShadowMode::AlphaTest))
        {
            return;
        }
        if (!ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            return;
        }
        const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const AssetHandle handle = MaterialManager::SlotHandle(source, slot);
        MaterialManager::DynamicOpacitySource opacity;
        if (handle == 0 || !MaterialManager::GetDynamicOpacitySource(handle, opacity))
        {
            return;
        }
        MaterialGraphGpu::DynamicEmissionRequest request;
        // 不透明度マスクは視点非依存のためマテリアルアセット単位で共有し、発光キーと分離するため最上位ビットを立てる。
        constexpr uint64_t kOpacityKeyBit = 1ull << 63;
        constexpr uint64_t kSharedMaterialKeyBit = 1ull << 62;
        request.Key = kOpacityKeyBit | kSharedMaterialKeyBit | static_cast<uint64_t>(handle);
        request.BakeMode = MaterialGraphGpu::Mode::DynamicOpacity;
        request.Program = opacity.Program;
        request.ProgramHash = opacity.Hash;
        request.UsesTime = opacity.UsesTime;
        request.Time = g_DynamicEmissionView.Time;
        MaterialGraphGpu::DynamicEmissionTexture texture;
        if (!MaterialGraphGpu::RequestDynamicEmission(request, texture) || !texture.Texture)
        {
            return; // まだ焼けていない：このフレームは従来のベイク済みテクスチャ
        }
        geometry.ShadowTexture = texture.Texture;
    }

    // 反射の二次ヒットでマテリアルグラフをラスターと同じ VM で評価するための情報。
    // 範囲と乱数の種は MaterialBindings::FillObjectConstants と同じ規則で作る。
    void SetMaterialGraph(RaytracingGeometry& geometry, EntityID entity, const MaterialComponent& material)
    {
        geometry.GraphProgramID = material.GraphProgramID;
        if (geometry.GraphProgramID < 0)
        {
            return;
        }
        geometry.GraphMaterial = material.RuntimeHandle;
        // 反射にだけ映っているときも、プログラムの時刻（ヘッダー）を進め続ける
        MaterialManager::MarkUsed(material.RuntimeHandle);
        geometry.GraphSeed = static_cast<UINT>(entity & 0xFFFFFFu);
        geometry.GraphHasBounds = false;
        if (ComponentManager::HasComponent<AABBComponent>(entity))
        {
            const auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
            if (bounds.Extents.x > 0.0f || bounds.Extents.y > 0.0f || bounds.Extents.z > 0.0f)
            {
                geometry.GraphBoundsCenter = bounds.Center;
                geometry.GraphBoundsExtents = bounds.Extents;
                geometry.GraphHasBounds = true;
            }
        }
        geometry.GraphHasSeed = geometry.GraphHasBounds || geometry.GraphSeed != 0;
    }

    void SetMaterial(RaytracingGeometry& geometry, EntityID entity, int modelTexture = -1, size_t slot = 0)
    {
        geometry.MediumID = static_cast<UINT>(entity);
        if (ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            const auto& material =
                MaterialManager::Resolve(ComponentManager::GetComponentUnchecked<MaterialComponent>(entity), slot);
            if (material.RuntimeHandle != 0)
            {
                geometry.Noise = material.Noise;
                geometry.NoiseNormalScale = material.NormalScale;
                geometry.BaseColor = material.BaseColor;
                geometry.Emission = {material.EmissiveColor.x, material.EmissiveColor.y, material.EmissiveColor.z,
                                     material.EmissiveIntensity};
                geometry.EmissionTexture = TextureManager::GetTextureResource(material.EmissiveTextureID);
                if (geometry.EmissionTexture)
                {
                    TextureManager::TouchTexture(material.EmissiveTextureID);
                    geometry.EmissionResidentMip = TextureManager::GetTextureResidentMip(material.EmissiveTextureID);
                }
                // ラスターの POM と同じ条件（不透明・深さ > 0・高さマップあり）。
                if (material.ParallaxDepth > 0.0f && (material.HeightTextureID >= 0 || material.Noise[2].Width != 0) &&
                    material.AssetSurface == MaterialSurface::Opaque &&
                    !MaterialSystem::IsTransparentMaterial(material))
                {
                    geometry.HeightTexture = TextureManager::GetTextureResource(material.HeightTextureID);
                    if (geometry.HeightTexture || material.Noise[2].Width != 0)
                    {
                        TextureManager::TouchTexture(material.HeightTextureID);
                        geometry.HeightResidentMip = TextureManager::GetTextureResidentMip(material.HeightTextureID);
                        geometry.ParallaxDepth = (std::min)(material.ParallaxDepth, 0.2f);
                    }
                }
            }
            const bool transparent = MaterialSystem::IsTransparentMaterial(material);
            const MaterialShadowMode resolvedShadowMode = MaterialSystem::ResolveShadowMode(material);
            geometry.IOR = material.IOR;
            geometry.Transmission = transparent ? material.Transmission : 0.0f;
            geometry.Absorption = material.AbsorptionCoefficient;
            geometry.Thickness = material.Thickness;
            geometry.TransmissionRoughness = material.TransmissionRoughness;
            geometry.Fresnel = material.Fresnel;
            geometry.UsesAssetMaterial = material.RuntimeHandle != 0;
            if (geometry.UsesAssetMaterial)
            {
                ApplyDynamicEmission(geometry, entity, slot);
                SetMaterialGraph(geometry, entity, material);
            }
            else
            {
                geometry.BaseColor = {1, 1, 1, 1};
                geometry.Emission = {};
                // ApplyAssetMaterial と同じく、アセットなしの不透明面は頂点色・テクスチャに色を乗算する。
                // アルファや透過影、動画モニターなどの動的な上書きは従来通り。
                if (!material.LiveSurfaceOverride && !transparent && material.AssetSurface == MaterialSurface::Opaque &&
                    material.BaseColor.w >= 0.999f &&
                    (resolvedShadowMode == MaterialShadowMode::Opaque || resolvedShadowMode == MaterialShadowMode::None))
                {
                    geometry.BaseColor = {material.BaseColor.x, material.BaseColor.y, material.BaseColor.z, 1.0f};
                    // GI の発光体と同じ条件。無効な発光で履歴やレイ用 LOD を変えない。
                    const auto& color = material.EmissiveColor;
                    if (material.EmissiveIntensity > 0.0f && (color.x > 0.0f || color.y > 0.0f || color.z > 0.0f))
                    {
                        geometry.Emission = {color.x, color.y, color.z, material.EmissiveIntensity};
                    }
                }
            }
            geometry.BaseColor.w *= material.Alpha;
            geometry.Roughness = material.Roughness;
            geometry.Metallic = material.Metallic;
            const bool castsShadow = MaterialSystem::CastsShadow(material);
            geometry.CastShadow = castsShadow &&
                (!Raytracing::UsesRaytracedShadows() || resolvedShadowMode == MaterialShadowMode::Opaque);
            geometry.ShadowMode = castsShadow ? static_cast<UINT>(resolvedShadowMode) : 0u;
            geometry.ShadowCutoff = material.ShadowCutoff;
            {
                // ラスターの透過率シャドウ（ShadowTransmissionPS）と同じ両面判定：カリングなし、または薄板
                bool twoSided = material.AssetCull == MaterialCull::None;
                if (ComponentManager::HasComponent<SpriteComponent>(entity))
                {
                    twoSided |= ComponentManager::GetComponentUnchecked<SpriteComponent>(entity).Is3D;
                }
                if (ComponentManager::HasComponent<MeshComponent>(entity))
                {
                    const auto& meshComponent = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
                    const auto& extents = meshComponent.LocalBoundsExtents;
                    twoSided |= meshComponent.HasLocalBounds &&
                                (std::min)(extents.x, (std::min)(extents.y, extents.z)) < 0.000001f;
                }
                geometry.TwoSidedShadow = twoSided;
            }
            if (material.UseTexture)
            {
                geometry.TextureIndex = material.TextureID;
                if (material.RuntimeHandle == 0 && modelTexture >= 0)
                {
                    geometry.TextureIndex = modelTexture;
                }
            }
        }
        else
        {
            geometry.TextureIndex = modelTexture;
        }
        geometry.Texture = TextureManager::GetTextureResource(geometry.TextureIndex, &geometry.TextureResidentMip,
                                                         nullptr, &geometry.TextureAllowsComputeRead);
        if (geometry.Texture)
        {
            TextureManager::TouchTexture(geometry.TextureIndex);
        }
        ApplyDynamicShadowMask(geometry, entity, slot);
    }

    bool IsRayGeometryVisible(const MaterialComponent& material)
    {
        float opacity = material.Alpha;
        if (material.RuntimeHandle != 0)
        {
            opacity *= material.BaseColor.w;
        }
        return opacity > 0.0f && (!MaterialSystem::IsTransparentMaterial(material) ||
                                  MaterialSystem::CastsShadow(material) || material.Transmission > 0.001f);
    }

    bool IsOpaqueCaster(EntityID entity)
    {
        if (EditorVisibility::IsHidden(entity))
        {
            return false; // #5 アウトライナーで非表示（影 / GI / 反射からも外す）
        }
        if (ComponentManager::HasComponent<MeshComponent>(entity) &&
            ComponentManager::GetComponentUnchecked<MeshComponent>(entity).IsEnvironment)
        {
            return false;
        }
        if (ComponentManager::HasComponent<SunComponent>(entity) ||
            ComponentManager::HasComponent<SpriteComponent>(entity) ||
            ComponentManager::HasComponent<CameraComponent>(entity))
        {
            return false;
        }
        if (ComponentManager::HasComponent<MaterialComponent>(entity))
        {
            const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
            const size_t count = max(size_t(1), source.MaterialSlots.size());
            for (size_t slot = 0; slot < count; ++slot)
            {
                if (IsRayGeometryVisible(MaterialManager::Resolve(source, slot)))
                {
                    return true;
                }
            }
            return false;
        }
        return true;
    }

    template <typename Model>
    void AppendModel(vector<RaytracingGeometry>& geometry, EntityID entity, Model* model, bool deforming)
    {
        if (!model || !IsOpaqueCaster(entity))
        {
            return;
        }
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        for (UINT meshIndex = 0; meshIndex < model->GetMeshCount(); ++meshIndex)
        {
            const auto& mesh = model->GetMeshData(meshIndex);
            if (ComponentManager::HasComponent<MaterialComponent>(entity) &&
                !IsRayGeometryVisible(MaterialManager::Resolve(
                    ComponentManager::GetComponentUnchecked<MaterialComponent>(entity), meshIndex)))
            {
                continue;
            }
            if (!mesh.VertexBuffer || !mesh.IndexBuffer || mesh.IndexCount < 3)
            {
                continue;
            }
            RaytracingGeometry entry;
            entry.SurfaceOwner = (static_cast<uint64_t>(entity) << 32) | (uint64_t(meshIndex) + 1);
            entry.Vertices = mesh.VertexBuffer;
            entry.Indices = mesh.IndexBuffer;
            entry.VertexView = mesh.VertexBufferView;
            entry.IndexView = mesh.IndexBufferView;
            entry.IndexCount = mesh.IndexCount;
            entry.Deforming = deforming;
            entry.Skinned = deforming;
            if constexpr (std::is_same_v<std::decay_t<decltype(mesh)>, MeshData>)
            {
                entry.SkinVertexWriteVersion = mesh.BaseVertexWriteVersion;
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(mesh)>, StaticMeshData>)
            {
                if (mesh.RayRadius > 0.0f)
                {
                    // AABB 中心から最遠頂点までの距離 <= RayRadius なので、量子化範囲の上限として使える。
                    entry.ObjectRadius = mesh.RayRadius;
                }
            }
            entry.VertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
            if (deforming)
            {
                // ModelSystem は各描画パスの後にスキニング出力を UAV へ戻す。
                entry.VertexState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            }
            entry.IndexState = D3D12_RESOURCE_STATE_INDEX_BUFFER;
            D3D12_HEAP_PROPERTIES heapProperties{};
            if (SUCCEEDED(entry.Vertices->GetHeapProperties(&heapProperties, nullptr)) &&
                heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD)
            {
                entry.VertexState = D3D12_RESOURCE_STATE_GENERIC_READ;
            }
            if (SUCCEEDED(entry.Indices->GetHeapProperties(&heapProperties, nullptr)) &&
                heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD)
            {
                entry.IndexState = D3D12_RESOURCE_STATE_GENERIC_READ;
            }
            entry.World = transform.WorldMatrix;
            SetMaterial(entry, entity, mesh.TextureIndex, meshIndex);
            VertexDeformationView deformation;
            if (!deforming && VertexDeformation::TryResolveStaticMesh(entity, meshIndex, deformation))
            {
                entry.Vertices = deformation.CurrentResource;
                entry.VertexView = deformation.CurrentView;
                entry.VertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                entry.Deforming = true;
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(mesh)>, StaticMeshData>)
            {
                static const bool rayLod = ReadEnvironmentFlagOnce("DX12_DXR_LOD"),
                                  rayProxy = ReadEnvironmentFlagOnce("DX12_DXR_PROXY");
                const auto camera = Camera::GetCameraEntity();
                if (entry.Transmission <= 0.001f && !entry.Deforming && (rayLod || rayProxy) &&
                    ComponentManager::HasComponent<TransformComponent>(camera))
                {
                    const auto& eye = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
                    const XMMATRIX world = XMLoadFloat4x4(&entry.World);
                    const float distance = XMVectorGetX(XMVector3Length(
                        XMVector3TransformCoord(XMLoadFloat3(&mesh.RayCenter), world) - XMLoadFloat3(&eye)));
                    const float scale = (std::max)({XMVectorGetX(XMVector3Length(world.r[0])),
                                                    XMVectorGetX(XMVector3Length(world.r[1])),
                                                    XMVectorGetX(XMVector3Length(world.r[2]))});
                    const bool important = entry.Roughness < .2f || entry.Emission.w > .001f ||
                                           mesh.RayRadius * scale / (std::max)(distance, 1.f) > .08f;
                    UINT lod = 0;
                    if (rayLod)
                    {
                        if (distance > 140)
                        {
                            lod = 3;
                        }
                        else if (distance > 70)
                        {
                            lod = 2;
                        }
                        else if (distance > 35)
                        {
                            lod = 1;
                        }
                    }
                    if (important)
                    {
                        lod = 0;
                    }
                    using Key = tuple<EntityID, UINT, UINT64>;
                    static map<Key, UINT> previous;
                    const Key key(entity, meshIndex, mesh.VertexBufferView.BufferLocation);
                    const auto old = previous.find(key);
                    if (!important && old != previous.end() && old->second <= 3 && old->second != lod)
                    {
                        const UINT level = (std::max)(lod, old->second);
                        if (level)
                        {
                            const float boundary = 35.f * float(1u << (level - 1));
                            if (abs(distance - boundary) < boundary * .12f)
                            {
                                lod = old->second;
                            }
                        }
                    }
                    UINT selected = 0;
                    if (rayProxy && !important && distance > 200 && mesh.RayProxyVertices && mesh.RayProxyIndices)
                    {
                        entry.Vertices = mesh.RayProxyVertices;
                        entry.Indices = mesh.RayProxyIndices;
                        entry.VertexView = mesh.RayProxyVertexView;
                        entry.IndexView = mesh.RayProxyIndexView;
                        entry.VertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                        entry.IndexState = D3D12_RESOURCE_STATE_INDEX_BUFFER;
                        entry.IndexCount = 36;
                        entry.Texture.Reset();
                        entry.TextureIndex = -1;
                        entry.EmissionTexture.Reset();
                        selected = 4;
                    }
                    else if (lod && mesh.RayLodBuffers[lod - 1])
                    {
                        entry.Indices = mesh.RayLodBuffers[lod - 1];
                        entry.IndexView = mesh.RayLodViews[lod - 1];
                        entry.IndexCount = mesh.RayLodCounts[lod - 1];
                        entry.IndexState = D3D12_RESOURCE_STATE_INDEX_BUFFER;
                        selected = lod;
                    }
                    if (old != previous.end() && old->second != selected)
                    {
                        TemporalHistory::Context::NotifyLodChanged();
                    }
                    if (previous.size() > 65536)
                    {
                        previous.clear();
                    }
                    previous[key] = selected;
                }
            }
            if constexpr (std::is_same_v<std::decay_t<decltype(mesh)>, StaticMeshData>)
            {
                if (!entry.Deforming && entry.IndexView.BufferLocation == mesh.IndexBufferView.BufferLocation &&
                    entry.VertexView.BufferLocation == mesh.VertexBufferView.BufferLocation)
                {
                    entry.ClusterSource = &mesh;
                }
            }
            geometry.push_back(move(entry));
        }
    }
} // 名前空間

vector<RaytracingGeometry> GatherRaytracingGeometry()
{
    vector<RaytracingGeometry> geometry;
    geometry.reserve(World::GetView<MeshComponent>().size());
    PrepareDynamicEmissionView();
    for (EntityID entity : World::GetView<MeshComponent, TransformComponent>())
    {
        if (!IsOpaqueCaster(entity))
        {
            continue;
        }
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        if (!mesh.VertexBuffer || mesh.VertexCount < 3)
        {
            continue;
        }
        RaytracingGeometry entry;
        entry.SurfaceOwner = (static_cast<uint64_t>(entity) << 32) | 0x80000000ull;
        entry.Vertices = mesh.VertexBuffer;
        entry.VertexView = mesh.VertexBufferView;
        entry.World = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).WorldMatrix;
        SetMaterial(entry, entity);
        VertexDeformationView deformation;
        if (VertexDeformation::TryResolveMesh(entity, deformation))
        {
            entry.Vertices = deformation.CurrentResource;
            entry.VertexView = deformation.CurrentView;
            entry.VertexState = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
            entry.SharedGeometryGeneration = deformation.SharedGeneration;
            entry.Deforming = entry.SharedGeometryGeneration == 0;
        }
        geometry.push_back(move(entry));
    }
    // ジオメトリグラフの大量インスタンス。TLAS の上限があるので、カメラに近いものから入れる
    // （外れたものは DXR の影・反射・GI に写らない。画面には描かれる）
    if (const auto& sets = ProceduralInstances::Sets(); !sets.empty())
    {
        constexpr size_t kProceduralRayInstances = 4096;
        size_t total = 0;
        for (const auto& set : sets)
        {
            total += set->Transforms.size();
        }
        for (const auto& set : sets)
        {
            if (!Registry::IsAlive(set->Carrier) || !set->VertexBuffer || !IsOpaqueCaster(set->Carrier) ||
                EditorVisibility::IsHidden(ComponentManager::GetComponentUnchecked<TransformComponent>(set->Carrier).Parent))
            {
                continue;
            }
            RaytracingGeometry entry;
            entry.Vertices = set->VertexBuffer;
            entry.VertexView = set->VertexBufferView;
            SetMaterial(entry, set->Carrier);
            const size_t budget = total <= kProceduralRayInstances
                ? set->Transforms.size()
                : (max)(size_t{1}, kProceduralRayInstances * set->Transforms.size() / total);
            const XMMATRIX world =
                XMLoadFloat4x4(&ComponentManager::GetComponentUnchecked<TransformComponent>(set->Carrier).WorldMatrix);
            for (const uint32_t index : ProceduralInstances::SelectForRays(*set, g_DynamicEmissionView.Camera, budget))
            {
                entry.SurfaceOwner = (static_cast<uint64_t>(set->Carrier) << 32) | index;
                XMStoreFloat4x4(&entry.World, XMLoadFloat4x4(&set->Transforms[index]) * world);
                geometry.push_back(entry);
            }
        }
    }
    for (EntityID entity : World::GetView<StaticModelComponent, TransformComponent>())
    {
        const auto& component = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
        AppendModel(geometry, entity, ModelManager::GetStaticModel(component.ModelId), false);
    }
    for (EntityID entity : World::GetView<AnimationModelComponent, TransformComponent>())
    {
        const auto& component = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
        AppendModel(geometry, entity, ModelManager::GetAnimModel(component.ModelId), true);
    }
    return geometry;
}


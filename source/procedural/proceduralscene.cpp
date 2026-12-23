#include "pch.h"
#include "proceduralscene.h"
#include "terrainnoisebatch.h"
#include "primitivegeometry.h"
#include "graphicsdevice.h"
#include "renderconfiguration.h"
#include "projectmanager.h"
#include "world.h"
#include "vertexdeformation.h"
#include "camera.h"
#include "scenehierarchy.h"
#include "editorvisibility.h"
#include "graphicslog.h"
#include "materialgraphevaluator.h"
#include "materialmanager.h"
#include "materialgraphbake.h"
#include "materialgrapheditor.h"
#include "proceduralstudio.h"
#include "staticmodel.h"
#include "virtualgeometry/virtualgeometryimport.h"
#include "rendering/field/planetpatchcohort.h"
#include "rendering/field/planetpatchlive.h"
#include "rendering/field/planetpatchpublish.h"
#include "rendering/field/planetpreviewgeometry.h"
#include "rendering/field/planetglobesettings.h"
#include "rendering/field/planetcamera.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

namespace
{
    bool g_LiveUpdate = true;
    uint64_t g_NextTerrainRevision = 0;
    uint64_t g_NextChunkSerial = 0;
    constexpr size_t kResidentChunkLimit = 64;
    constexpr size_t kRetiredChunkLimit = 128;
    constexpr int kChunkCoordinateLimit = 8192;
    using ChunkCoordinate = pair<int, int>;
    constexpr int kFarSpan = PlaneChunkComponent::FarSpan;

    struct TerrainChunk
    {
        EntityID Entity;
        uint64_t Serial;
    };

    struct TerrainHeightGraph
    {
        MaterialGraph Graph;
        MaterialGraphEval::Topology Topology;
        size_t Output = 0;
    };

    struct TerrainStream
    {
        uint64_t Revision = 0;
        uint64_t BuildRevision = 0;
        bool Plane = false;
        AssetHandle Material = 0;
        uint64_t MaterialSignature = 0;
        bool HeightSourceLoaded = false;
        shared_ptr<const TerrainHeightGraph> HeightGraph;
        map<ChunkCoordinate, TerrainChunk> Chunks;
        map<ChunkCoordinate, TerrainChunk> FarChunks;
        optional<ChunkCoordinate> FarAnchor;
        // チャンク用メッシュレットに差し替える前の本体の NaniteMesh。チャンクをやめたら戻す。
        // 戻さないと、本体の Nanite（8×8 格子）と DXR BLAS（元の三角形）の格子が合わず、黒い斑点になる。
        shared_ptr<StaticMeshData> OriginalNaniteMesh;
        weak_ptr<StaticMeshData> ChunkNaniteMesh; // 差し替えたメッシュ（その後に作り直されていないかの判定用）
    };

    void HashChunkMaterialBytes(uint64_t& hash, const void* data, size_t byteCount)
    {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < byteCount; ++i)
        {
            hash ^= bytes[i];
            hash *= 1099511628211ULL;
        }
    }

    template <typename T>
    void HashChunkMaterialValue(uint64_t& hash, const T& value)
    {
        HashChunkMaterialBytes(hash, &value, sizeof(T));
    }

    void HashChunkMaterialString(uint64_t& hash, const string& text)
    {
        const size_t length = text.size();
        HashChunkMaterialValue(hash, length);
        if (length > 0)
        {
            HashChunkMaterialBytes(hash, text.data(), length);
        }
    }

    // 毎フレーム全チャンクへ巨大な MaterialComponent を丸ごとコピーするコストを避けるため、
    // チャンク描画に影響するマテリアル内容の署名だけを軽量に算出して差分更新する。
    uint64_t ComputeChunkMaterialSignature(const MaterialComponent& material)
    {
        uint64_t hash = 14695981039346656037ULL;
        const size_t slotCount = material.MaterialSlots.size();
        HashChunkMaterialValue(hash, slotCount);
        for (AssetHandle slot : material.MaterialSlots)
        {
            HashChunkMaterialValue(hash, slot);
        }
        HashChunkMaterialValue(hash, material.MaterialSceneIdentity);
        HashChunkMaterialValue(hash, material.RuntimeHandle);
        HashChunkMaterialValue(hash, material.LiveSurfaceOverride);
        HashChunkMaterialValue(hash, material.BaseColor);
        HashChunkMaterialValue(hash, material.NormalScale);
        HashChunkMaterialValue(hash, material.AOStrength);
        HashChunkMaterialValue(hash, material.EmissiveColor);
        HashChunkMaterialValue(hash, material.EmissiveIntensity);
        HashChunkMaterialValue(hash, material.MetallicRoughnessID);
        HashChunkMaterialValue(hash, material.AOTextureID);
        HashChunkMaterialValue(hash, material.EmissiveTextureID);
        HashChunkMaterialValue(hash, material.HeightTextureID);
        HashChunkMaterialValue(hash, material.GraphProgramID);
        HashChunkMaterialBytes(hash, material.Noise.data(), sizeof(material.Noise));
        HashChunkMaterialValue(hash, material.ParallaxDepth);
        HashChunkMaterialValue(hash, material.ParallaxSteps);
        HashChunkMaterialValue(hash, material.AssetSurface);
        HashChunkMaterialValue(hash, material.ShadingModel);
        HashChunkMaterialValue(hash, material.ShadingStrength);
        HashChunkMaterialValue(hash, material.AssetCull);
        HashChunkMaterialValue(hash, material.AssetDepthWrite);
        HashChunkMaterialValue(hash, material.AlphaCutoff);
        HashChunkMaterialValue(hash, material.TextureID);
        HashChunkMaterialString(hash, material.TexturePath);
        HashChunkMaterialValue(hash, material.NormalMapID);
        HashChunkMaterialString(hash, material.NormalMapPath);
        HashChunkMaterialValue(hash, material.Metallic);
        HashChunkMaterialValue(hash, material.Roughness);
        HashChunkMaterialValue(hash, material.Fresnel);
        HashChunkMaterialValue(hash, material.NormalBlend);
        HashChunkMaterialValue(hash, material.NormalBias);
        HashChunkMaterialValue(hash, material.BaseSaturation);
        HashChunkMaterialValue(hash, material.BaseBrightness);
        HashChunkMaterialValue(hash, material.ShaderClassMode);
        HashChunkMaterialValue(hash, material.ShaderClass);
        HashChunkMaterialValue(hash, material.Alpha);
        HashChunkMaterialValue(hash, material.ShadowMode);
        HashChunkMaterialValue(hash, material.ShadowCutoff);
        HashChunkMaterialValue(hash, material.IOR);
        HashChunkMaterialValue(hash, material.Transmission);
        HashChunkMaterialValue(hash, material.TransmissionRoughness);
        HashChunkMaterialValue(hash, material.RefractionStrength);
        HashChunkMaterialValue(hash, material.Thickness);
        HashChunkMaterialValue(hash, material.AbsorptionCoefficient);
        HashChunkMaterialValue(hash, material.IsTransparent);
        HashChunkMaterialValue(hash, material.DoubleSided);
        HashChunkMaterialValue(hash, material.ReceivingPostProcess);
        HashChunkMaterialValue(hash, material.UseTexture);
        return hash;
    }

    // 本体の NaniteMesh を、チャンク用に差し替える前のものへ戻す
    void RestoreOwnerNaniteMesh(EntityID owner, TerrainStream& stream)
    {
        const auto chunkMesh = stream.ChunkNaniteMesh.lock();
        if (chunkMesh && Registry::IsAlive(owner) && ComponentManager::HasComponent<MeshComponent>(owner))
        {
            auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(owner);
            // 差し替えた後にメッシュが作り直されていれば、そちらが新しいので触らない
            if (mesh.NaniteMesh == chunkMesh)
            {
                mesh.NaniteMesh = std::move(stream.OriginalNaniteMesh);
                GpuSceneChanges::Notify(owner, GpuSceneDirtyFlags::Mesh | GpuSceneDirtyFlags::Bounds |
                                                   GpuSceneDirtyFlags::Material);
            }
        }
        stream.OriginalNaniteMesh.reset();
        stream.ChunkNaniteMesh.reset();
    }

    struct StreamTarget
    {
        ChunkCoordinate Center;
        int Radius;
        bool Plane;
        XMFLOAT2 CameraTile{};
        bool AutoLod = false;
        bool FarTiles = false;
    };

    struct ChunkBuild
    {
        EntityID Owner = g_kINVALID_ENTITY;
        uint64_t Revision = 0;
        ChunkCoordinate Coordinate{};
        vector<Vertex> Vertices;
        shared_ptr<const TerrainHeightGraph> HeightGraph;
        bool Far = false;
        shared_ptr<StaticMeshData> PrebuiltMesh;
    };

    struct RetiredBuffer
    {
        UINT64 Fence;
        ComPtr<ID3D12Resource> Buffer;
    };

    map<EntityID, TerrainStream> g_TerrainStreams;
    vector<RetiredBuffer> g_RetiredTerrainBuffers;
    future<ChunkBuild> g_TerrainBuild;
    struct SolidShape
    {
        AssetHandle Material;
        uint64_t Revision;
        int Resolution;
        float Size, Height, Depth;
        bool operator==(const SolidShape&) const = default;
    };

    struct SolidTileBuild
    {
        vector<Vertex> Vertices;
        shared_ptr<StaticMeshData> PrebuiltMesh;
    };

    struct SolidBuild
    {
        map<ChunkCoordinate, SolidTileBuild> Tiles;
        string Error;
    };

    struct SolidStream
    {
        optional<SolidShape> Requested;
        future<SolidBuild> Job;
        weak_ptr<MaterialGraphGpu::Job> PendingGpu;
        TerrainStream Mounted;
        string Status;
    };
    map<EntityID, SolidStream> g_Solids;
    EntityID g_LastTerrainServed = g_kINVALID_ENTITY;
    size_t g_ChunksLoaded = 0;
    size_t g_ChunksUnloaded = 0;
    size_t g_PeakResidentChunks = 0;
    size_t g_FarChunksLoaded = 0;

    namespace PlanetStream = UnifiedField::PlanetPatchStream;
    namespace PlanetPublish = UnifiedField::PlanetPatchPublish;
    namespace PlanetLive = UnifiedField::PlanetLiveDemo;
    namespace PlanetFocus = UnifiedField::PlanetAdaptiveFocus;
    namespace PlanetCohort = UnifiedField::PlanetPatchCohort;
    namespace PlanetFrame = UnifiedField::PlanetFrame;
    namespace PlanetPreviewGeo = UnifiedField::PlanetPreviewGeometry;
    using PlanetPreviewMode = ProceduralScene::PlanetPreviewMode;
    using LivePlanetTarget = std::variant<PlanetLive::Window, PlanetFocus::Key, PlanetCohort::Key, PlanetStream::GlobeKey>;
    constexpr float kAsteroidPreviewHeight = 2.5f;
    constexpr AssetHandle kPlanetSurfaceMaterial = 0xcba1f764e598720dULL;

    constexpr PlanetCohort::Settings kSurfaceWindowSettings{};

    struct RetiredPlanetMesh
    {
        UINT64 Fence = 0;
        ComPtr<ID3D12Resource> VertexBuffer;
        shared_ptr<StaticMeshData> Mesh;
    };

    struct LivePlanetBuild
    {
        PlanetStream::Completion Completion;
        vector<Vertex> Vertices;
        shared_ptr<StaticMeshData> Prebuilt;
        bool Asteroid = false;
        optional<PlanetFrame::RenderVec3> CohortOrigin;
    };

    struct LivePlanetState
    {
        PlanetStream::Coordinator Coordinator;
        PlanetStream::Owner Owner = 0;
        PlanetStream::Revision Revision = 0;
        optional<LivePlanetTarget> Requested;
        future<LivePlanetBuild> Worker;
        PlanetStream::Token InFlight{};
        optional<LivePlanetBuild> Prepared;
        Registry::EntityRef Visible;
        chrono::steady_clock::time_point RetryUploadAfter{};
        // Keep one slot reserved for stop/scene switch. Undo does not own these entities.
        array<RetiredPlanetMesh, 4> Retired;
        PlanetPreviewMode Mode = PlanetPreviewMode::TerrainCap;
        bool GpuUnavailable = false;
        bool Enabled = false;
        const char* Status = "停止中";
    };
    LivePlanetState g_LivePlanet;

    optional<LivePlanetTarget> FindLivePlanetTarget(PlanetPreviewMode mode,
                                                   const optional<LivePlanetTarget>& previous)
    {
        const EntityID camera = Camera::GetEditorCameraEntity();
        if (!SceneHierarchy::HasTransform(camera))
            return {};
        // ProceduralSystem can precede CameraSystem in the frame. Observe the
        // latest complete editor pose here; keyboard motion can appear one tick later.
        const auto& p = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
        if (mode == PlanetPreviewMode::TerrainCap)
        {
            const auto* prior = previous ? std::get_if<PlanetLive::Window>(&*previous) : nullptr;
            const auto window = PlanetLive::Select(p.x, p.z, prior ? optional<PlanetLive::Window>(*prior) : nullopt);
            return window ? optional<LivePlanetTarget>(*window) : nullopt;
        }
        if (mode == PlanetPreviewMode::DynamicEarth)
        {
            if (!ComponentManager::HasComponent<CameraComponent>(camera))
                return {};
            const auto& lens = ComponentManager::GetComponentUnchecked<CameraComponent>(camera);
            if (lens.IsOrthographic)
                return {};
            const auto* prior = previous ? std::get_if<PlanetStream::GlobeKey>(&*previous) : nullptr;
            return PlanetStream::SelectGlobe({p.x, p.y, p.z}, lens.Fov, GraphicsDevice::GetSceneHeight(),
                                             lens.NearClip, prior);
        }
        if (mode == PlanetPreviewMode::PlanetSurfaceWindow)
        {
            if (!ComponentManager::HasComponent<CameraComponent>(camera))
                return {};
            const auto& cameraLens = ComponentManager::GetComponentUnchecked<CameraComponent>(camera);
            if (cameraLens.IsOrthographic)
                return {}; // This first selector cannot judge orthographic screen error.
            UnifiedField::PlanetLod::Perspective lens;
            if (const auto rows = GraphicsDevice::GetSceneHeight())
                lens.viewportHeightPixels = rows;
            lens.verticalFovRadians = cameraLens.Fov;
            lens.nearMetres = static_cast<double>(cameraLens.NearClip) * PlanetPreviewGeo::MetresPerSceneUnit;
            PlanetFrame::Position eye, centre;
            if (!PlanetPreviewGeo::EncodeScenePosition({p.x, p.y, p.z}, eye) ||
                !PlanetPreviewGeo::EncodeScenePosition(PlanetPreviewGeo::CentreScene(), centre))
                return {};
            const auto* prior = previous ? std::get_if<PlanetCohort::Key>(&*previous) : nullptr;
            PlanetCohort::Selection selected;
            if (PlanetCohort::Select(PlanetPreviewGeo::EarthSurfaceWindow, PlanetPreviewGeo::SceneLattice, eye, centre, lens,
                                     kSurfaceWindowSettings, prior ? optional<PlanetCohort::Key>(*prior) : nullopt,
                                     selected) != PlanetCohort::Status::Ok)
                return {};
            return LivePlanetTarget(selected.key);
        }
        if (mode != PlanetPreviewMode::AdaptiveAsteroid)
            return {};

        PlanetFocus::View view;
        view.eye = {p.x, static_cast<double>(p.y) - kAsteroidPreviewHeight, p.z};
        if (const auto rows = GraphicsDevice::GetSceneHeight())
            view.lens.viewportHeightPixels = rows;
        if (ComponentManager::HasComponent<CameraComponent>(camera))
        {
            const auto& lens = ComponentManager::GetComponentUnchecked<CameraComponent>(camera);
            view.lens.verticalFovRadians = lens.Fov;
            view.lens.nearMetres = lens.NearClip;
            view.orthographic = lens.IsOrthographic;
            view.orthographicHeight = lens.OrthographicHeight;
        }
        const auto* prior = previous ? std::get_if<PlanetFocus::Key>(&*previous) : nullptr;
        PlanetFocus::Key key;
        if (PlanetFocus::Select(view, prior ? optional<PlanetFocus::Key>(*prior) : nullopt, key)
            != PlanetFocus::Status::Ok)
            return {};
        return LivePlanetTarget(key);
    }

    PlanetStream::Request RequestLivePlanet(const LivePlanetTarget& target)
    {
        if (const auto* window = std::get_if<PlanetLive::Window>(&target))
            return PlanetLive::Request(*window);
        PlanetStream::Request request;
        if (const auto* globe = std::get_if<PlanetStream::GlobeKey>(&target))
        {
            request.globe = *globe;
            return request;
        }
        if (const auto* cohort = std::get_if<PlanetCohort::Key>(&target))
        {
            if (PlanetCohort::MakeRequest(PlanetPreviewGeo::EarthSurfaceWindow, kSurfaceWindowSettings, *cohort, request)
                != PlanetCohort::Status::Ok)
                throw std::runtime_error("Planet surface window request rejected");
            return request;
        }
        request.asteroid.emplace(PlanetStream::AsteroidRequest{std::get<PlanetFocus::Key>(target), {}});
        return request;
    }

    bool ExpandSurfaceWindow(const PlanetStream::Batch& batch, PlanetCohort::Key key, vector<Vertex>& vertices,
                             optional<PlanetFrame::RenderVec3>& origin)
    {
        if (batch.asteroid || batch.patches.size() != PlanetCohort::TileCount)
            return false;
        const double width = std::ldexp(kSurfaceWindowSettings.cellsPerAxis * kSurfaceWindowSettings.finestSpacing,
                                        static_cast<int>(key.lod));
        const auto& centre = key.centre;
        const UnifiedField::Vec3 anchor{centre.x * width, centre.y * width, centre.z * width};
        // Keep mesh coordinates close to the cohort. The only world-space
        // conversion is its anchor, not each vertex's planet-scale position.
        PlanetFrame::RenderVec3 displayOrigin;
        if (!PlanetPreviewGeo::MeshAnchorScene(anchor, 2.0, displayOrigin))
            return false;

        FieldSurface::Mesh combined;
        constexpr size_t maxIndices = FieldMeshBridge::TriangleListByteBudget / sizeof(Vertex);
        for (unsigned i = 0; i < PlanetCohort::TileCount; ++i)
        {
            const auto& patch = batch.patches[i];
            const auto& chunk = patch.chunk;
            if (chunk.x != centre.x - 1 + ((i >> 0u) & 1u) ||
                chunk.y != centre.y - 1 + ((i >> 1u) & 1u) ||
                chunk.z != centre.z - 1 + ((i >> 2u) & 1u))
                return false;
            const auto& p = patch.result.origin;
            if (p.x != chunk.x * width || p.y != chunk.y * width || p.z != chunk.z * width)
                return false;
            using Status = UnifiedField::PlanetPatch::Status;
            if (patch.status == Status::CulledInside || patch.status == Status::CulledOutside)
                continue;
            if (patch.status != Status::Ok)
                return false;
            const auto& mesh = patch.result.mesh;
            if (mesh.indices.size() % 3 != 0 || mesh.indices.size() > maxIndices - combined.indices.size() ||
                mesh.vertices.size() > maxIndices - combined.vertices.size())
                return false;

            const auto base = static_cast<uint32_t>(combined.vertices.size());
            for (const auto& v : mesh.vertices)
            {
                combined.vertices.push_back({{((p.x - anchor.x) + v.position.x) / PlanetPreviewGeo::MetresPerSceneUnit,
                                              ((p.y - anchor.y) + v.position.y) / PlanetPreviewGeo::MetresPerSceneUnit,
                                              ((p.z - anchor.z) + v.position.z) / PlanetPreviewGeo::MetresPerSceneUnit}, v.normal});
            }
            for (const auto index : mesh.indices)
            {
                if (index >= mesh.vertices.size())
                    return false;
                combined.indices.push_back(base + index);
            }
        }
        if (!FieldMeshBridge::Expand(combined, vertices))
            return false;
        origin = displayOrigin;
        return true;
    }

    LivePlanetBuild BuildLivePlanet(PlanetStream::Work work, LivePlanetTarget target)
    {
        LivePlanetBuild build{PlanetStream::Bake(std::move(work), PlanetLive::Height), {}, {}, false, {}};
        if (const auto* batch = build.Completion.Result())
        {
            build.Asteroid = batch->asteroid.has_value();
            bool expanded;
            if (batch->globe)
            {
                constexpr auto centre = PlanetPreviewGeo::CentreScene();
                build.CohortOrigin = PlanetFrame::RenderVec3{0, static_cast<float>(centre.y), 0};
                expanded = FieldMeshBridge::Expand(*batch->globe, build.Vertices);
            }
            else if (const auto* cohort = std::get_if<PlanetCohort::Key>(&target))
                expanded = ExpandSurfaceWindow(*batch, *cohort, build.Vertices, build.CohortOrigin);
            else
                expanded = build.Asteroid
                    ? FieldMeshBridge::Expand(batch->asteroid->surface.mesh, build.Vertices)
                    : PlanetLive::Expand(*batch, build.Vertices);
            if (expanded)
            {
                VGImportSettings settings{};
                settings.BackgroundBuild = false; // No nested task surviving the latest-wins worker.
                // Do not add authoring simplification to an explicitly selected cut.
                build.Prebuilt = PrimitiveGeometry::BuildStaticMeshData(build.Vertices,
                    !build.Asteroid && !build.CohortOrigin, &settings);
            }
        }
        return build;
    }

    void CollectLivePlanetRetired()
    {
        const auto completed = GraphicsDevice::GetCompletedFence();
        for (auto& slot : g_LivePlanet.Retired)
        {
            if (slot.Fence && slot.Fence <= completed)
                slot = {};
        }
    }

    bool HasLivePlanetRetireSlot(unsigned reserve)
    {
        return std::ranges::count_if(g_LivePlanet.Retired, [](const auto& slot) { return !slot.Fence; }) > reserve;
    }

    void RetireLivePlanet(Registry::EntityRef ref)
    {
        if (!Registry::IsCurrent(ref))
            return;
        if (ComponentManager::HasComponent<MeshComponent>(ref.Id))
        {
            const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(ref.Id);
            if (mesh.VertexBuffer)
            {
                const auto slot = std::ranges::find_if(g_LivePlanet.Retired, [](const auto& e) { return !e.Fence; });
                assert(slot != g_LivePlanet.Retired.end());
                if (slot == g_LivePlanet.Retired.end())
                    return;
                *slot = {GraphicsDevice::GetPendingSubmissionFence(), mesh.VertexBuffer, mesh.NaniteMesh};
            }
        }
        World::DestroyEntity(Entity(ref.Id));
    }

    optional<Registry::EntityRef> StageLivePlanet(const LivePlanetBuild& prepared, bool& retry)
    {
        if (prepared.Vertices.empty() || !prepared.Prebuilt)
            return {};
        auto object = World::CreateEntity();
        if (!object.IsValid())
        {
            retry = true;
            return {};
        }
        try
        {
            object.Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<TerrainChunkComponent>();
            auto& transform = object.Get<TransformComponent>();
            const auto translation = prepared.CohortOrigin.value_or(
                PlanetFrame::RenderVec3{0.0f, prepared.Asteroid ? kAsteroidPreviewHeight : 0.0f, 0.0f});
            transform.Position = {translation.x, translation.y, translation.z};
            XMStoreFloat4x4(&transform.WorldMatrix, XMMatrixTranslation(translation.x, translation.y, translation.z));
            auto& material = object.Get<MaterialComponent>();
            material.ShaderClassMode = MaterialMode::Manual;
            material.ShaderClass = ShaderClass::PBR;
            material.UseTexture = false;
            if (PrimitiveGeometry::UploadVertices(object.GetID(), prepared.Vertices, prepared.Prebuilt))
            {
                // Reuse a startup-loaded opaque PBR asset only for the planet
                // cohort. Do not load from disk or block a terrain replacement
                // on asset or graph availability. The regular PBR stays valid.
                if (prepared.CohortOrigin)
                {
                    const auto* runtime = MaterialManager::FindRuntime(kPlanetSurfaceMaterial);
                    if (runtime && !runtime->Missing && runtime->Error.empty() &&
                        runtime->BoundData.Surface == MaterialSurface::Opaque && runtime->BoundData.DepthWrite &&
                        runtime->BoundData.ToonShading == 0 && runtime->BoundData.Transmission == 0.0f)
                        (void)MaterialManager::Assign(object.GetID(), 0, kPlanetSurfaceMaterial);
                }
                return Registry::GetEntityRef(object.GetID());
            }
        }
        catch (const std::exception& e)
        {
            WriteGraphicsLog("Planet preview staging failed: %s\n", e.what());
        }
        World::DestroyEntity(object); // Staging buffer is mapped CPU memory; never submitted.
        return {};
    }

    void StopLivePlanet()
    {
        auto& state = g_LivePlanet;
        state.Enabled = false;
        if (state.Owner)
            (void)state.Coordinator.Cancel(std::exchange(state.Owner, 0));
        state.Prepared.reset();
        state.Requested.reset();
        state.RetryUploadAfter = {};
        state.Status = "停止中";
        if (HasLivePlanetRetireSlot(0))
            RetireLivePlanet(std::exchange(state.Visible, {}));
        // Don't destroy/join an in-flight async future during a scene switch.
    }

    void UpdateLivePlanet()
    {
        auto& state = g_LivePlanet;
        CollectLivePlanetRetired();
        if (state.Visible.Id != g_kINVALID_ENTITY && !Registry::IsCurrent(state.Visible))
        {
            // IDs can be recycled. Never retire another object's mesh; rebuild
            // the existing camera window if its live instance has disappeared.
            state.Visible = {};
            state.Requested.reset();
        }
        if (ProjectManager::IsPlaying() && state.Enabled)
            StopLivePlanet();
        const bool gpu = ProceduralScene::WantsGpuGlobe();
        if ((!state.Enabled || gpu) && Registry::IsCurrent(state.Visible) && HasLivePlanetRetireSlot(0))
            RetireLivePlanet(std::exchange(state.Visible, {}));

        // Observe camera input *before* harvesting a worker, so a completed
        // old tile set cannot flash for one frame while a newer target is known.
        const auto target = state.Enabled && !gpu ? FindLivePlanetTarget(state.Mode, state.Requested)
                                          : optional<LivePlanetTarget>{};
        if (state.Enabled && !target)
        {
            if (state.Owner)
                (void)state.Coordinator.Cancel(std::exchange(state.Owner, 0));
            state.Prepared.reset();
            state.Requested.reset();
            if (!gpu)
                state.Status = "プレビュー範囲外です。現在の地形は保持します。";
        }
        // A closed globe stays valid at every camera position. Finish one
        // replacement before resampling motion to avoid starving fast flights.
        const bool streamingGlobe = target && std::holds_alternative<PlanetStream::GlobeKey>(*target) &&
            state.Requested && std::holds_alternative<PlanetStream::GlobeKey>(*state.Requested) &&
            (state.Worker.valid() || state.Prepared);
        if (target && !streamingGlobe && state.Requested != target)
        {
            if (!state.Owner)
                state.Owner = state.Coordinator.OpenOwner();
            state.Prepared.reset();
            state.RetryUploadAfter = {};
            state.Requested = target;
            try
            {
                const auto request = RequestLivePlanet(*target);
                const auto queued = state.Coordinator.Submit(state.Owner, ++state.Revision, request);
                state.Status = queued == PlanetStream::SubmitStatus::Queued ? "地形を生成中…"
                                                                             : "地形のリクエストを受理できませんでした。";
            }
            catch (const std::exception& e)
            {
                (void)state.Coordinator.Cancel(std::exchange(state.Owner, 0));
                state.Status = "地形のリクエストを作成できませんでした。";
                WriteGraphicsLog("Planet preview request failed: %s\n", e.what());
            }
        }

        if (state.Worker.valid() && state.Worker.wait_for(chrono::seconds(0)) == future_status::ready)
        {
            try
            {
                auto finished = state.Worker.get();
                state.InFlight = {};
                const auto status = state.Coordinator.Finish(std::move(finished.Completion));
                if (status == PlanetStream::FinishStatus::Ready)
                    state.Prepared.emplace(std::move(finished));
                else if (status == PlanetStream::FinishStatus::Failed)
                    state.Status = "地形を生成できませんでした。現在の地形は変更していません。";
            }
            catch (const std::exception& e)
            {
                const auto failed = state.Coordinator.Fail(std::exchange(state.InFlight, {}));
                state.Prepared.reset();
                if (failed == PlanetStream::FinishStatus::Failed)
                    state.Status = "地形の準備に失敗しました。";
                WriteGraphicsLog("Planet preview worker failed: %s\n", e.what());
            }
        }

        const auto* ready = state.Coordinator.Ready();
        if (target && ready && state.Prepared && chrono::steady_clock::now() >= state.RetryUploadAfter)
        {
            const auto token = ready->token;
            PlanetPublish::Status status{};
            bool entityCapacityRetry = false;
            try
            {
                status = PlanetPublish::Replace(state.Visible,
                    [&] { return state.Enabled && state.Coordinator.Ready() && state.Coordinator.Ready()->token == token; },
                    [&](const auto& active) {
                        // Reserve a queue slot for stopping at any point after a successful install.
                        return HasLivePlanetRetireSlot(Registry::IsCurrent(active) ? 1u : 0u);
                    },
                    [&] { return StageLivePlanet(*state.Prepared, entityCapacityRetry); },
                    [&] { return state.Coordinator.Commit(token); },
                    RetireLivePlanet,
                    [](auto ref) { if (Registry::IsCurrent(ref)) World::DestroyEntity(Entity(ref.Id)); });
            }
            catch (const std::exception& e)
            {
                status = PlanetPublish::Status::UploadFailed;
                WriteGraphicsLog("Planet preview publication failed: %s\n", e.what());
            }
            if (entityCapacityRetry)
            {
                // Retain both the display and its latest ready replacement.
                // A full ECS is transient; don't consume the pending revision.
                state.RetryUploadAfter = chrono::steady_clock::now() + chrono::milliseconds(250);
                state.Status = "オブジェクト数の上限のため待機中です。現在の地形は保持します。";
            }
            else if (status != PlanetPublish::Status::Retry)
            {
                if (status != PlanetPublish::Status::Published)
                    (void)state.Coordinator.Discard(token);
                const bool asteroid = state.Prepared->Asteroid;
                const bool cohort = state.Prepared->CohortOrigin.has_value();
                state.Prepared.reset();
                state.Status = status != PlanetPublish::Status::Published
                    ? "転送に失敗したため、現在の形状を保持しました。"
                    : state.Mode == PlanetPreviewMode::DynamicEarth ? "全球を表示中（CPU 代替描画）"
                    : cohort ? "惑星の直下地形を表示中（有限・同一 LOD）"
                    : asteroid ? "小惑星を表示中（閉じた混在 LOD）" : "地形を表示中（同一 LOD）";
            }
        }

        if (target && !state.Worker.valid())
        {
            if (auto work = state.Coordinator.TakeWork())
            {
                state.InFlight = work->Id();
                try
                {
                    state.Worker = async(launch::async, BuildLivePlanet, std::move(*work), *target);
                }
                catch (const std::exception& e)
                {
                    (void)state.Coordinator.Fail(std::exchange(state.InFlight, {}));
                    state.Status = "地形ワーカーを開始できませんでした。";
                    WriteGraphicsLog("Planet preview could not start worker: %s\n", e.what());
                }
            }
        }
    }

    float ChunkSize(const Procedural::TerrainSettings& settings)
    {
        return std::isfinite(settings.Size) ? clamp(settings.Size, 1.0f, 500.0f) : 40.0f;
    }

    int ChunkDistance(ChunkCoordinate a, ChunkCoordinate b)
    {
        return (max)(abs(a.first - b.first), abs(a.second - b.second));
    }

    ChunkCoordinate PlaneBlock(ChunkCoordinate tile)
    {
        const auto align = [](int coordinate) { return coordinate - (coordinate % kFarSpan + kFarSpan) % kFarSpan; };
        return {align(tile.first), align(tile.second)};
    }

    int PlaneBlockDistance(ChunkCoordinate tile, const StreamTarget& target)
    {
        return ChunkDistance(PlaneBlock(tile), PlaneBlock(target.Center)) / kFarSpan;
    }

    bool ChunkCenter(EntityID owner, XMVECTOR camera, float width, float depth, bool centered,
                     ChunkCoordinate& center, XMFLOAT2* cameraTile = nullptr)
    {
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(owner);
        XMVECTOR determinant;
        const XMMATRIX inverse = XMMatrixInverse(&determinant, TransformMath::World(transform));
        if (abs(XMVectorGetX(determinant)) < 1e-12f)
        {
            return false;
        }
        const XMVECTOR local = XMVector3TransformCoord(camera, inverse);
        const float bias = centered ? 0.5f : 0.0f;
        const float x = XMVectorGetX(local) / width + bias;
        const float z = XMVectorGetZ(local) / depth + bias;
        if (!std::isfinite(x) || !std::isfinite(z) || abs(x) > kChunkCoordinateLimit || abs(z) > kChunkCoordinateLimit)
        {
            return false;
        }
        center = {static_cast<int>(floor(x)), static_cast<int>(floor(z))};
        if (cameraTile)
        {
            *cameraTile = {x - bias, z - bias};
        }
        return true;
    }

    unsigned PlaneLod(const StreamTarget& target, ChunkCoordinate tile, unsigned current)
    {
        if (!target.AutoLod)
        {
            return 0;
        }
        const float distance = (max)(abs(tile.first - target.CameraTile.x), abs(tile.second - target.CameraTile.y));
        // Hysteresis keeps the same mesh while the camera moves along a transition.
        if (distance > (current == 2 ? 2.15f : 2.35f))
        {
            return 2;
        }
        return distance > (current != 0 ? 1.15f : 1.35f) ? 1 : 0;
    }

    bool ChunkAlive(const TerrainChunk& chunk)
    {
        return Registry::IsAlive(chunk.Entity) && ComponentManager::HasComponent<TerrainChunkComponent>(chunk.Entity) &&
               ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(chunk.Entity).Serial == chunk.Serial;
    }

    void RetainTerrainBuffer(const MeshComponent& mesh)
    {
        if (mesh.VertexBuffer)
        {
            const UINT64 fence = GraphicsDevice::GetPendingSubmissionFence();
            const auto retired = std::ranges::find_if(g_RetiredTerrainBuffers, [&](const auto& entry) {
                return entry.Buffer.Get() == mesh.VertexBuffer.Get();
            });
            if (retired != g_RetiredTerrainBuffers.end())
            {
                retired->Fence = fence;
            }
            else
            {
                g_RetiredTerrainBuffers.push_back({fence, mesh.VertexBuffer});
            }
        }
    }

    void UnloadChunk(const TerrainChunk& chunk)
    {
        if (ChunkAlive(chunk))
        {
            RetainTerrainBuffer(ComponentManager::GetComponentUnchecked<MeshComponent>(chunk.Entity));
            World::DestroyEntity(Entity(chunk.Entity));
            ++g_ChunksUnloaded;
        }
    }

    shared_ptr<const TerrainHeightGraph> LoadTerrainHeightGraph(filesystem::path materialPath)
    {
        if (materialPath.empty())
        {
            return {};
        }
        materialPath += ".graph.json";
        auto result = make_shared<TerrainHeightGraph>();
        string error;
        if (!MaterialGraph::Load(materialPath, result->Graph, error))
        {
            return {};
        }
        const auto& nodes = result->Graph.Nodes;
        const auto output = std::ranges::find(nodes, MaterialNodeKind::Output, &MaterialGraphNode::Kind);
        const auto displacement = static_cast<size_t>(MaterialOutputPin::Displacement);
        if (output == nodes.end() || !result->Graph.Validate(error))
        {
            return {};
        }
        MaterialGraphEval::BuildTopology(result->Graph, result->Topology);
        result->Output = static_cast<size_t>(output - nodes.begin());
        const auto source = result->Topology.Inputs[result->Topology.InputOffset[result->Output] + displacement].Node;
        if (source < 0)
        {
            return {};
        }
        // Only UV-based, texture-free expressions can describe the same terrain in every pass.
        vector<size_t> pending{static_cast<size_t>(source)};
        vector<bool> visited(nodes.size());
        while (!pending.empty())
        {
            const size_t index = pending.back();
            pending.pop_back();
            if (visited[index])
            {
                continue;
            }
            visited[index] = true;
            const auto& node = nodes[index];
            if (node.Texture || result->Topology.Spatial[index] || result->Topology.TimeDependent[index] ||
                result->Topology.ViewDependent[index] || node.Kind == MaterialNodeKind::CustomHLSL ||
                node.Kind == MaterialNodeKind::DisplacementMapping || node.Kind == MaterialNodeKind::TextureSample)
            {
                return {};
            }
            const auto offset = result->Topology.InputOffset[index];
            for (size_t pin = 0; pin < node.InputPins.size(); ++pin)
            {
                const int32_t input = result->Topology.Inputs[offset + pin].Node;
                if (input >= 0)
                {
                    pending.push_back(static_cast<size_t>(input));
                }
            }
        }
        return result;
    }

    vector<Vertex> BuildChunk(const Procedural::TerrainSettings& settings, ChunkCoordinate coordinate,
                              const TerrainHeightGraph* graph)
    {
        // Fixed density keeps adjacent positions and normals identical. The halo supplies boundary derivatives.
        const int resolution = clamp(settings.Resolution, 4, 32);
        const int side = resolution + 1;
        const int haloSide = side + 2;
        const float size = ChunkSize(settings);
        const float spacing = size / resolution;
        const float height = clamp(settings.Height, 0.0f, 100.0f);
        optional<MaterialGraphEval::Evaluator> evaluator;
        MaterialGraphEval::Context graphPoint;
        if (graph)
        {
            evaluator.emplace(graph->Graph, graph->Topology, MaterialGraphEval::TextureSampler{});
            graphPoint.PixelSize = 1.0f / (resolution * 4);
        }
        vector<float> heights(haloSide * haloSide);
        vector<float> sampleX(haloSide), noise(haloSide);
        for (int x = -1; x <= resolution + 1; ++x)
        {
            sampleX[x + 1] = static_cast<float>((coordinate.first * resolution + x) * double(size) / resolution);
        }
        for (int z = -1; z <= resolution + 1; ++z)
        {
            if (!evaluator)
            {
                const float sampleZ = static_cast<float>((coordinate.second * resolution + z) * double(size) / resolution);
                Procedural::SampleNoiseRow(sampleX.data(), sampleZ, settings.Noise, noise.data(), noise.size());
            }
            for (int x = -1; x <= resolution + 1; ++x)
            {
                float value;
                if (evaluator)
                {
                    // A UV unit spans four tiles, with the same coordinates on either side of a seam.
                    graphPoint.UV[0] = (coordinate.first * resolution + x) * graphPoint.PixelSize;
                    graphPoint.UV[1] = (coordinate.second * resolution + z) * graphPoint.PixelSize;
                    evaluator->Reset(graphPoint);
                    value = evaluator->Input(graph->Graph.Nodes[graph->Output],
                                             static_cast<size_t>(MaterialOutputPin::Displacement)).V[0];
                }
                else
                {
                    value = noise[x + 1];
                }
                const float minimum = evaluator ? 0.0f : -1.0f;
                heights[(z + 1) * haloSide + x + 1] =
                    settings.BaseHeight + (std::isfinite(value) ? clamp(value, minimum, 1.0f) : 0.0f) * height;
            }
        }
        vector<Vertex> lattice(side * side);
        for (int z = 0; z < side; ++z)
        {
            for (int x = 0; x < side; ++x)
            {
                const int index = (z + 1) * haloSide + x + 1;
                const float dx = (heights[index + 1] - heights[index - 1]) / (2 * spacing);
                const float dz = (heights[index + haloSide] - heights[index - haloSide]) / (2 * spacing);
                auto& vertex = lattice[z * side + x];
                vertex.Pos = {size * x / resolution, heights[index], size * z / resolution};
                XMStoreFloat3(&vertex.Normal, XMVector3Normalize(XMVectorSet(-dx, 1, -dz, 0)));
                vertex.Tex = {coordinate.first + static_cast<float>(x) / resolution,
                              coordinate.second + static_cast<float>(z) / resolution};
                const float rock = clamp((1.0f - vertex.Normal.y) * 3.0f, 0.0f, 1.0f);
                vertex.Color = {0.16f + rock * 0.32f, 0.36f + rock * 0.10f, 0.11f + rock * 0.31f, 1};
            }
        }
        vector<Vertex> vertices;
        vertices.reserve(6 * resolution * resolution);
        // 4×4 ブロック単位で三角形を並べることで、非インデックスのメッシュレット境界も密な 2D パッチになる。
        constexpr int kBlockSize = 4;
        for (int blockZ = 0; blockZ < resolution; blockZ += kBlockSize)
        {
            const int endZ = (min)(blockZ + kBlockSize, resolution);
            for (int blockX = 0; blockX < resolution; blockX += kBlockSize)
            {
                const int endX = (min)(blockX + kBlockSize, resolution);
                for (int z = blockZ; z < endZ; ++z)
                {
                    for (int x = blockX; x < endX; ++x)
                    {
                        const int first = z * side + x;
                        vertices.insert(vertices.end(),
                                        {lattice[first], lattice[first + side], lattice[first + 1], lattice[first + 1],
                                         lattice[first + side], lattice[first + side + 1]});
                    }
                }
            }
        }
        return vertices;
    }

    shared_ptr<StaticMeshData> BuildTerrainChunkMeshData(const vector<Vertex>& vertices)
    {
        if (vertices.empty() || vertices.size() % 3 != 0)
        {
            return nullptr;
        }
        VGImportSettings settings{};
        settings.Enabled = true;
        settings.BackgroundBuild = false;
        settings.Quality = VGQuality::Custom;
        settings.Custom = VGSettings::Production();
        settings.Custom.MaxClusterVertices = 64u;
        settings.Custom.MaxClusterTriangles = 64u;
        settings.Custom.TargetClustersPerGroup = 4u;
        return PrimitiveGeometry::BuildStaticMeshData(vertices, true, &settings);
    }

    void MountChunk(const ChunkBuild& built, TerrainStream& stream, float size, bool plane = false)
    {
        auto& chunks = built.Far ? stream.FarChunks : stream.Chunks;
        if (chunks.contains(built.Coordinate))
        {
            return;
        }
        auto entity = World::CreateEntity();
        if (!entity.IsValid())
        {
            return;
        }
        entity.Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<TerrainChunkComponent>();
        const auto& parent = ComponentManager::GetComponentUnchecked<TransformComponent>(built.Owner);
        auto& transform = entity.Get<TransformComponent>();
        const auto& sourceMesh = ComponentManager::GetComponentUnchecked<MeshComponent>(built.Owner);
        const float width = plane ? 2.0f * sourceMesh.LocalBoundsExtents.x : size;
        const float depth = plane ? 2.0f * sourceMesh.LocalBoundsExtents.z : size;
        const float bias = built.Far ? (kFarSpan - 1) * 0.5f : 0.0f;
        const XMMATRIX offset = XMMatrixTranslation((built.Coordinate.first + bias) * width, 0,
                                                    (built.Coordinate.second + bias) * depth);
        // GpuSceneChanges::Notify より前にマテリアルを設定し、初回登録時から変位バウンドを反映する。
        entity.Get<MaterialComponent>() = ComponentManager::GetComponentUnchecked<MaterialComponent>(built.Owner);
        if (!TransformMath::SetWorld(transform, offset * TransformMath::World(parent)) ||
            (!plane && !PrimitiveGeometry::UploadVertices(entity.GetID(), built.Vertices, built.PrebuiltMesh)))
        {
            World::DestroyEntity(entity);
            return;
        }
        if (plane)
        {
            auto& mesh = entity.Get<MeshComponent>();
            mesh = sourceMesh;
            // 遠景タイルは粗い格子の頂点で描く。近いタイルは、所有者と同じ Nanite のメッシュを共有して
            // 画面サイズのテッセレーションで描く（Nanite で描けない間は従来の頂点で描く）
            if (built.Far)
            {
                mesh.NaniteMesh.reset();
            }
            entity.Get<TerrainChunkComponent>().MeshSource = built.Owner;
            if (built.Far)
            {
                mesh.LocalBoundsExtents.x *= kFarSpan;
                mesh.LocalBoundsExtents.z *= kFarSpan;
                entity.Get<TerrainChunkComponent>().PlaneLod = PlaneChunkComponent::FarLod;
            }
            GpuSceneChanges::Notify(entity.GetID(),
                                    GpuSceneDirtyFlags::Mesh | GpuSceneDirtyFlags::Bounds |
                                        GpuSceneDirtyFlags::Material);
        }
        SceneHierarchy::SetParent(entity.GetID(), built.Owner);
        const uint64_t serial = ++g_NextChunkSerial;
        entity.Get<TerrainChunkComponent>().Serial = serial;
        if (chunks.empty())
        {
            WriteGraphicsLog("Terrain stream %u: first chunk (%d, %d), %zu vertices, source=%s\n",
                             built.Owner, built.Coordinate.first, built.Coordinate.second,
                             plane ? static_cast<size_t>(sourceMesh.VertexCount) : built.Vertices.size(),
                             built.Far ? "far plane" : plane ? "shared plane" : size == 0 ? "solid graph" :
                                 built.HeightGraph ? "material graph" : "terrain noise");
        }
        chunks.emplace(built.Coordinate, TerrainChunk{entity.GetID(), serial});
        ++g_ChunksLoaded;
        g_FarChunksLoaded += built.Far;
    }

    SolidBuild BuildSolid(const MaterialGraphBake::NodeRequest& request)
    {
        ProcStudio::Mesh mesh;
        const auto result = MaterialGraphBake::RunNode(request, &mesh);
        SolidBuild build;
        if (!result.Success)
        {
            build.Error = result.Error;
            return build;
        }
        // Partition complete triangles after extracting the surface so adjoining chunks share normals
        // and a cave crossing a chunk boundary never gains an internal wall.
        const int divisions = (request.Resolution + 31) / 32;
        const auto tile = [&](float sum) {
            return clamp(static_cast<int>((sum / (3 * request.TerrainSize) + 0.5f) * divisions), 0, divisions - 1);
        };
        for (size_t i = 0; i < mesh.Indices.size(); i += 3)
        {
            Vertex triangle[3]{};
            float x = 0, z = 0;
            for (int j = 0; j < 3; ++j)
            {
                const auto index = mesh.Indices[i + j];
                const auto p = mesh.Positions[index];
                const auto n = mesh.Normals[index];
                const auto uv = mesh.UVs[index];
                triangle[j].Pos = {p.X, p.Y, p.Z};
                triangle[j].Normal = {n.X, n.Y, n.Z};
                triangle[j].Tex = {uv.X, uv.Y};
                triangle[j].Color = {1, 1, 1, 1};
                x += p.X;
                z += p.Z;
            }
            auto& vertices = build.Tiles[{tile(x), tile(z)}].Vertices;
            vertices.insert(vertices.end(), begin(triangle), end(triangle));
        }
        for (auto& [coordinate, tileBuild] : build.Tiles)
        {
            tileBuild.PrebuiltMesh = BuildTerrainChunkMeshData(tileBuild.Vertices);
        }
        return build;
    }

    void ClearSolid(TerrainStream& stream)
    {
        for (const auto& [coordinate, chunk] : stream.Chunks)
        {
            UnloadChunk(chunk);
        }
        stream.Chunks.clear();
    }

    void UpdateSolids()
    {
        for (auto it = g_Solids.begin(); it != g_Solids.end();)
        {
            const auto owner = it->first;
            if (Registry::IsAlive(owner) && ComponentManager::HasComponent<PlaneChunkComponent>(owner))
            {
                const auto& c = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(owner);
                if (c.Solid && c.Enabled && !EditorVisibility::IsHidden(owner))
                {
                    ++it;
                    continue;
                }
            }
            auto& state = it->second;
            ClearSolid(state.Mounted);
            state.Requested.reset();
            if (state.Job.valid() && state.Job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                ++it;
            else
                it = g_Solids.erase(it);
        }
        for (const auto owner : World::GetView<PlaneChunkComponent, MeshComponent, TransformComponent, MaterialComponent>())
        {
            const auto& c = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(owner);
            if (!c.Enabled || !c.Solid || EditorVisibility::IsHidden(owner))
                continue;
            auto& state = g_Solids[owner];
            const auto material = MaterialManager::SlotHandle(ComponentManager::GetComponentUnchecked<MaterialComponent>(owner), 0);
            const SolidShape wanted{material, material ? MaterialGraphEditor::SolidGraphRevision(material) : 0,
                clamp(c.SolidResolution, 16, 128), clamp(c.SolidSize, 0.01f, 10000.0f),
                clamp(c.SolidHeight, 0.0f, 10000.0f), clamp(c.SolidDepth, 0.01f, 10000.0f)};
            if (state.Job.valid())
            {
                if (state.Job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    continue;
                try
                {
                    auto result = state.Job.get();
                    if (state.Requested == wanted && result.Error.empty())
                    {
                        TerrainStream replacement;
                        for (auto& [coordinate, tileBuild] : result.Tiles)
                        {
                            ChunkBuild chunkBuild{};
                            chunkBuild.Owner = owner;
                            chunkBuild.Revision = 0;
                            chunkBuild.Coordinate = coordinate;
                            chunkBuild.Vertices = std::move(tileBuild.Vertices);
                            chunkBuild.PrebuiltMesh = std::move(tileBuild.PrebuiltMesh);
                            MountChunk(chunkBuild, replacement, 0);
                            if (!replacement.Chunks.contains(coordinate))
                            {
                                result.Error = "チャンクを GPU に転送できませんでした";
                                break;
                            }
                        }
                        if (result.Error.empty())
                        {
                            state.Mounted.Chunks.swap(replacement.Chunks);
                            WriteGraphicsLog("Solid terrain %u: mounted %zu chunks, resolution=%d\n",
                                             owner, state.Mounted.Chunks.size(), wanted.Resolution);
                        }
                        ClearSolid(replacement);
                    }
                    state.Status = result.Error;
                }
                catch (const std::exception& e)
                {
                    state.Status = e.what();
                }
            }
            if (state.Requested == wanted)
                continue;
            state.Requested = wanted;
            if (!material)
            {
                ClearSolid(state.Mounted);
                state.Status = "マテリアルを割り当ててください";
                continue;
            }
            MaterialGraphBake::NodeRequest request;
            request.Resolution = wanted.Resolution;
            request.TerrainSize = wanted.Size;
            request.TerrainHeight = wanted.Height;
            request.TerrainBaseDepth = wanted.Depth;
            if (MaterialGraphEditor::PrepareSolid(material, request, state.Status))
            {
                state.Status = "ソリッドを更新中…";
                state.PendingGpu = request.Gpu;
                state.Job = std::async(std::launch::async, BuildSolid, std::move(request));
            }
        }
    }

    bool UpdatePlaneRing(EntityID owner, TerrainStream& stream, const StreamTarget& target, size_t resident)
    {
        const ChunkCoordinate center = PlaneBlock(target.Center);
        const int nearRadius = target.Radius / kFarSpan;
        const int outerRadius = nearRadius + 1;
        ChunkCoordinate selected{};
        int priority = INT_MAX;
        int selectedNet = 0;
        bool selectFar = false;
        for (int z = -outerRadius; z <= outerRadius; ++z)
        {
            for (int x = -outerRadius; x <= outerRadius; ++x)
            {
                const ChunkCoordinate block{center.first + x * kFarSpan, center.second + z * kFarSpan};
                const bool farBlock = block != ChunkCoordinate{} && PlaneBlockDistance(block, target) > nearRadius;
                const bool hasFar = stream.FarChunks.contains(block);
                int missing = 0, loaded = 0;
                for (int dz = 0; dz < kFarSpan; ++dz)
                {
                    for (int dx = 0; dx < kFarSpan; ++dx)
                    {
                        const ChunkCoordinate tile{block.first + dx, block.second + dz};
                        if (tile != ChunkCoordinate{})
                        {
                            stream.Chunks.contains(tile) ? ++loaded : ++missing;
                        }
                    }
                }
                const int net = farBlock ? 1 - loaded : missing - static_cast<int>(hasFar);
                const int score = x * x + z * z;
                if ((farBlock ? !hasFar : missing > 0) && score < priority &&
                    static_cast<int>(resident) + net <= static_cast<int>(kResidentChunkLimit))
                {
                    selected = block;
                    priority = score;
                    selectFar = farBlock;
                    selectedNet = net;
                }
            }
        }
        if (priority == INT_MAX)
        {
            return false;
        }

        // Keep the old representation until its whole replacement is mounted.
        if (selectFar)
        {
            MountChunk({owner, stream.BuildRevision, selected, {}, {}, true}, stream, 0, true);
            if (!stream.FarChunks.contains(selected))
            {
                return false;
            }
        }
        vector<ChunkCoordinate> installed;
        for (int z = 0; z < kFarSpan; ++z)
        {
            for (int x = 0; x < kFarSpan; ++x)
            {
                const ChunkCoordinate tile{selected.first + x, selected.second + z};
                const auto existing = stream.Chunks.find(tile);
                if (selectFar)
                {
                    if (existing != stream.Chunks.end())
                    {
                        UnloadChunk(existing->second);
                        stream.Chunks.erase(existing);
                    }
                }
                else if (tile != ChunkCoordinate{} && existing == stream.Chunks.end())
                {
                    MountChunk({owner, stream.BuildRevision, tile}, stream, 0, true);
                    const auto added = stream.Chunks.find(tile);
                    if (added == stream.Chunks.end())
                    {
                        for (const auto& previous : installed)
                        {
                            UnloadChunk(stream.Chunks.at(previous));
                            stream.Chunks.erase(previous);
                        }
                        return false;
                    }
                    installed.push_back(tile);
                    ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(added->second.Entity).PlaneLod =
                        PlaneLod(target, tile, 0);
                }
            }
        }
        if (!selectFar)
        {
            if (const auto old = stream.FarChunks.find(selected); old != stream.FarChunks.end())
            {
                UnloadChunk(old->second);
                stream.FarChunks.erase(old);
            }
        }
        g_PeakResidentChunks = (max)(g_PeakResidentChunks, static_cast<size_t>(static_cast<int>(resident) + selectedNet));
        return true;
    }

    vector<Vertex> BuildTerrainVertices(const Procedural::TerrainSettings& settings)
    {
        const int resolution = clamp(settings.Resolution, 4, 256);
        const int side = resolution + 1;
        const float size = clamp(settings.Size, 1.0f, 500.0f);
        const float spacing = size / resolution;
        const auto heights = Procedural::BuildHeightMap(settings);
        vector<Vertex> lattice(heights.size());
        for (int row = 0; row < side; ++row)
        {
            for (int column = 0; column < side; ++column)
            {
                const int left = (max)(column - 1, 0);
                const int right = (min)(column + 1, resolution);
                const int lower = (max)(row - 1, 0);
                const int upper = (min)(row + 1, resolution);
                const float slopeX =
                    (heights[row * side + right] - heights[row * side + left]) / ((right - left) * spacing);
                const float slopeZ =
                    (heights[upper * side + column] - heights[lower * side + column]) / ((upper - lower) * spacing);
                Vertex& vertex = lattice[row * side + column];
                vertex.Pos = {column * spacing - size * 0.5f, heights[row * side + column],
                              row * spacing - size * 0.5f};
                XMStoreFloat3(&vertex.Normal, XMVector3Normalize(XMVectorSet(-slopeX, 1.0f, -slopeZ, 0.0f)));
                vertex.Tex = {static_cast<float>(column) / resolution, static_cast<float>(row) / resolution};
                const float rock = clamp((1.0f - vertex.Normal.y) * 3.0f, 0.0f, 1.0f);
                vertex.Color = {0.16f + rock * 0.32f, 0.36f + rock * 0.10f, 0.11f + rock * 0.31f, 1.0f};
            }
        }
        vector<Vertex> vertices;
        vertices.reserve(static_cast<size_t>(resolution) * resolution * 6);
        for (int row = 0; row < resolution; ++row)
        {
            for (int column = 0; column < resolution; ++column)
            {
                const int first = row * side + column;
                // レンダラーの左手座標系では時計回り。
                vertices.push_back(lattice[first]);
                vertices.push_back(lattice[first + side]);
                vertices.push_back(lattice[first + 1]);
                vertices.push_back(lattice[first + 1]);
                vertices.push_back(lattice[first + side]);
                vertices.push_back(lattice[first + side + 1]);
            }
        }
        return vertices;
    }
}

bool ProceduralScene::GetLiveUpdate()
{
    return g_LiveUpdate;
}

const PlaneChunkComponent* ProceduralScene::GetActivePlaneChunks(EntityID entity)
{
    if (ComponentManager::HasComponent<TerrainChunkComponent>(entity))
    {
        entity = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity).MeshSource;
    }
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PlaneChunkComponent>(entity))
    {
        return nullptr;
    }
    const auto& chunks = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(entity);
    return chunks.Enabled && !chunks.Solid ? &chunks : nullptr;
}

bool ProceduralScene::HasResidentPlaneChunks()
{
    return std::ranges::any_of(g_TerrainStreams, [](const auto& entry) {
        return entry.second.Plane && (!entry.second.Chunks.empty() || !entry.second.FarChunks.empty());
    });
}

void ProceduralScene::SetLiveUpdate(bool enabled)
{
    g_LiveUpdate = enabled;
}

EntityID ProceduralScene::GenerateTerrain(const Procedural::TerrainSettings& settings, EntityID target)
{
    const bool replace =
        Registry::IsAlive(target) && ComponentManager::HasComponent<ProceduralTerrainComponent>(target);
    Entity entity(target);
    if (!replace)
    {
        entity = World::CreateEntity()
                     .Add<NameComponent>()
                     .Add<TransformComponent>()
                     .Add<MeshComponent>()
                     .Add<MaterialComponent>()
                     .Add<ProceduralTerrainComponent>();
        if (!entity.IsValid())
        {
            return g_kINVALID_ENTITY;
        }
        entity.SetName("Procedural Terrain " + to_string(entity.GetID()));
        XMStoreFloat4x4(&entity.Get<TransformComponent>().WorldMatrix, XMMatrixIdentity());
        auto& material = entity.Get<MaterialComponent>();
        material.ShaderClassMode = MaterialMode::Manual;
        material.ShaderClass = ShaderClass::PBR;
        material.UseTexture = false;
    }
    auto& mesh = entity.Get<MeshComponent>();
    const bool streamed = settings.ChunkRadius > 0;
    if (replace && mesh.VertexBuffer && !GraphicsDevice::WaitForGpuIdle())
    {
        return g_kINVALID_ENTITY;
    }
    if (streamed)
    {
        mesh = {};
        GpuSceneChanges::Notify(entity.GetID(), GpuSceneDirtyFlags::Mesh | GpuSceneDirtyFlags::Bounds);
    }
    else if (!PrimitiveGeometry::UploadVertices(entity.GetID(), BuildTerrainVertices(settings)))
    {
        if (!replace)
        {
            World::DestroyEntity(entity);
        }
        return g_kINVALID_ENTITY;
    }
    auto& terrain = entity.Get<ProceduralTerrainComponent>();
    terrain.Settings = settings;
    terrain.StreamRevision = ++g_NextTerrainRevision;
    entity.Get<TransformComponent>().IsDirty = true;
    return entity.GetID();
}

EntityID ProceduralScene::CreateSolid(AssetHandle material, const PlaneChunkComponent& settings)
{
    auto entity = World::CreateEntity();
    if (!entity.IsValid())
        return g_kINVALID_ENTITY;
    entity.Add<NameComponent>().Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<PlaneChunkComponent>();
    entity.SetName("Solid Terrain " + to_string(entity.GetID()));
    XMStoreFloat4x4(&entity.Get<TransformComponent>().WorldMatrix, XMMatrixIdentity());
    entity.Get<PlaneChunkComponent>() = settings;
    if (!MaterialManager::Assign(entity.GetID(), 0, material))
    {
        World::DestroyEntity(entity);
        return g_kINVALID_ENTITY;
    }
    return entity.GetID();
}

std::string ProceduralScene::SolidStatus(EntityID entity)
{
    const auto it = g_Solids.find(entity);
    return it == g_Solids.end() ? std::string{} : it->second.Status;
}

void ProceduralScene::SetPlanetPreviewMode(PlanetPreviewMode mode)
{
    if (mode == PlanetPreviewMode::Off || ProjectManager::IsPlaying())
    {
        UnifiedField::PlanetCamera::Reset();
        StopLivePlanet();
        return;
    }
    if (mode != PlanetPreviewMode::TerrainCap && mode != PlanetPreviewMode::AdaptiveAsteroid &&
        mode != PlanetPreviewMode::PlanetSurfaceWindow && mode != PlanetPreviewMode::DynamicEarth)
        return;
    // A mode change changes the requested key, not the effective resident.
    // It only replaces the visible preview once the new revision is staged.
    g_LivePlanet.Mode = mode;
    g_LivePlanet.Enabled = true;
    if (mode == PlanetPreviewMode::DynamicEarth)
    {
        g_LivePlanet.GpuUnavailable = false;
        g_LivePlanet.Status = "全球の描画を準備中…";
    }
    else
    {
        UnifiedField::PlanetCamera::Reset();
    }
}

bool ProceduralScene::WantsGpuGlobe()
{
    return GetPlanetPreviewMode() == PlanetPreviewMode::DynamicEarth && !g_LivePlanet.GpuUnavailable &&
           RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED;
}

float ProceduralScene::GlobeNavigationScale(XMFLOAT3 position)
{
    if (!WantsGpuGlobe() || ProjectManager::IsPlaying())
    {
        return 1.0f;
    }

    constexpr auto earth = PlanetPreviewGeo::EarthSurfaceWindow;
    const double x = double(position.x);
    const double y = double(position.y) - PlanetPreviewGeo::CentreScene().y;
    const double z = double(position.z);
    const double altitudeMetres = std::hypot(x, y, z) * PlanetPreviewGeo::MetresPerSceneUnit - earth.radius;

    // Smoothly accelerate flight speed in high atmosphere and space orbit.
    if (altitudeMetres > 14000.0)
    {
        const double orbitalFactor = 1.0 + (altitudeMetres - 14000.0) / 1800000.0;
        return static_cast<float>(std::clamp(orbitalFactor, 1.0, 12.0));
    }

    const auto& settings = UnifiedField::PlanetGlobe::GetSettings();
    const auto detailed = PlanetRelief::EvaluateDetailed(
        {x, y, z}, earth.seed, double(settings.RiverStrength),
        double(settings.CliffStrataStrength), double(settings.SeaLevelOffsetMetres));
    const double groundMetres = detailed.HasWater
        ? (std::max)(detailed.TerrainHeightMetres, detailed.WaterHeightMetres)
        : detailed.TerrainHeightMetres;
    const double clearanceMetres = altitudeMetres - groundMetres;
    const double clampedClearance = std::clamp(std::abs(clearanceMetres), 1.0, PlanetPreviewGeo::MetresPerSceneUnit);
    return static_cast<float>(clampedClearance / PlanetPreviewGeo::MetresPerSceneUnit);
}

void ProceduralScene::ReportGpuGlobe(bool available, bool recorded, const char* statistics)
{
    g_LivePlanet.GpuUnavailable = !available;
    if (recorded && statistics && *statistics)
    {
        static char display[160];
        strcpy_s(display, statistics);
        g_LivePlanet.Status = display;
        return;
    }
    g_LivePlanet.Status = !available ? "GPU を初期化できないため CPU 描画に切り替えます。"
        : recorded ? "全球を表示中（GPU チャンク差分更新・連続 LOD）" : "透視カメラを惑星の中心以外に置いてください。";
}

ProceduralScene::PlanetPreviewMode ProceduralScene::GetPlanetPreviewMode()
{
    return g_LivePlanet.Enabled ? g_LivePlanet.Mode : PlanetPreviewMode::Off;
}

void ProceduralScene::SetPlanetPreviewEnabled(bool enabled)
{
    SetPlanetPreviewMode(enabled ? PlanetPreviewMode::TerrainCap : PlanetPreviewMode::Off);
}

bool ProceduralScene::StopPlanetPreviewForHistory()
{
    if (!g_LivePlanet.Enabled && !Registry::IsCurrent(g_LivePlanet.Visible))
        return true;
    const auto preview = g_LivePlanet.Visible;
    CollectLivePlanetRetired();
    StopLivePlanet(); // Cancels queued generations without joining the CPU worker.
    return !Registry::IsCurrent(preview);
}

bool ProceduralScene::IsPlanetPreviewEnabled()
{
    return g_LivePlanet.Enabled;
}

const char* ProceduralScene::PlanetPreviewStatus()
{
    return g_LivePlanet.Status;
}

void ProceduralScene::UpdateTerrainChunks()
{
    UpdateLivePlanet();
    const UINT64 completed = GraphicsDevice::GetCompletedFence();
    std::erase_if(g_RetiredTerrainBuffers, [completed](const auto& buffer) { return buffer.Fence <= completed; });
    UpdateSolids();

    ChunkBuild ready;
    if (g_TerrainBuild.valid() && g_TerrainBuild.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        try
        {
            ready = g_TerrainBuild.get();
        }
        catch (const std::exception& error)
        {
            WriteGraphicsLog("Terrain chunk build failed: %s\n", error.what());
        }
    }

    const EntityID camera = Camera::GetCameraEntity();
    const bool hasCamera = SceneHierarchy::HasTransform(camera);
    const XMVECTOR cameraPosition = hasCamera
        ? TransformMath::World(ComponentManager::GetComponentUnchecked<TransformComponent>(camera)).r[3]
        : XMVectorZero();
    map<EntityID, StreamTarget> centers;
    for (EntityID owner : World::GetView<PlaneChunkComponent, MeshComponent, TransformComponent, MaterialComponent>())
    {
        const auto& chunks = ComponentManager::GetComponentUnchecked<PlaneChunkComponent>(owner);
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(owner);
        ChunkCoordinate center;
        XMFLOAT2 cameraTile;
        if (hasCamera && chunks.Enabled && !chunks.Solid && !EditorVisibility::IsHidden(owner) && mesh.VertexBuffer &&
            mesh.PrimitiveType == static_cast<int>(ObjectType::PLANE) && mesh.HasLocalBounds &&
            ChunkCenter(owner, cameraPosition, mesh.LocalBoundsExtents.x * 2, mesh.LocalBoundsExtents.z * 2,
                        true, center, &cameraTile))
        {
            auto& stream = g_TerrainStreams.try_emplace(owner).first->second;
            shared_ptr<StaticMeshData> replaced;
            if (PrimitiveGeometry::EnsureChunkPlaneMeshlets(owner, &replaced))
            {
                // 2 回目以降の差し替え（本体のメッシュが作り直された）では、作り直された方を元として持つ
                if (replaced != stream.ChunkNaniteMesh.lock())
                {
                    stream.OriginalNaniteMesh = std::move(replaced);
                }
                stream.ChunkNaniteMesh = mesh.NaniteMesh;
            }
            const bool farTiles = chunks.FarTiles && VertexDeformation::CanTileDisplacedPlane(owner);
            if (farTiles)
            {
                auto anchor = PlaneBlock(center);
                if (stream.FarAnchor)
                {
                    const auto stay = [](float camera, int previous) {
                        // Tile centers are integral. Keep the last block a quarter tile past either edge.
                        return camera >= previous - 0.75f && camera <= previous + kFarSpan - 0.25f;
                    };
                    if (stay(cameraTile.x, stream.FarAnchor->first))
                    {
                        anchor.first = stream.FarAnchor->first;
                    }
                    if (stay(cameraTile.y, stream.FarAnchor->second))
                    {
                        anchor.second = stream.FarAnchor->second;
                    }
                }
                stream.FarAnchor = anchor;
                center = anchor;
            }
            else
            {
                stream.FarAnchor.reset();
            }
            centers.emplace(owner, StreamTarget{center, clamp(chunks.Radius, 1, 3), true, cameraTile, chunks.AutoLod,
                                                farTiles});
        }
    }
    for (EntityID owner : World::GetView<ProceduralTerrainComponent, TransformComponent, MaterialComponent>())
    {
        const auto& terrain = ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(owner);
        ChunkCoordinate center;
        const float size = ChunkSize(terrain.Settings);
        if (hasCamera && terrain.Settings.ChunkRadius > 0 && !EditorVisibility::IsHidden(owner) &&
            ChunkCenter(owner, cameraPosition, size, size, false, center))
        {
            centers.emplace(owner, StreamTarget{center, clamp(terrain.Settings.ChunkRadius, 1, 3), false});
            g_TerrainStreams.try_emplace(owner);
        }
    }

    size_t resident = 0;
    for (auto stream = g_TerrainStreams.begin(); stream != g_TerrainStreams.end();)
    {
        const EntityID owner = stream->first;
        const auto center = centers.find(owner);
        auto& state = stream->second;
        if (center == centers.end())
        {
            for (const auto& [coordinate, chunk] : state.Chunks)
            {
                UnloadChunk(chunk);
            }
            for (const auto& [coordinate, chunk] : state.FarChunks)
            {
                UnloadChunk(chunk);
            }
            // コンポーネントの削除 / 無効化 / ソリッド化 / 非表示：本体を元の Nanite メッシュに戻す
            RestoreOwnerNaniteMesh(owner, state);
            stream = g_TerrainStreams.erase(stream);
            continue;
        }
        const auto& target = center->second;
        const auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(owner);
        const int radius = target.Radius;
        const uint64_t revision = target.Plane
            ? ComponentManager::GetComponentUnchecked<MeshComponent>(owner).GeometryHash
            : ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(owner).StreamRevision;
        const auto materialHandle = MaterialManager::SlotHandle(material, 0);
        const uint64_t materialSignature = ComputeChunkMaterialSignature(material);
        const bool materialChanged = state.Material != materialHandle;
        const bool materialContentChanged = materialChanged || state.MaterialSignature != materialSignature;
        const bool reset = state.BuildRevision == 0 || state.Plane != target.Plane || state.Revision != revision ||
                           (!target.Plane && materialChanged);
        if (reset)
        {
            state.BuildRevision = ++g_NextTerrainRevision;
            state.Revision = revision;
            state.Plane = target.Plane;
            state.Material = materialHandle;
            state.MaterialSignature = materialSignature;
            state.HeightSourceLoaded = false;
            state.HeightGraph.reset();
        }
        const auto& ownerMesh = ComponentManager::GetComponentUnchecked<MeshComponent>(owner);
        for (auto chunk = state.Chunks.begin(); chunk != state.Chunks.end();)
        {
            const bool alive = ChunkAlive(chunk->second);
            const bool outside = target.FarTiles
                ? PlaneBlockDistance(chunk->first, target) > radius / kFarSpan + 1
                : ChunkDistance(chunk->first, target.Center) > radius + 1;
            if (!alive || reset || outside)
            {
                UnloadChunk(chunk->second);
                chunk = state.Chunks.erase(chunk);
            }
            else
            {
                if (materialContentChanged)
                {
                    ComponentManager::GetComponentUnchecked<MaterialComponent>(chunk->second.Entity) = material;
                }
                if (target.Plane)
                {
                    auto& chunkMesh = ComponentManager::GetComponentUnchecked<MeshComponent>(chunk->second.Entity);
                    bool meshUpdated = false;
                    if (chunkMesh.NaniteMesh != ownerMesh.NaniteMesh)
                    {
                        chunkMesh.NaniteMesh = ownerMesh.NaniteMesh;
                        meshUpdated = true;
                    }
                    if (meshUpdated || materialContentChanged)
                    {
                        GpuSceneChanges::Notify(chunk->second.Entity,
                                                GpuSceneDirtyFlags::Mesh | GpuSceneDirtyFlags::Bounds |
                                                    GpuSceneDirtyFlags::Material);
                    }
                    auto& instance = ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(chunk->second.Entity);
                    instance.PlaneLod = PlaneLod(target, chunk->first, instance.PlaneLod);
                }
                ++chunk;
            }
        }
        std::erase_if(state.FarChunks, [&](const auto& entry) {
            if (!target.FarTiles || reset || !ChunkAlive(entry.second) ||
                PlaneBlockDistance(entry.first, target) > radius / kFarSpan + 1)
            {
                UnloadChunk(entry.second);
                return true;
            }
            if (materialContentChanged)
            {
                ComponentManager::GetComponentUnchecked<MaterialComponent>(entry.second.Entity) = material;
                GpuSceneChanges::Notify(entry.second.Entity,
                                        GpuSceneDirtyFlags::Material | GpuSceneDirtyFlags::Bounds);
            }
            return false;
        });
        if (target.Plane && materialChanged)
        {
            state.Material = materialHandle;
        }
        if (materialContentChanged)
        {
            state.MaterialSignature = materialSignature;
        }
        resident += state.Chunks.size() + state.FarChunks.size();
        ++stream;
    }

    // CPU generation and GPU uploads have separate budgets. No upload may block on a GPU fence.
    if (centers.empty() || g_RetiredTerrainBuffers.size() >= kRetiredChunkLimit)
    {
        return;
    }
    bool mounted = false;
    if (ready.Owner != g_kINVALID_ENTITY)
    {
        const auto center = centers.find(ready.Owner);
        if (center != centers.end() && !center->second.Plane)
        {
            const auto& terrain = ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(ready.Owner);
            auto& stream = g_TerrainStreams.at(ready.Owner);
            const int radius = center->second.Radius;
            if (ready.Revision == stream.BuildRevision)
            {
                stream.HeightSourceLoaded = true;
                stream.HeightGraph = ready.HeightGraph;
            }
            if (ready.Revision == stream.BuildRevision && ChunkDistance(ready.Coordinate, center->second.Center) <= radius)
            {
                if (resident >= kResidentChunkLimit)
                {
                    // Prefer a needed tile over an already loaded tile in the unload margin.
                    for (auto tile = stream.Chunks.begin(); tile != stream.Chunks.end(); ++tile)
                    {
                        if (ChunkDistance(tile->first, center->second.Center) > radius)
                        {
                            UnloadChunk(tile->second);
                            stream.Chunks.erase(tile);
                            --resident;
                            break;
                        }
                    }
                }
                if (resident < kResidentChunkLimit)
                {
                    const size_t before = stream.Chunks.size();
                    MountChunk(ready, stream, ChunkSize(terrain.Settings));
                    mounted = stream.Chunks.size() != before;
                    resident += stream.Chunks.size() - before;
                    g_PeakResidentChunks = (max)(g_PeakResidentChunks, resident);
                }
            }
        }
    }
    auto center = centers.upper_bound(g_LastTerrainServed);
    for (size_t index = 0; index < centers.size(); ++index)
    {
        if (center == centers.end())
        {
            center = centers.begin();
        }
        const auto [owner, target] = *center++;
        if ((target.Plane && mounted) || (!target.Plane && g_TerrainBuild.valid()))
        {
            continue;
        }
        const auto coordinate = target.Center;
        auto& stream = g_TerrainStreams.at(owner);
        if (target.FarTiles)
        {
            if (UpdatePlaneRing(owner, stream, target, resident))
            {
                g_LastTerrainServed = owner;
                return;
            }
            continue;
        }
        const auto& chunks = stream.Chunks;
        const int radius = target.Radius;
        if (resident >= kResidentChunkLimit &&
            std::ranges::none_of(chunks, [&](const auto& tile) { return ChunkDistance(tile.first, coordinate) > radius; }))
        {
            continue;
        }
        ChunkCoordinate nearest{};
        int bestDistance = INT_MAX;
        for (int z = -radius; z <= radius; ++z)
        {
            for (int x = -radius; x <= radius; ++x)
            {
                const ChunkCoordinate tile{coordinate.first + x, coordinate.second + z};
                const int distance = x * x + z * z;
                if (distance < bestDistance && !chunks.contains(tile) && (!target.Plane || tile != ChunkCoordinate{}))
                {
                    nearest = tile;
                    bestDistance = distance;
                }
            }
        }
        if (bestDistance != INT_MAX)
        {
            g_LastTerrainServed = owner;
            if (target.Plane)
            {
                if (resident >= kResidentChunkLimit)
                {
                    const auto outside = std::ranges::find_if(chunks, [&](const auto& tile) {
                        return ChunkDistance(tile.first, coordinate) > radius;
                    });
                    UnloadChunk(outside->second);
                    stream.Chunks.erase(outside);
                    --resident;
                }
                const size_t before = chunks.size();
                MountChunk(ChunkBuild{owner, stream.BuildRevision, nearest}, stream, 0, true);
                if (const auto tile = chunks.find(nearest); tile != chunks.end())
                {
                    ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(tile->second.Entity).PlaneLod =
                        PlaneLod(target, nearest, 0);
                }
                g_PeakResidentChunks = (max)(g_PeakResidentChunks, resident + chunks.size() - before);
                return;
            }
            const auto& terrain = ComponentManager::GetComponentUnchecked<ProceduralTerrainComponent>(owner);
            const auto materialPath = stream.HeightSourceLoaded ? filesystem::path{}
                : MaterialManager::Registry().Resolve(stream.Material);
            g_TerrainBuild = std::async(std::launch::async, [owner, nearest, settings = terrain.Settings,
                revision = stream.BuildRevision, graph = stream.HeightGraph, materialPath] {
                const auto heightGraph = graph ? graph : LoadTerrainHeightGraph(materialPath);
                vector<Vertex> vertices = BuildChunk(settings, nearest, heightGraph.get());
                shared_ptr<StaticMeshData> prebuiltMesh = BuildTerrainChunkMeshData(vertices);
                return ChunkBuild{owner, revision, nearest, std::move(vertices), heightGraph, false,
                                  std::move(prebuiltMesh)};
            });
            return;
        }
    }
}

void ProceduralScene::ShutdownTerrainChunks(bool fullEngineShutdown)
{
    if (fullEngineShutdown)
        g_LivePlanet.Retired = {}; // The graphics queue has already drained.
    else
        CollectLivePlanetRetired();
    StopLivePlanet();
    if (fullEngineShutdown)
    {
        if (g_LivePlanet.Worker.valid())
        {
            try
            {
                auto finished = g_LivePlanet.Worker.get(); // CPU-only; no render queue dependency.
                (void)g_LivePlanet.Coordinator.Finish(std::move(finished.Completion));
            }
            catch (const std::exception& e)
            {
                (void)g_LivePlanet.Coordinator.Fail(g_LivePlanet.InFlight);
                WriteGraphicsLog("Planet preview worker closed with failure: %s\n", e.what());
            }
            g_LivePlanet.InFlight = {};
        }
        g_LivePlanet.Retired = {};
    }
    // A scene switch runs before EndDraw. Joining a solid worker here would block
    // the very Execute call that records its pending bake. Leave other jobs alone.
    for (auto& [owner, solid] : g_Solids)
        MaterialGraphGpu::DiscardPending(solid.PendingGpu.lock());
    // Scene destruction and engine shutdown already wait for GPU idle.
    g_TerrainBuild = {};
    for (auto& [owner, solid] : g_Solids)
        ClearSolid(solid.Mounted);
    g_Solids.clear();
    if (g_ChunksLoaded > 0)
    {
        WriteGraphicsLog("Terrain streaming: loaded=%zu, unloaded=%zu, peak resident=%zu\n", g_ChunksLoaded,
                         g_ChunksUnloaded, g_PeakResidentChunks);
    }
    if (g_FarChunksLoaded > 0)
    {
        WriteGraphicsLog("Terrain far tiles: loaded=%zu, span=%d\n", g_FarChunksLoaded, kFarSpan);
    }
    for (auto& [owner, stream] : g_TerrainStreams)
    {
        for (const auto& [coordinate, chunk] : stream.Chunks)
        {
            UnloadChunk(chunk);
        }
        for (const auto& [coordinate, chunk] : stream.FarChunks)
        {
            UnloadChunk(chunk);
        }
        RestoreOwnerNaniteMesh(owner, stream);
    }
    g_TerrainStreams.clear();
    g_RetiredTerrainBuffers.clear();
    g_LastTerrainServed = g_kINVALID_ENTITY;
    g_ChunksLoaded = 0;
    g_ChunksUnloaded = 0;
    g_PeakResidentChunks = 0;
    g_FarChunksLoaded = 0;
}

void ProceduralScene::UpdateMotion(float deltaTime)
{
    if (ProjectManager::IsPaused())
    {
        return;
    }
    for (EntityID entity : World::GetView<ProceduralMotionComponent, TransformComponent>())
    {
        auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        if (ComponentManager::HasComponent<PhysicsComponent>(entity))
        {
            const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
            if (physics.UsePhysics && physics.BodyType != PhysicsBodyType::Kinematic)
            {
                continue;
            }
        }
        if (!motion.Enabled || (!ProjectManager::IsSimulationRunning() && !motion.PreviewInEditor))
        {
            continue;
        }
        motion.Time += clamp(static_cast<double>(deltaTime), 0.0, 0.1);
        if (motion.Target == Procedural::MotionTarget::MeshVertices)
        {
            continue;
        }
        const auto offset =
            Procedural::SampleMotion(motion.Method, motion.Time, motion.Speed,
                                     {motion.Amplitude.x, motion.Amplitude.y, motion.Amplitude.z}, motion.Seed);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        transform.Position = {motion.Origin.x + offset.X, motion.Origin.y + offset.Y, motion.Origin.z + offset.Z};
        transform.IsDirty = true;
    }
}

void ProceduralScene::ResetMotion(EntityID entity)
{
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ProceduralMotionComponent>(entity) ||
        !ComponentManager::HasComponent<TransformComponent>(entity))
    {
        return;
    }
    auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
    auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
    motion.Time = 0.0;
    VertexDeformation::ResetHistory(entity);
    transform.Position = motion.Origin;
    transform.IsDirty = true;
}

bool ProceduralScene::SavePreset(const char* path, const Procedural::TerrainSettings& settings)
{
    ofstream file(path);
    return Procedural::WriteTerrainPreset(file, settings);
}

bool ProceduralScene::LoadPreset(const char* path, Procedural::TerrainSettings& settings)
{
    ifstream file(path);
    return Procedural::ReadTerrainPreset(file, settings);
}

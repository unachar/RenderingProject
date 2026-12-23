#include "pch.h"
#include "geometrygraphruntime.h"
#include "geometrynodes/geometryoutput.h"
#include "geometrynodes/nodelibrary.h"
#include "geometrygpudevice.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "materialmanager.h"
#include "primitivegeometry.h"
#include "proceduralcomponents.h"
#include "proceduralinstances.h"
#include "scenehierarchy.h"
#include "staticmodel.h"
#include "texturemanager.h"
#include "world.h"
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_set>

using namespace GeoNodes;
using EntityRef = Registry::EntityRef;

namespace
{
    // これより多いインスタンスは、エンティティを作らずに InstancingSystem でまとめて描く
    constexpr size_t kEntityInstanceLimit = 32;
    constexpr size_t kBakeEntityLimit = 2048;
    constexpr size_t kSetInstanceLimit = 1'000'000; // 1 組あたり（入力 144 MB + 出力 64 MB）

    static_assert(sizeof(RenderVertex) == sizeof(Vertex) && offsetof(RenderVertex, Normal) == offsetof(Vertex, Normal) &&
                  offsetof(RenderVertex, Uv) == offsetof(Vertex, Tex) && offsetof(RenderVertex, Color) == offsetof(Vertex, Color));
    static_assert(sizeof(Matrix) == sizeof(XMFLOAT4X4));

    filesystem::path Utf8Path(const std::string& path)
    {
        return filesystem::path(std::u8string(path.begin(), path.end()));
    }
    XMFLOAT4X4 ToXm(const Matrix& m)
    {
        XMFLOAT4X4 out;
        memcpy(&out, &m, sizeof(out));
        return out;
    }

    // ---------------------------------------------------------------- 評価スレッド
    struct PreparedPart
    {
        std::string Material;
        uint64_t Hash = 0;
        std::vector<Vertex> Vertices; // 既に GPU にある形なら空
        std::shared_ptr<StaticMeshData> Mesh;
        std::vector<Matrix> Transforms;
        Bounds Box;
        size_t VertexCount = 0;
        bool UseSet = false;
    };
    struct Prepared
    {
        std::vector<PreparedPart> Parts;
        GeometryGraphRuntime::ResultPtr Result;
        std::vector<std::string> Warnings;
        size_t Triangles = 0, DrawnTriangles = 0, Instances = 0;
        double PrepareMs = 0;
        std::string Error;
    };
    struct Job
    {
        EntityRef Owner;
        uint64_t Ticket = 0;
        GeometryGraphRuntime::DocumentPtr Document;
        GeometryGraphRuntime::ResultPtr Ready; // エディターが評価済みなら、評価を省く
        EvalSettings Settings;
        std::shared_ptr<Evaluator> Eval;
        std::unordered_set<uint64_t> Resident; // 転送し直さなくてよい形
        std::shared_ptr<std::atomic<bool>> Cancel;
        bool ShowViewer = false;
    };
    struct Finished
    {
        EntityRef Owner;
        uint64_t Ticket = 0;
        Prepared Output;
    };

    Prepared Prepare(Job& job)
    {
        Prepared out;
        out.Result = job.Ready;
        if (!out.Result)
            out.Result = std::make_shared<const EvalResult>(job.Eval->Run(*job.Document, job.Settings, job.Cancel.get()));
        if (job.Cancel->load())
            return out;
        const auto start = chrono::steady_clock::now();
        const bool viewer = job.ShowViewer && out.Result->HasViewer;
        OutputSettings settings;
        settings.ShowPoints = viewer;
        if (viewer)
            settings.ColorAttribute = "viewer";
        RenderOutput render = BuildRenderOutput(viewer ? out.Result->Viewer : out.Result->Geometry, settings);
        out.Triangles = render.Triangles, out.DrawnTriangles = render.DrawnTriangles, out.Instances = render.Instances;
        out.Warnings = std::move(render.Warnings);
        for (auto& part : render.Parts)
        {
            if (job.Cancel->load())
                return out;
            if (part.Vertices.empty() || part.Transforms.empty())
                continue;
            PreparedPart p;
            p.Material = std::move(part.Material), p.Transforms = std::move(part.Transforms), p.Box = part.Box, p.VertexCount = part.Vertices.size();
            p.UseSet = part.Instanced && p.Transforms.size() > kEntityInstanceLimit;
            p.Hash = Hasher{}.Add(part.GeometryHash).Add(static_cast<uint64_t>(p.UseSet)).Value;
            if (p.Transforms.size() > kSetInstanceLimit)
            {
                out.Warnings.push_back("インスタンスが多すぎるため、" + std::to_string(kSetInstanceLimit) + " 個だけ表示しています");
                p.Transforms.resize(kSetInstanceLimit);
            }
            if (!part.Colors.empty())
                out.Warnings.push_back("インスタンスごとの色は、シーンでは反映されません（色ごとに Set Material で分けてください）");
            if (!job.Resident.contains(p.Hash))
            {
                p.Vertices.resize(part.Vertices.size());
                memcpy(p.Vertices.data(), part.Vertices.data(), part.Vertices.size() * sizeof(Vertex));
                for (auto& v : p.Vertices)
                    v.Color.w = 1; // エンジンでは、頂点色のアルファはマテリアルの部位番号
                if (!p.UseSet) // 仮想ジオメトリ・メッシュシェーダー用のクラスターもここで作る
                    p.Mesh = PrimitiveGeometry::BuildStaticMeshData(p.Vertices, true);
            }
            part.Vertices = {};
            out.Parts.push_back(std::move(p));
        }
        std::sort(out.Warnings.begin(), out.Warnings.end());
        out.Warnings.erase(std::unique(out.Warnings.begin(), out.Warnings.end()), out.Warnings.end());
        out.PrepareMs = chrono::duration<double, milli>(chrono::steady_clock::now() - start).count();
        return out;
    }

    class Worker
    {
      public:
        ~Worker() { Stop(); }
        void Submit(Job job)
        {
            const lock_guard lock(m_Lock);
            // 同じオブジェクトの古い依頼は捨てる
            std::erase_if(m_Queue, [&](const Job& j) { return j.Owner.Id == job.Owner.Id; });
            m_Queue.push_back(std::move(job));
            if (!m_Thread.joinable())
                m_Stop = false, m_Thread = thread([this] { Loop(); });
            m_Wake.notify_one();
        }
        std::vector<Finished> Take()
        {
            const lock_guard lock(m_Lock);
            return std::exchange(m_Done, {});
        }
        void Stop()
        {
            {
                const lock_guard lock(m_Lock);
                m_Stop = true, m_Queue.clear();
                if (m_Running)
                    *m_Running = true;
            }
            m_Wake.notify_all();
            if (m_Thread.joinable())
                m_Thread.join();
            m_Done.clear();
        }

      private:
        void Loop()
        {
            unique_lock lock(m_Lock);
            for (;;)
            {
                m_Wake.wait(lock, [this] { return m_Stop || !m_Queue.empty(); });
                if (m_Stop)
                    return;
                Job job = std::move(m_Queue.front());
                m_Queue.pop_front();
                m_Running = job.Cancel;
                lock.unlock();
                Finished done{job.Owner, job.Ticket, {}};
                try
                {
                    done.Output = Prepare(job);
                }
                catch (const std::exception& e) // メモリ不足など。シーンには前の形を残す
                {
                    done.Output.Error = std::string("評価を完了できませんでした: ") + e.what();
                }
                lock.lock();
                m_Running.reset();
                m_Done.push_back(std::move(done));
            }
        }
        std::thread m_Thread;
        std::mutex m_Lock;
        std::condition_variable m_Wake;
        std::deque<Job> m_Queue;
        std::vector<Finished> m_Done;
        std::shared_ptr<std::atomic<bool>> m_Running;
        bool m_Stop = false;
    };

    // ---------------------------------------------------------------- メインスレッド側の状態
    struct Asset
    {
        GeometryGraphRuntime::DocumentPtr File, Live;
        filesystem::file_time_type Time{};
        std::string Error;
        uint64_t Revision = 0; // File / Live が変わるたびに増える
        double CheckedAt = -1;
    };
    struct Part
    {
        uint64_t Hash = 0;
        std::vector<EntityRef> Entities; // 描画するエンティティ。UseSet なら運び手だけ
        ProceduralInstances::SetPtr Set;
    };
    struct Owner
    {
        EntityRef Ref;
        uint64_t Signature = 0; // 設定とグラフの版から作った値。変わったら評価し直す
        uint64_t Ticket = 0;
        bool InFlight = false, TimeDependent = false, HasBounds = false;
        double Time = 0;
        std::shared_ptr<Evaluator> Eval = std::make_shared<Evaluator>();
        std::shared_ptr<std::atomic<bool>> Cancel;
        std::vector<Part> Parts;
        Bounds Box;
        GeometryPtr Input; // オブジェクト自身の元の形状（Geometry Input ノード用）
        uint64_t InputRevision = 0;
        GeometryGraphRuntime::Status Info;
    };
    std::unordered_map<std::string, Asset> g_Assets;
    std::unordered_map<EntityID, Owner> g_Owners;
    std::unordered_map<EntityID, EntityID> g_Generated; // 生成物 → 元のオブジェクト
    std::unique_ptr<Worker> g_Worker;
    double g_Clock = 0;

    void DestroyEntities(std::vector<EntityRef>& entities)
    {
        for (const EntityRef& ref : entities)
        {
            g_Generated.erase(ref.Id);
            if (!Registry::IsCurrent(ref))
                continue;
            if (ComponentManager::HasComponent<MeshComponent>(ref.Id)) // 描画中のフレームが使い終わるまで頂点を残す
            {
                const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(ref.Id);
                ProceduralInstances::Retain(mesh.VertexBuffer);
            }
            World::DestroyEntity(Entity(ref.Id));
        }
        entities.clear();
    }
    void DestroyPart(Part& part)
    {
        ProceduralInstances::Remove(part.Set);
        part.Set.reset();
        DestroyEntities(part.Entities);
    }

    Asset& FindAsset(const std::string& path)
    {
        Asset& asset = g_Assets[path];
        if (asset.CheckedAt >= 0 && g_Clock - asset.CheckedAt < 0.5) // ファイルの更新を見るのは 0.5 秒ごと
            return asset;
        asset.CheckedAt = g_Clock;
        std::error_code code;
        const auto time = filesystem::last_write_time(Utf8Path(path), code);
        if (code)
        {
            if (!asset.File && asset.Error.empty())
                asset.Error = "ファイルがありません: " + path, ++asset.Revision;
            return asset;
        }
        if (asset.File && time == asset.Time)
            return asset;
        asset.Time = time;
        std::ifstream in(Utf8Path(path), std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        auto document = std::make_shared<Document>();
        std::string error;
        if (Document::FromJson(text.str(), *document, error))
        {
            document->Sanitize();
            asset.File = std::move(document), asset.Error.clear();
        }
        else
            asset.Error = std::move(error);
        ++asset.Revision;
        return asset;
    }

    void ApplyMaterial(EntityID entity, const std::string& name, bool castShadow = true)
    {
        auto& material = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        material = MaterialComponent{};
        material.TextureID = TextureManager::GetDefaultTextureIndex(), material.UseTexture = false;
        material.ShadowMode = castShadow ? MaterialShadowMode::Auto : MaterialShadowMode::None;
        const BuiltinMaterial* builtin = FindBuiltinMaterial(name);
        if (!builtin && !name.empty())
        {
            std::string error;
            const auto handle = MaterialManager::Registry().Register(Utf8Path(name), AssetType::Material, error);
            if (handle)
            {
                // Assign は描画できるエンティティにしか使えないが、インスタンスの運び手はメッシュを持たない
                material.MaterialSlots = {handle};
                MaterialManager::NotifyAssignmentsChanged();
                GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
                return;
            }
            WriteGraphicsLog("Geometry graph: material not found: %s (%s)\n", name.c_str(), error.c_str());
        }
        if (!builtin)
            builtin = &BuiltinMaterials().front();
        // アセットなしの不透明面は、頂点色に BaseColor を掛けて描かれる
        material.BaseColor = {builtin->Color.x, builtin->Color.y, builtin->Color.z, 1};
        material.Roughness = builtin->Roughness, material.Metallic = builtin->Metallic;
        material.EmissiveColor = {builtin->Emissive.x, builtin->Emissive.y, builtin->Emissive.z}, material.EmissiveIntensity = builtin->EmissiveIntensity;
        GpuSceneChanges::Notify(entity, GpuSceneDirtyFlags::Material);
    }

    // 生成物のエンティティを 1 つ作る。シーンの保存・選択・履歴の対象にはならない（TerrainChunkComponent の扱いと同じ）
    EntityRef CreatePartEntity(EntityID owner, const Matrix& local, bool mesh)
    {
        auto entity = World::CreateEntity();
        if (!entity.IsValid())
            return {};
        entity.Add<TransformComponent>().Add<MaterialComponent>().Add<TerrainChunkComponent>();
        if (mesh)
            entity.Add<MeshComponent>();
        auto& transform = entity.Get<TransformComponent>();
        const XMFLOAT4X4 m = ToXm(local);
        const auto& parent = ComponentManager::GetComponentUnchecked<TransformComponent>(owner);
        if (!TransformMath::SetWorld(transform, XMLoadFloat4x4(&m) * TransformMath::World(parent)))
        {
            World::DestroyEntity(entity);
            return {};
        }
        SceneHierarchy::SetParent(entity.GetID(), owner);
        g_Generated[entity.GetID()] = owner;
        return Registry::GetEntityRef(entity.GetID());
    }

    bool CreateVertexBuffer(ProceduralInstanceSet& set, const std::vector<Vertex>& vertices)
    {
        const UINT64 bytes = vertices.size() * sizeof(Vertex);
        if (bytes == 0 || bytes > UINT_MAX)
            return false;
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        void* mapped = nullptr;
        const CD3DX12_RANGE noRead(0, 0);
        if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                                        nullptr, IID_PPV_ARGS(&set.VertexBuffer))) ||
            FAILED(set.VertexBuffer->Map(0, &noRead, &mapped)))
            return false;
        memcpy(mapped, vertices.data(), bytes);
        set.VertexBuffer->Unmap(0, nullptr);
        set.VertexBuffer->SetName(L"Geometry Graph Instance Mesh");
        set.VertexBufferView = {set.VertexBuffer->GetGPUVirtualAddress(), static_cast<UINT>(bytes), sizeof(Vertex)};
        set.VertexCount = static_cast<UINT>(vertices.size());
        return true;
    }

    // 新しい部品をすべて用意できてから古い部品を消す。途中で失敗したら、前の表示を残す
    void Publish(Owner& owner, Prepared& output)
    {
        const auto start = chrono::steady_clock::now();
        const EntityID id = owner.Ref.Id;
        const auto& settings = ComponentManager::GetComponentUnchecked<GeometryGraphComponent>(id);
        std::vector<Part> previous = std::exchange(owner.Parts, {});
        std::vector<Part> created;
        std::string error;
        owner.Info = {};
        owner.Box = {};
        for (auto& p : output.Parts)
        {
            Part part;
            part.Hash = p.Hash;
            for (const auto& m : p.Transforms)
                for (int c = 0; c < 8; ++c)
                    owner.Box.Add(m.Point({c & 1 ? p.Box.Hi.x : p.Box.Lo.x, c & 2 ? p.Box.Hi.y : p.Box.Lo.y, c & 4 ? p.Box.Hi.z : p.Box.Lo.z}));
            const auto old = std::ranges::find_if(previous, [&](const Part& q) { return q.Hash == p.Hash && !q.Entities.empty(); });
            if (p.UseSet)
            {
                auto set = std::make_shared<ProceduralInstanceSet>();
                if (!p.Vertices.empty())
                {
                    if (!CreateVertexBuffer(*set, p.Vertices))
                        error = "GPU のメモリを確保できませんでした";
                }
                else if (old != previous.end() && old->Set) // 形は同じ。頂点を使い回す
                    set->VertexBuffer = old->Set->VertexBuffer, set->VertexBufferView = old->Set->VertexBufferView, set->VertexCount = old->Set->VertexCount;
                else
                    error = "形状の再利用に失敗しました";
                const EntityRef carrier = error.empty() ? CreatePartEntity(id, Matrix{}, false) : EntityRef{};
                if (error.empty() && carrier.Id == g_kINVALID_ENTITY)
                    error = "オブジェクト数の上限に達しています";
                if (!error.empty())
                    break;
                part.Entities.push_back(carrier);
                ApplyMaterial(carrier.Id, p.Material, settings.CastShadow);
                set->Carrier = carrier.Id, set->GeometryHash = p.Hash;
                const Float3 center = p.Box.Center(), size = p.Box.Size();
                set->BoundsCenter = {center.x, center.y, center.z}, set->BoundsExtents = {size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
                set->Transforms.resize(p.Transforms.size());
                memcpy(set->Transforms.data(), p.Transforms.data(), p.Transforms.size() * sizeof(Matrix));
                set->UpdateSetBounds();
                part.Set = std::move(set);
            }
            else
            {
                MeshComponent shared;
                if (p.Vertices.empty() && old != previous.end() && Registry::IsCurrent(old->Entities.front()))
                    shared = ComponentManager::GetComponentUnchecked<MeshComponent>(old->Entities.front().Id);
                for (const auto& m : p.Transforms)
                {
                    const EntityRef entity = CreatePartEntity(id, m, true);
                    if (entity.Id == g_kINVALID_ENTITY)
                    {
                        // 大きさ 0 のインスタンスは行列を分解できない。描く必要も無いので飛ばす
                        if (std::fabs(m.Determinant()) < 1e-12f)
                            continue;
                        error = "オブジェクト数の上限に達しています";
                        break;
                    }
                    part.Entities.push_back(entity);
                    ApplyMaterial(entity.Id, p.Material, settings.CastShadow);
                    // 影の範囲は AABB から決まる。無いと、大きさによらず半径 1.5 m として扱われる
                    ComponentManager::AddComponent(entity.Id, ComponentType::AABB);
                    auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity.Id);
                    const Float3 middle = p.Box.Center(), size = p.Box.Size();
                    bounds.Center = {middle.x, middle.y, middle.z}, bounds.Extents = {size.x * 0.5f, size.y * 0.5f, size.z * 0.5f};
                    if (!shared.VertexBuffer)
                    {
                        if (p.Vertices.empty() || !PrimitiveGeometry::UploadVertices(entity.Id, p.Vertices, std::move(p.Mesh)))
                        {
                            error = "GPU のメモリを確保できませんでした";
                            break;
                        }
                        shared = ComponentManager::GetComponentUnchecked<MeshComponent>(entity.Id);
                    }
                    else // 2 個目からは頂点・メッシュレット・BLAS を共有する
                    {
                        ComponentManager::GetComponentUnchecked<MeshComponent>(entity.Id) = shared;
                        GpuSceneChanges::Notify(entity.Id, GpuSceneDirtyFlags::Mesh | GpuSceneDirtyFlags::Bounds);
                    }
                }
                owner.Info.GpuBytes += shared.VertexBufferView.SizeInBytes;
            }
            if (!error.empty())
            {
                created.push_back(std::move(part));
                break;
            }
            owner.Info.Entities += part.Entities.size();
            created.push_back(std::move(part));
        }
        if (!error.empty())
        {
            for (auto& part : created)
                DestroyPart(part);
            owner.Parts = std::move(previous);
            owner.Info.Error = std::move(error);
            return;
        }
        for (auto& part : previous)
            DestroyPart(part);
        for (auto& part : created)
            if (part.Set)
                ProceduralInstances::Add(part.Set), owner.Info.GpuBytes += part.Set->VertexBufferView.SizeInBytes + part.Set->Transforms.size() * (144 + 64);
        owner.Parts = std::move(created);
        owner.HasBounds = owner.Box.Valid();
        auto& info = owner.Info;
        info.Triangles = output.Triangles, info.DrawnTriangles = output.DrawnTriangles, info.Instances = output.Instances, info.Parts = owner.Parts.size();
        info.EvaluateMs = output.Result ? output.Result->Milliseconds : 0, info.PrepareMs = output.PrepareMs;
        info.PublishMs = chrono::duration<double, milli>(chrono::steady_clock::now() - start).count();
        for (const auto& w : output.Warnings)
            info.Warning += (info.Warning.empty() ? "" : "\n") + w;
        if (output.Result && output.Result->HasError)
            for (const auto& [key, report] : output.Result->Reports)
                for (const auto& m : report.Messages)
                    if (m.What == Message::Level::Error && info.Error.empty())
                        info.Error = m.Text;
    }

    GeometrySet ToGeometry(const StaticMeshData& source)
    {
        std::vector<Float3> positions;
        std::vector<Float4> colors;
        positions.reserve(source.CpuVertices.size()), colors.reserve(source.CpuVertices.size());
        for (const auto& v : source.CpuVertices)
            positions.push_back({v.Position.x, v.Position.y, v.Position.z}), colors.push_back({v.Diffuse.x, v.Diffuse.y, v.Diffuse.z, 1});
        Mesh mesh = Mesh::FromTriangles(std::move(positions), std::vector<int32_t>(source.CpuIndices.begin(), source.CpuIndices.end()));
        mesh.Attributes.Set("color", Domain::Point, std::move(colors));
        GeometrySet geometry;
        geometry.Set(std::move(mesh));
        return geometry;
    }
    // オブジェクトがメッシュを持っていれば、グラフの入力として渡す
    uint64_t InputRevision(EntityID entity)
    {
        if (!ComponentManager::HasComponent<MeshComponent>(entity))
            return 0;
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        return mesh.NaniteMesh && !mesh.NaniteMesh->CpuVertices.empty() ? (mesh.GeometryHash ? mesh.GeometryHash : reinterpret_cast<uintptr_t>(mesh.NaniteMesh.get())) : 0;
    }

    void Submit(Owner& owner, const GeometryGraphComponent& component, const GeometryGraphRuntime::DocumentPtr& document,
                GeometryGraphRuntime::ResultPtr ready, bool viewer)
    {
        if (owner.Cancel && owner.InFlight)
            *owner.Cancel = true;
        Job job;
        job.Owner = owner.Ref, job.Ticket = ++owner.Ticket, job.Document = document, job.Ready = std::move(ready), job.Eval = owner.Eval, job.ShowViewer = viewer;
        job.Cancel = owner.Cancel = std::make_shared<std::atomic<bool>>(false);
        job.Settings.Time = owner.Time, job.Settings.Frame = static_cast<int>(owner.Time * job.Settings.FrameRate + 0.5);
        job.Settings.Parameters = GeometryGraphRuntime::ReadParameters(component);
        if (!job.Ready)
            GeometryGraphRuntime::PrepareSettings(job.Settings, *document);
        if (const uint64_t revision = InputRevision(owner.Ref.Id); revision != owner.InputRevision)
        {
            owner.InputRevision = revision;
            owner.Input = revision ? std::make_shared<const GeometrySet>(ToGeometry(*ComponentManager::GetComponentUnchecked<MeshComponent>(owner.Ref.Id).NaniteMesh)) : nullptr;
        }
        job.Settings.InputGeometry = owner.Input, job.Settings.InputGeometryRevision = owner.InputRevision;
        for (const auto& part : owner.Parts)
            job.Resident.insert(part.Hash);
        owner.InFlight = true;
        if (!g_Worker)
            g_Worker = std::make_unique<Worker>();
        g_Worker->Submit(std::move(job));
    }

    // シーンのオブジェクトの形を、評価スレッドから安全に読める形で写し取る
    class SceneSnapshot final : public SceneProvider
    {
      public:
        struct Object
        {
            std::shared_ptr<const StaticMeshData> Mesh; // 頂点は作成後に変わらないので、共有ポインターだけ持てばよい
            Matrix Transform;
            uint64_t Revision = 0;
        };
        std::unordered_map<std::string, Object> Objects;
        std::unordered_map<std::string, std::vector<std::string>> Collections;

        bool FindObject(const std::string& name, GeometrySet& geometry, Matrix& transform, uint64_t& revision) override
        {
            const auto it = Objects.find(name);
            if (it == Objects.end())
                return false;
            transform = it->second.Transform, revision = it->second.Revision;
            if (it->second.Mesh)
                geometry = ToGeometry(*it->second.Mesh);
            return true;
        }
        std::vector<std::string> CollectionMembers(const std::string& collection) override
        {
            const auto it = Collections.find(collection);
            return it != Collections.end() ? it->second : std::vector<std::string>{};
        }
        void Capture(EntityID entity, const std::string& name)
        {
            if (!SceneHierarchy::HasTransform(entity))
                return;
            Object o;
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            XMFLOAT4X4 world;
            XMStoreFloat4x4(&world, TransformMath::World(transform));
            memcpy(&o.Transform, &world, sizeof(world));
            Hasher hash;
            hash.Bytes(&world, sizeof(world));
            if (ComponentManager::HasComponent<MeshComponent>(entity))
            {
                const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
                if (mesh.NaniteMesh && !mesh.NaniteMesh->CpuVertices.empty())
                    o.Mesh = mesh.NaniteMesh;
                hash.Add(mesh.GeometryHash);
            }
            o.Revision = hash.Value;
            Objects[name] = std::move(o);
        }
    };

    uint64_t Signature(const GeometryGraphComponent& c, uint64_t revision)
    {
        Hasher h;
        h.Add(c.AssetPath).Add(revision).Add(static_cast<uint64_t>(c.CastShadow));
        for (const auto& p : c.Parameters)
            h.Add(p.Id).Add(p.Text).Bytes(p.Number.data(), sizeof(p.Number));
        return h.Value;
    }
    bool DependsOnTime(const Document& document)
    {
        for (const auto& g : document.Graphs)
            for (const auto& n : g.Nodes)
                if (n.Type == "scene_time" || n.Type == "simulation_output")
                    return true;
        return false;
    }
    void ReleaseOwner(Owner& owner)
    {
        if (owner.Cancel)
            *owner.Cancel = true;
        for (auto& part : owner.Parts)
            DestroyPart(part);
        owner.Parts.clear();
        owner.HasBounds = false;
    }
}

void GeometryGraphRuntime::Update(float deltaTime)
{
    g_Clock += deltaTime;
    ProceduralInstances::Collect();
    GeometryGpuDevice::InitializeIfRequested();

    for (auto it = g_Owners.begin(); it != g_Owners.end();) // オブジェクトかコンポーネントが消えたら、生成物も消す
    {
        const bool alive = Registry::IsCurrent(it->second.Ref) && ComponentManager::HasComponent<GeometryGraphComponent>(it->first);
        if (!alive)
            ReleaseOwner(it->second), it = g_Owners.erase(it);
        else
            ++it;
    }
    if (g_Worker)
        for (auto& done : g_Worker->Take())
        {
            const auto it = g_Owners.find(done.Owner.Id);
            if (it == g_Owners.end() || it->second.Ticket != done.Ticket)
                continue; // 古い依頼
            Owner& owner = it->second;
            owner.InFlight = false;
            if (!done.Output.Error.empty())
                owner.Info.Error = std::move(done.Output.Error);
            else if (Registry::IsCurrent(owner.Ref) && !owner.Cancel->load())
                Publish(owner, done.Output);
        }

    // 生成物を作ると一覧が変わるので、写しを使う
    const std::vector<EntityID> entities = ComponentManager::GetDenseEntities<GeometryGraphComponent>();
    for (const EntityID entity : entities)
    {
        if (!Registry::IsAlive(entity) || !SceneHierarchy::HasTransform(entity) || g_Generated.contains(entity))
            continue;
        const auto& component = ComponentManager::GetComponentUnchecked<GeometryGraphComponent>(entity);
        Owner& owner = g_Owners[entity];
        if (owner.Ref.Id == g_kINVALID_ENTITY)
            owner.Ref = Registry::GetEntityRef(entity);
        if (!component.Enabled || component.AssetPath.empty())
        {
            if (!owner.Parts.empty() || owner.InFlight)
                ReleaseOwner(owner), ++owner.Ticket, owner.InFlight = false;
            owner.Signature = 0, owner.Info = {};
            continue;
        }
        const Asset& asset = FindAsset(component.AssetPath);
        const DocumentPtr& document = asset.Live ? asset.Live : asset.File;
        if (!document)
        {
            owner.Info.Error = asset.Error;
            continue;
        }
        const uint64_t signature = Hasher{}.Add(Signature(component, asset.Revision)).Add(InputRevision(entity)).Value;
        // 計算中は取り消さずに待つ。取り消し続けると、値をドラッグしている間に一度も結果が出ない
        const bool changed = signature != owner.Signature && !owner.InFlight;
        if (changed)
            owner.Signature = signature, owner.TimeDependent = DependsOnTime(*document);
        const bool animate = component.Animate && owner.TimeDependent;
        if (animate)
            owner.Time += static_cast<double>(deltaTime) * component.TimeScale;
        if (changed || (animate && !owner.InFlight))
            Submit(owner, component, document, nullptr, false);
    }
}

void GeometryGraphRuntime::Shutdown(bool fullEngineShutdown)
{
    if (g_Worker)
        g_Worker->Stop();
    g_Worker.reset();
    for (auto& [id, owner] : g_Owners)
        ReleaseOwner(owner);
    g_Owners.clear();
    g_Generated.clear();
    if (fullEngineShutdown)
    {
        GeometryGpuDevice::Shutdown();
        g_Assets.clear();
        ProceduralInstances::Shutdown();
    }
}

GeometryGraphRuntime::Status GeometryGraphRuntime::GetStatus(EntityID entity)
{
    const auto it = g_Owners.find(entity);
    if (it == g_Owners.end())
        return {};
    Status status = it->second.Info;
    status.Evaluating = it->second.InFlight;
    return status;
}

std::vector<EntityID> GeometryGraphRuntime::Users(const std::string& path)
{
    std::vector<EntityID> users;
    for (const EntityID entity : ComponentManager::GetDenseEntities<GeometryGraphComponent>())
        if (ComponentManager::GetComponentUnchecked<GeometryGraphComponent>(entity).AssetPath == path)
            users.push_back(entity);
    return users;
}

bool GeometryGraphRuntime::IsGenerated(EntityID entity)
{
    return g_Generated.contains(entity);
}
void GeometryGraphRuntime::ReleaseId(EntityID generated)
{
    const auto found = g_Generated.find(generated);
    if (found == g_Generated.end())
        return;
    if (const auto owner = g_Owners.find(found->second); owner != g_Owners.end())
    {
        ReleaseOwner(owner->second);
        ++owner->second.Ticket, owner->second.InFlight = false, owner->second.Signature = 0; // 評価のキャッシュは残る
    }
}
EntityID GeometryGraphRuntime::OwnerOf(EntityID generated)
{
    const auto it = g_Generated.find(generated);
    return it != g_Generated.end() ? it->second : g_kINVALID_ENTITY;
}
bool GeometryGraphRuntime::GetLocalBounds(EntityID owner, XMFLOAT3& center, XMFLOAT3& extents)
{
    const auto it = g_Owners.find(owner);
    if (it == g_Owners.end() || !it->second.HasBounds)
        return false;
    const Float3 c = it->second.Box.Center(), s = it->second.Box.Size();
    center = {c.x, c.y, c.z}, extents = {s.x * 0.5f, s.y * 0.5f, s.z * 0.5f};
    return true;
}

GeometryGraphRuntime::DocumentPtr GeometryGraphRuntime::LoadDocument(const std::string& path, std::string& error)
{
    const Asset& asset = FindAsset(path);
    error = asset.Error;
    return asset.Live ? asset.Live : asset.File;
}

GeometryGraphRuntime::Parameters GeometryGraphRuntime::ReadParameters(const GeometryGraphComponent& component)
{
    Parameters out;
    for (const auto& p : component.Parameters)
        out[p.Id] = {{p.Number[0], p.Number[1], p.Number[2], p.Number[3]}, p.Text};
    return out;
}
void GeometryGraphRuntime::WriteParameters(GeometryGraphComponent& component, const Parameters& parameters)
{
    component.Parameters.clear();
    for (const auto& [id, v] : parameters)
        component.Parameters.push_back({id, {v.Number.x, v.Number.y, v.Number.z, v.Number.w}, v.Text});
}

void GeometryGraphRuntime::SetLiveDocument(const std::string& path, DocumentPtr document)
{
    if (path.empty())
        return;
    Asset& asset = FindAsset(path);
    if (asset.Live == document)
        return;
    asset.Live = std::move(document);
    ++asset.Revision;
}

void GeometryGraphRuntime::PublishLive(const std::string& path, const Parameters& parameters, const ResultPtr& result)
{
    if (path.empty() || !result)
        return;
    const Asset& asset = FindAsset(path);
    if (!asset.Live)
        return;
    const bool usesInput = std::ranges::any_of(asset.Live->Graphs, [](const Graph& g) {
        return std::ranges::any_of(g.Nodes, [](const NodeData& n) { return n.Type == "geometry_input"; });
    });
    for (const EntityID entity : Users(path))
    {
        const auto& component = ComponentManager::GetComponentUnchecked<GeometryGraphComponent>(entity);
        // 値か元の形状が違うオブジェクトは、次の Update で個別に評価する
        if (!component.Enabled || ReadParameters(component) != parameters || (usesInput && InputRevision(entity)))
            continue;
        Owner& owner = g_Owners[entity];
        owner.Ref = Registry::GetEntityRef(entity);
        owner.Signature = Hasher{}.Add(Signature(component, asset.Revision)).Add(InputRevision(entity)).Value, owner.TimeDependent = DependsOnTime(*asset.Live);
        Submit(owner, component, asset.Live, result, true);
    }
}

void GeometryGraphRuntime::PrepareSettings(EvalSettings& settings, const Document& document)
{
    std::set<std::string> objects, collections;
    const auto& library = NodeLibrary::Get();
    const auto add = [&](SocketType type, const SocketValue& value) {
        if (value.Text.empty())
            return;
        if (type == SocketType::Object)
            objects.insert(value.Text);
        else if (type == SocketType::Collection)
            collections.insert(value.Text);
    };
    for (const auto& g : document.Graphs)
    {
        for (const auto& i : g.Inputs)
            add(i.Type, i.Default);
        for (const auto& n : g.Nodes)
            if (const NodeDesc* desc = library.Find(n.Type))
                for (const auto& s : desc->Sockets.Inputs)
                    if (const auto it = n.Inputs.find(s.Id); it != n.Inputs.end())
                        add(s.Type, it->second);
    }
    for (const auto& i : document.Root().Inputs)
        if (const auto it = settings.Parameters.find(i.Id); it != settings.Parameters.end())
            add(i.Type, it->second);
    if (objects.empty() && collections.empty())
        return;
    auto scene = std::make_shared<SceneSnapshot>();
    for (const EntityID entity : ComponentManager::GetDenseEntities<NameComponent>())
    {
        const auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
        const bool member = collections.contains(name.EditorFolder);
        if (member)
            scene->Collections[name.EditorFolder].push_back(name.Name);
        if ((member || objects.contains(name.Name)) && !scene->Objects.contains(name.Name))
            scene->Capture(entity, name.Name);
    }
    settings.Scene = std::move(scene);
}

EntityID GeometryGraphRuntime::CreateObject(const std::string& path, const std::string& name)
{
    auto entity = World::CreateEntity();
    if (!entity.IsValid())
        return g_kINVALID_ENTITY;
    entity.Add<TransformComponent>().Add<NameComponent>().Add<GeometryGraphComponent>();
    entity.Get<NameComponent>().Name = name;
    World::RegisterName(entity.GetID(), name);
    entity.Get<GeometryGraphComponent>().AssetPath = path;
    return entity.GetID();
}

size_t GeometryGraphRuntime::Bake(const EvalResult& result, const std::string& name, EntityID origin, std::string& error)
{
    const RenderOutput render = BuildRenderOutput(result.Geometry);
    size_t count = 0;
    for (const auto& part : render.Parts)
        count += part.Vertices.empty() ? 0 : part.Transforms.size();
    if (count == 0)
        return error = "書き出す形状がありません", 0;
    if (count > kBakeEntityLimit)
        return error = "オブジェクトが多すぎます（" + std::to_string(count) + " 個。上限 " + std::to_string(kBakeEntityLimit) + "）。Realize Instances で 1 つのメッシュにまとめてください", 0;
    const XMMATRIX base = SceneHierarchy::HasTransform(origin) ? TransformMath::World(ComponentManager::GetComponentUnchecked<TransformComponent>(origin)) : XMMatrixIdentity();
    std::vector<EntityID> created;
    const auto fail = [&](const char* text) {
        for (const EntityID entity : created)
            World::DestroyEntity(Entity(entity));
        error = text;
        return size_t{0};
    };
    for (const auto& part : render.Parts)
    {
        std::vector<Vertex> vertices(part.Vertices.size());
        memcpy(vertices.data(), part.Vertices.data(), part.Vertices.size() * sizeof(Vertex));
        for (auto& v : vertices)
            v.Color.w = 1;
        for (const auto& m : part.Transforms)
        {
            if (vertices.empty())
                break;
            auto entity = World::CreateEntity();
            if (!entity.IsValid())
                return fail("オブジェクト数の上限に達しています");
            created.push_back(entity.GetID());
            entity.Add<TransformComponent>().Add<MeshComponent>().Add<MaterialComponent>().Add<NameComponent>();
            const std::string label = created.size() == 1 ? name : name + " " + std::to_string(created.size());
            entity.Get<NameComponent>().Name = label, entity.Get<NameComponent>().EditorFolder = count > 1 ? name : "";
            World::RegisterName(entity.GetID(), label);
            const XMFLOAT4X4 local = ToXm(m);
            ApplyMaterial(entity.GetID(), part.Material);
            // 同じ形は UploadVertices が共有する
            if (!TransformMath::SetWorld(entity.Get<TransformComponent>(), XMLoadFloat4x4(&local) * base) ||
                !PrimitiveGeometry::UploadVertices(entity.GetID(), vertices, true))
                return fail("メッシュを作成できませんでした");
        }
    }
    return created.size();
}

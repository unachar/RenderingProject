"""Replay production live-preview routing with real CPU workers and ECS/D3D doubles.

Run from any directory: python3 -B tools/test_planet_preview_modes.py
This checks application-side mode switches, latest-wins publication, and
ownership/fences. It is not a Windows build or D3D12 draw test.
"""

import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from test_planet_history_id_reuse import definition


ROOT = Path(__file__).resolve().parents[1]


DOUBLES = r"""#include "rendering/field/planetpatchpreview.h"
#include "rendering/field/planetpatchstream.h"
#include "rendering/field/planetpatchcohort.h"
#include "rendering/field/planetpreviewgeometry.h"
#include "rendering/field/planetpatchpublish.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace std;
using UINT64=std::uint64_t;
using EntityID=unsigned;
constexpr EntityID g_kINVALID_ENTITY=0;
template<class T> using ComPtr=std::shared_ptr<T>;
struct ID3D12Resource {};
struct Vec3f {float x=0,y=0,z=0;};
struct Vertex {
    Vec3f Pos,Normal;
    struct {float x,y;} Tex;
    struct {float x,y,z,w;} Color;
};
static_assert(sizeof(Vertex)==48);
struct StaticMeshData {bool lods=false;};
struct VGImportSettings {bool BackgroundBuild=true;};
struct TransformComponent {Vec3f Position{},WorldMatrix{};};
struct MeshComponent {ComPtr<ID3D12Resource> VertexBuffer;shared_ptr<StaticMeshData> NaniteMesh;};
enum class MaterialMode { Manual };
enum class ShaderClass { PBR };
using AssetHandle=std::uint64_t;
enum class MaterialSurface {Opaque,Masked,Transparent};
struct FakeRuntime {
    bool Missing=false;
    std::string Error;
    struct {MaterialSurface Surface=MaterialSurface::Opaque;bool DepthWrite=true;unsigned ToonShading=0;float Transmission=0;}
        BoundData;
};
struct MaterialComponent {MaterialMode ShaderClassMode{}; enum ShaderClass ShaderClass{};bool UseTexture=false;
    AssetHandle material=0;};
struct TerrainChunkComponent {};
struct CameraComponent {float Fov=1.0472f,NearClip=0.1f,OrthographicHeight=10;bool IsOrthographic=false;};
struct Slot {
    bool alive=false,terrain=false;
    std::uint64_t generation=0;
    TransformComponent tr;
    MeshComponent mesh;
    MaterialComponent mat;
    Vec3f firstWorldVertex;
};
static std::array<Slot,32> slots;
static CameraComponent fakeCamera;
static std::atomic<bool> blockAsteroid=false,workerEntered=false;
static unsigned uploads=0, failures=0;
static bool failUpload=false;
static UINT64 completed=0,pending=14;
static bool playing=false;
static unsigned checks=0;
static void Check(bool yes,int line)
{
    ++checks;
    if (!yes){blockAsteroid.store(false);std::fprintf(stderr,"mode routing: failed line %d\n",line);std::exit(1);}
}
#define CHECK(x) Check((x),__LINE__)

Vec3f XMMatrixTranslation(float x,float y,float z){return {x,y,z};}
void XMStoreFloat4x4(Vec3f* target,Vec3f value){*target=value;}
void WriteGraphicsLog(const char*,...){}
namespace Camera {EntityID GetEditorCameraEntity(){return 1;}}
namespace SceneHierarchy {bool HasTransform(EntityID id){return id<slots.size()&&slots[id].alive;}}
namespace ProjectManager {bool IsPlaying(){return playing;}}
struct GraphicsDevice {
    static UINT64 GetCompletedFence(){return completed;}
    static UINT64 GetPendingSubmissionFence(){return pending;}
    static unsigned GetSceneHeight(){return 1080;}
};
struct Registry {
    struct EntityRef {EntityID Id=0;std::uint64_t Generation=0;};
    static bool IsCurrent(EntityRef ref){
        return ref.Id<slots.size()&&slots[ref.Id].alive&&slots[ref.Id].generation==ref.Generation;}
    static EntityRef GetEntityRef(EntityID id){return {id,slots[id].generation};}
};
struct ComponentManager {
    template<class T> static bool HasComponent(EntityID id)
    {
        if constexpr (std::is_same_v<T,CameraComponent>) return id==1;
        else return id<slots.size()&&slots[id].alive;
    }
    template<class T> static T& GetComponentUnchecked(EntityID id)
    {
        if constexpr (std::is_same_v<T,TransformComponent>)return slots[id].tr;
        else if constexpr (std::is_same_v<T,MeshComponent>)return slots[id].mesh;
        else if constexpr (std::is_same_v<T,MaterialComponent>)return slots[id].mat;
        else return fakeCamera;
    }
};
struct Entity {
    explicit Entity(EntityID c):id(c){}
    EntityID id;
    EntityID GetID() const{return id;}
    bool IsValid()const{return id!=0;}
    template<class T> Entity& Add(){ if constexpr(std::is_same_v<T,TerrainChunkComponent>)slots[id].terrain=true;return *this;}
    template<class T> T& Get(){return ComponentManager::GetComponentUnchecked<T>(id);}
};
namespace World {
    Entity CreateEntity()
    {
        for(EntityID i=2;i<slots.size();++i)if(!slots[i].alive){
            slots[i].alive=true;++slots[i].generation;return Entity(i);}
        return Entity(0);
    }
    void DestroyEntity(Entity e)
    {
        auto& s=slots[e.id];
        CHECK(s.alive);
        const auto g=s.generation;
        s={};s.generation=g;
    }
}
struct PrimitiveGeometry {
    static shared_ptr<StaticMeshData> BuildStaticMeshData(const vector<Vertex>& v,bool lods,const VGImportSettings*)
    {
        if(v.empty())return {};
        if(!lods&&blockAsteroid.load())
        {
            workerEntered.store(true);
            while(blockAsteroid.load())this_thread::sleep_for(chrono::milliseconds(1));
        }
        return make_shared<StaticMeshData>(StaticMeshData{lods});
    }
    static bool UploadVertices(EntityID id,const vector<Vertex>& vertices,const shared_ptr<StaticMeshData>& mesh)
    {
        ++uploads;
        if(failUpload){++failures;return false;}
        slots[id].mesh={make_shared<ID3D12Resource>(),mesh};
        const auto p=slots[id].tr.WorldMatrix;
        const auto q=vertices.front().Pos;
        slots[id].firstWorldVertex={p.x+q.x,p.y+q.y,p.z+q.z};
        return true;
    }
};

static FakeRuntime previewMaterial;
static bool hasPreviewMaterial=true;
static unsigned materialAssignments=0;
struct MaterialManager
{
    static const FakeRuntime* FindRuntime(AssetHandle handle)
    {
        CHECK(handle==0xcba1f764e598720dULL);
        return hasPreviewMaterial ? &previewMaterial : nullptr;
    }
    static bool Assign(EntityID entity,size_t slot,AssetHandle handle)
    {
        CHECK(slot==0 && handle==0xcba1f764e598720dULL && slots[entity].terrain && slots[entity].mesh.VertexBuffer);
        slots[entity].mat.material=handle;
        ++materialAssignments;
        return true;
    }
};

class ProceduralScene {
public:
    enum class PlanetPreviewMode { Off, TerrainCap, AdaptiveAsteroid, PlanetSurfaceWindow };
    static void SetPlanetPreviewMode(PlanetPreviewMode);
    static PlanetPreviewMode GetPlanetPreviewMode();
    static void SetPlanetPreviewEnabled(bool);
    static bool StopPlanetPreviewForHistory();
    static bool IsPlanetPreviewEnabled();
    static const char* PlanetPreviewStatus();
};
"""


CASES = r"""
template<class Ready> static void TickUntil(Ready ready)
{
    for(unsigned i=0;i<18000;++i)
    {
        UpdateLivePlanet();
        if (ready())return;
        this_thread::sleep_for(chrono::milliseconds(1));
    }
    CHECK(false);
}
template<class Ready> static void WaitOnly(Ready ready)
{
    for(unsigned i=0;i<18000;++i)
    {
        if (ready())return;
        this_thread::sleep_for(chrono::milliseconds(1));
    }
    CHECK(false);
}

static void RuntimeSequence()
{
    slots[1].alive=true;
    slots[1].tr.Position={0,2.5f,0};
    using Mode=ProceduralScene::PlanetPreviewMode;
    CHECK(ProceduralScene::GetPlanetPreviewMode()==Mode::Off);
    ProceduralScene::SetPlanetPreviewEnabled(true);
    CHECK(ProceduralScene::GetPlanetPreviewMode()==Mode::TerrainCap);
    TickUntil([&]{return Registry::IsCurrent(g_LivePlanet.Visible);});
    const auto cap=g_LivePlanet.Visible;
    const auto firstUploads=uploads;
    CHECK(slots[cap.Id].tr.Position.y==0 && slots[cap.Id].mesh.NaniteMesh->lods && slots[cap.Id].terrain);
    weak_ptr<ID3D12Resource> old=slots[cap.Id].mesh.VertexBuffer;

    slots[1].tr.Position={3,2.5f,0};
    blockAsteroid.store(true); workerEntered.store(false);
    ProceduralScene::SetPlanetPreviewMode(Mode::AdaptiveAsteroid);
    UpdateLivePlanet();
    WaitOnly([&]{return workerEntered.load();});
    CHECK(Registry::IsCurrent(cap) && uploads==firstUploads);
    const auto oldToken=g_LivePlanet.InFlight;
    slots[1].tr.Position={0,2.5f,3};
    UpdateLivePlanet(); // New desired focus while the old mode's job cannot finish.
    const auto latestRevision=g_LivePlanet.Revision;
    CHECK(latestRevision>oldToken.revision && Registry::IsCurrent(cap));
    CHECK(std::get<PlanetFocus::Key>(*g_LivePlanet.Requested).sector==PlanetFocus::Sector::PositiveZ);
    blockAsteroid.store(false);
    TickUntil([&]{return uploads>firstUploads;});
    const auto adaptive=g_LivePlanet.Visible;
    CHECK(uploads==firstUploads+1 && !Registry::IsCurrent(cap));
    CHECK(g_LivePlanet.Coordinator.Displayed()->revision==latestRevision);
    CHECK(slots[adaptive.Id].tr.Position.y==2.5f && slots[adaptive.Id].tr.WorldMatrix.y==2.5f &&
          !slots[adaptive.Id].mesh.NaniteMesh->lods && slots[adaptive.Id].terrain);
    CHECK(!old.expired()); // Still owned until the fence passes.
    completed=pending;
    UpdateLivePlanet();
    CHECK(old.expired());

    slots[1].tr.Position={-3,2.5f,0};
    failUpload=true;
    TickUntil([&]{return failures==1;});
    failUpload=false;
    CHECK(Registry::IsCurrent(adaptive) && g_LivePlanet.Coordinator.Displayed()->revision==latestRevision);

    // Three slots are occupied. Do not stage over the reserved slot needed
    // when stopping. While the ready revision is blocked, replace it again.
    ++pending;
    for(unsigned i=0;i!=3;++i)g_LivePlanet.Retired[i].Fence=pending;
    slots[1].tr.Position={0,5.5f,0};
    const auto beforeRetirePressure=uploads;
    TickUntil([&]{return g_LivePlanet.Coordinator.Ready()!=nullptr;});
    CHECK(uploads==beforeRetirePressure && Registry::IsCurrent(adaptive));
    const auto blocked=g_LivePlanet.Coordinator.Ready()->token;
    slots[1].tr.Position={0,2.5f,-3};
    completed=pending;
    UpdateLivePlanet();
    CHECK(uploads==beforeRetirePressure);
    TickUntil([&]{return uploads>beforeRetirePressure;});
    CHECK(uploads==beforeRetirePressure+1 && g_LivePlanet.Coordinator.Displayed()->revision>blocked.revision);

    // Stopping cancels the owner but cannot release a physically running
    // future slot. A reused numeric ID must not be destroyed or overwritten.
    const auto shown=g_LivePlanet.Visible;
    const auto beforeStop=uploads;
    blockAsteroid.store(true);workerEntered.store(false);
    slots[1].tr.Position={-3,2.5f,0};
    UpdateLivePlanet();
    WaitOnly([&]{return workerEntered.load();});
    CHECK(ProceduralScene::StopPlanetPreviewForHistory());
    CHECK(!ProceduralScene::IsPlanetPreviewEnabled() && g_LivePlanet.Owner==0 &&
          !Registry::IsCurrent(shown) && g_LivePlanet.Worker.valid());
    const auto user=World::CreateEntity();
    const auto userRef=Registry::GetEntityRef(user.GetID());
    CHECK(user.GetID()==shown.Id && userRef.Generation!=shown.Generation && !slots[user.GetID()].terrain);
    blockAsteroid.store(false);
    TickUntil([&]{return !g_LivePlanet.Worker.valid();});
    CHECK(uploads==beforeStop && Registry::IsCurrent(userRef));
    playing=true;
    ProceduralScene::SetPlanetPreviewMode(Mode::AdaptiveAsteroid);
    UpdateLivePlanet();
    CHECK(ProceduralScene::GetPlanetPreviewMode()==Mode::Off && !g_LivePlanet.Worker.valid());
}

static void SurfaceWindowSequence()
{
    playing=false;
    using Mode=ProceduralScene::PlanetPreviewMode;
    using SurfaceKey=UnifiedField::PlanetPatchCohort::Key;
    CHECK(ProceduralScene::GetPlanetPreviewMode()==Mode::Off);
    slots[1].tr.Position={0,2.5f,0};
    ProceduralScene::SetPlanetPreviewMode(Mode::TerrainCap);
    TickUntil([&]{return Registry::IsCurrent(g_LivePlanet.Visible);});
    const auto old=g_LivePlanet.Visible;
    auto oldMesh=weak_ptr<ID3D12Resource>(slots[old.Id].mesh.VertexBuffer);
    const auto uploadsBefore=uploads;

    // Start on the -X side of the planet, then move to a distant +Z side
    // while the first snapshot cannot finish. Camera coordinates never move.
    constexpr float earthCentre=-6371000.0f/4096.0f;
    slots[1].tr.Position={-1560,earthCentre,0};
    ProceduralScene::SetPlanetPreviewMode(Mode::PlanetSurfaceWindow);
    CHECK(ProceduralScene::GetPlanetPreviewMode()==Mode::PlanetSurfaceWindow);
    ++pending;
    blockAsteroid.store(true); workerEntered.store(false);
    UpdateLivePlanet();
    WaitOnly([&]{return workerEntered.load();});
    CHECK(Registry::IsCurrent(old) && uploads==uploadsBefore);
    CHECK(g_LivePlanet.Worker.valid());
    CHECK(std::get<SurfaceKey>(*g_LivePlanet.Requested).centre.x<0);
    const auto blocked=g_LivePlanet.InFlight;
    slots[1].tr.Position={7,earthCentre,1940};
    UpdateLivePlanet();
    const auto wanted=g_LivePlanet.Revision;
    CHECK(wanted>blocked.revision && Registry::IsCurrent(old));
    const auto desiredFar=std::get<SurfaceKey>(*g_LivePlanet.Requested);
    CHECK(desiredFar.lod>0 && desiredFar.centre.z>0 && desiredFar.centre.x==0);
    blockAsteroid.store(false);
    TickUntil([&]{return uploads>uploadsBefore;});
    const auto far=g_LivePlanet.Visible;
    CHECK(uploads==uploadsBefore+1 && !Registry::IsCurrent(old));
    CHECK(g_LivePlanet.Coordinator.Displayed()->revision==wanted && slots[far.Id].terrain);
    CHECK(!slots[far.Id].mesh.NaniteMesh->lods); // Does not use a second mesh LOD.
    CHECK(materialAssignments==1 && slots[far.Id].mat.material==0xcba1f764e598720dULL);
    CHECK(slots[far.Id].tr.Position.z>1500 && slots[far.Id].tr.Position.z<1600);
    CHECK(slots[far.Id].tr.Position.x==0 && slots[far.Id].tr.Position.y==earthCentre);
    CHECK(slots[far.Id].tr.WorldMatrix.z==slots[far.Id].tr.Position.z);
    CHECK(slots[far.Id].firstWorldVertex.z>1500 && slots[far.Id].firstWorldVertex.z<1600);
    CHECK(slots[1].tr.Position.z==1940 && slots[1].tr.Position.y==earthCentre);
    CHECK(!oldMesh.expired());
    completed=pending;
    UpdateLivePlanet();
    CHECK(oldMesh.expired());

    // Descending toward the same planet locality selects the fine cohort.
    previewMaterial.BoundData.Surface=MaterialSurface::Transparent;
    slots[1].tr.Position={7,earthCentre,1558};
    UpdateLivePlanet();
    CHECK(Registry::IsCurrent(far) && uploads==uploadsBefore+1);
    CHECK(std::get<SurfaceKey>(*g_LivePlanet.Requested).lod==0);
    TickUntil([&]{return uploads>uploadsBefore+1;});
    CHECK(g_LivePlanet.Coordinator.Displayed()->revision>wanted);
    const auto near=g_LivePlanet.Visible;
    CHECK(!Registry::IsCurrent(far) && Registry::IsCurrent(near) && slots[near.Id].tr.Position.z>1500);
    CHECK(materialAssignments==1 && slots[near.Id].mat.material==0);
    previewMaterial.BoundData.Surface=MaterialSurface::Opaque;

    // Do not pretend perspective SSE works for the orthographic camera.
    fakeCamera.IsOrthographic=true;
    UpdateLivePlanet();
    CHECK(Registry::IsCurrent(near) && !g_LivePlanet.Worker.valid() && uploads==uploadsBefore+2);
    fakeCamera.IsOrthographic=false;
    const auto beforeFailure=failures;
    const auto visibleNearRevision=g_LivePlanet.Coordinator.Displayed()->revision;
    slots[1].tr.Position={-1575,earthCentre,0};
    failUpload=true;
    TickUntil([&]{return failures>beforeFailure;});
    failUpload=false;
    CHECK(Registry::IsCurrent(near) && g_LivePlanet.Coordinator.Displayed()->revision==visibleNearRevision);
    CHECK(!g_LivePlanet.Worker.valid() && !g_LivePlanet.Coordinator.Ready());

    slots[1].tr.Position.x=std::numeric_limits<float>::infinity();
    UpdateLivePlanet();
    CHECK(Registry::IsCurrent(near) && !g_LivePlanet.Worker.valid() && !g_LivePlanet.Requested);
    CHECK(ProceduralScene::StopPlanetPreviewForHistory());
    CHECK(!Registry::IsCurrent(near) && ProceduralScene::GetPlanetPreviewMode()==Mode::Off);
}

static void BudgetRetention()
{
    PlanetStream::Coordinator stream;
    const auto owner=stream.OpenOwner();
    auto initial=PlanetLive::Request({0,0});
    CHECK(stream.Submit(owner,1,initial)==PlanetStream::SubmitStatus::Queued);
    auto task=stream.TakeWork();
    CHECK(task.has_value());
    CHECK(stream.Finish(PlanetStream::Bake(std::move(*task),PlanetLive::Height))==PlanetStream::FinishStatus::Ready);
    CHECK(stream.Commit({owner,1}));
    PlanetStream::Request next;
    next.asteroid=PlanetStream::AsteroidRequest{{PlanetFocus::Range::Near,PlanetFocus::Sector::PositiveX},{}};
    next.asteroid->limits.extraction.maxTriangles=1;
    CHECK(stream.Submit(owner,2,next)==PlanetStream::SubmitStatus::Queued);
    auto asteroid=stream.TakeWork();
    CHECK(asteroid.has_value());
    auto failed=PlanetStream::Bake(std::move(*asteroid),PlanetLive::Height);
    CHECK(failed.Error()==UnifiedField::PlanetPatch::Status::LimitExceeded && !failed.Result());
    CHECK(stream.Finish(std::move(failed))==PlanetStream::FinishStatus::Failed);
    CHECK(stream.Displayed()->revision==1 && !stream.Ready());
    next.chunks=initial.chunks;
    CHECK(stream.Submit(owner,3,next)==PlanetStream::SubmitStatus::InvalidRequest);
    CHECK(!stream.TakeWork() && stream.Displayed()->revision==1);
}

int main()
{
    RuntimeSequence();
    SurfaceWindowSequence();
    BudgetRetention();
    std::printf("production UpdateLivePlanet + real CPU workers, mocked ECS/GPU: %u checks passed\n",checks);
}
"""


def main():
    cap = (ROOT / "source/rendering/field/planetpatchlive.h").read_text(encoding="utf-8-sig")
    scene = (ROOT / "source/procedural/proceduralscene.cpp").read_text(encoding="utf-8-sig")
    bridge = (ROOT / "source/rendering/field/fieldmeshbridge.h").read_text(encoding="utf-8-sig")
    # Compile the production vertex conversion against test-only Vertex and
    # ECS/D3D types. Do not copy the Upload path (that needs the actual engine).
    adapter = bridge[bridge.index("namespace FieldMeshBridge"):bridge.index("    // A fresh entity")] + "}"
    live = scene[scene.index("    namespace PlanetStream ="):scene.index("    float ChunkSize(")]
    setters = [definition(scene, signature) for signature in (
        "void ProceduralScene::SetPlanetPreviewMode(",
        "ProceduralScene::PlanetPreviewMode ProceduralScene::GetPlanetPreviewMode()",
        "void ProceduralScene::SetPlanetPreviewEnabled(",
        "bool ProceduralScene::StopPlanetPreviewForHistory()",
        "bool ProceduralScene::IsPlanetPreviewEnabled()",
        "const char* ProceduralScene::PlanetPreviewStatus()",
    )]
    with tempfile.TemporaryDirectory(prefix="planet-preview-modes-") as directory:
        src = Path(directory) / "preview.cpp"
        exe = Path(directory) / "preview"
        src.write_text("\n".join([DOUBLES, adapter, cap[cap.index("namespace UnifiedField::PlanetLiveDemo"):],
                                  live, *setters, CASES]), encoding="utf-8")
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run([*compiler, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-pthread", "-I", str(ROOT / "source"), str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()

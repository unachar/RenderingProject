// c++ -std=c++20 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_editor_bake.cpp -o /tmp/test_field_mesh_editor_bake
#include "rendering/field/fieldmesheditorbake.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace E=UnifiedField::FieldMeshEditorBake;
namespace B=UnifiedField::FieldMeshBake;
namespace A=UnifiedField::FieldMeshGpuAsync;
namespace S=UnifiedField::FieldMeshGpuStorage;
namespace FS=FieldSurface;
using Out=E::Outcome;
unsigned checks=0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)

struct Service
{
    struct Completion { A::Token token; };
    struct Task {
        A::Token id{};
        A::Token Id() const noexcept { return id; }
        Completion Run() && noexcept { return {id}; }
    };
    A::Notice next{};
    B::BakeRequest request;
    B::Result result;
    A::Submission stamp{};
    bool executed=false, submitted=false, loss=false, failPublish=false, gpuRecord=true;
    unsigned records=0, executes=0, signals=0, cancellations=0, consumes=0;
    A::Notice Next()const noexcept{return next;}
    A::RequestResult Queue(B::BakeRequest nextReq){
        request=std::move(nextReq);
        next={A::Action::StartSamples,{1,request.revision,A::Stage::Sample}};
        return A::RequestResult::Accepted;
    }
    std::optional<Task> TakeCpuWork(){
        if (next.action!=A::Action::StartSamples && next.action!=A::Action::CpuFallback) return {};
        next.action=A::Action::None; next.wait=A::Wait::Worker;
        return Task{next.token};
    }
    bool CompleteCpu(Completion done){
        if (!(next.token==done.token)) return false;
        next.wait=A::Wait::None;
        if (done.token.stage==A::Stage::Fallback) Ready(B::Source::Cpu);
        else { next.action=A::Action::RecordClassify; next.token.stage=A::Stage::Classify; }
        return true;
    }
    bool FailCpu(A::Token token){ if (!(next.token==token)) return false; next.action=A::Action::ReportFailure; return true; }
    bool Record(int list,int cache,A::Submission id){
        CHECK(list==11 && cache==23);++records;
        if (!gpuRecord) {next.action=A::Action::CpuFallback; next.token.stage=A::Stage::Fallback; return false;}
        stamp=id;
        next.action=A::Action::None; next.wait=A::Wait::ActualSubmit;
        return true;
    }
    bool Executed(A::Submission id){
        if (!(id==stamp) || executed) return false;
        ++executes;executed=true;return true;
    }
    bool Submitted(A::Submission id){
        if (!executed || !(id==stamp)) return false;
        ++signals; submitted=true; next.wait=A::Wait::Fence; return true;
    }
    bool Completed(std::uint64_t value,bool healthy){
        if (stamp.fence && loss && !healthy) {stamp={};next.wait=A::Wait::None;return true;}
        if (!submitted || !healthy || value<stamp.fence || !stamp.fence) return false;
        stamp={}; next.wait=A::Wait::None; Ready(B::Source::Gpu); return true;
    }
    bool Cancel(std::uint64_t rev){
        if (request.revision!=rev) return false;
        ++cancellations; next.action=A::Action::None; return true;
    }
    void Shutdown(){ next.action=A::Action::None; }
    bool RetireAfterConfirmedDrain(){ stamp={};next.wait=A::Wait::None;return true;}
    template<class Fn> A::PublishResult Publish(std::uint64_t rev,Fn fn){
        if ((next.action!=A::Action::PublishMesh && next.action!=A::Action::PublishEmpty) || result.revision!=rev)
            return A::PublishResult::Rejected;
        ++consumes;
        if (failPublish || !fn(result)) return A::PublishResult::Failed;
        next.action=A::Action::None; return A::PublishResult::Published;
    }
    bool AcknowledgeFailure(std::uint64_t rev){return rev==request.revision;}
    void Ready(B::Source via,bool empty=false){
        result={request.revision,{},via,empty};
        if (!empty)
        {
            result.mesh.vertices={{{1,2,3},{0,0,1}},{{2,2,3},{0,0,1}},{{1,3,3},{0,0,1}}};
            result.mesh.indices={0,1,2};
        }
        next.action=empty ? A::Action::PublishEmpty : A::Action::PublishMesh;
    }
};
struct Hooks
{
    std::uint64_t pending=234,completed=0;
    bool healthy=true;
    unsigned prepares=0;
    int List()const{return 11;}
    int Cache()const{return 23;}
    std::uint64_t Pending()const{return pending;}
    std::uint64_t Completed()const{return completed;}
    bool Healthy()const{return healthy;}
    void EnsureCache(){++prepares;}
    S::Limits Limits()const{return {16000000,0,0};}
};
using Host=E::Detail::Host<Service,Hooks>;
void PumpToRecord(Host& h, Service& s)
{
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (!s.records && std::chrono::steady_clock::now()<limit) {
        h.RecordBeforeEditorDraw();
        std::this_thread::yield();
    }
    CHECK(s.records==1);
}
void Native()
{
    Service s; Hooks env; Host h(s,env);
    std::uint64_t r=456;
    FieldRecipes::Recipe recipe; recipe.Resolution=32; recipe.Scale=2; recipe.YawDegrees=90;
    CHECK(h.Queue(recipe,r) && r==1);
    CHECK(s.request.grid.cellsX==32 && s.request.evaluator);
    const auto sample=std::make_shared<const FieldRecipes::Evaluator>(recipe);
    const FS::Vec3 p{0.2,0.1,0.3};
    CHECK((*s.request.evaluator)(p)==sample->LocalSample({p.x,p.y,p.z}).value);
    FS::Mesh mesh{{{{70,0,0},{0,0,1}}},{}};
    CHECK(h.Read(r,mesh)==Out::Pending && mesh.vertices[0].position.x==70);
    PumpToRecord(h,s);
    CHECK(env.prepares==1 && s.stamp.fence==env.pending);
    h.OnFrameSubmitted(env.pending);
    CHECK(!s.signals);
    h.OnFrameExecuted();
    CHECK(s.executes==1);
    h.OnFrameSubmitted(env.pending);
    CHECK(s.signals==1);
    env.completed=env.pending;
    h.RecordBeforeEditorDraw();
    CHECK(h.Read(2,mesh)==Out::Failed && mesh.vertices[0].position.x==70);
    CHECK(h.Read(r,mesh)==Out::GpuReady && mesh.indices.size()==3 && s.consumes==1);
    const auto rotated=sample->Rotate({1,2,3});
    auto v=mesh.vertices[0];
    CHECK(v.position.x==2*rotated.x && v.position.y==2*rotated.y && v.position.z==2*rotated.z);
    const auto normal=sample->Rotate({0,0,1});
    CHECK(v.normal.x==normal.x && v.normal.y==normal.y && v.normal.z==normal.z);
    CHECK(h.Read(r,mesh)==Out::Failed && mesh.vertices[0].position.x==2*rotated.x);
}
void EmptyAndCpu()
{
    Service s; Hooks env; Host h(s,env);
    FieldRecipes::Recipe r;
    std::uint64_t rev=0;
    CHECK(h.Queue(r,rev));
    FS::Mesh output{{{{99,0,0},{0,0,1}}},{}};
    s.Ready(B::Source::Gpu,true);
    CHECK(h.Read(rev,output)==Out::Empty && output.vertices.empty());
    CHECK(h.Queue(r,rev) && rev==2);
    s.gpuRecord=false;
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (s.Next().action!=A::Action::PublishMesh && std::chrono::steady_clock::now()<limit) {
        h.RecordBeforeEditorDraw();std::this_thread::yield();
    }
    CHECK(h.Read(rev,output)==Out::CpuReady && !output.indices.empty());
    CHECK(h.Queue(r,rev) && rev==3);
    r.Resolution=48;
    CHECK(!h.Queue(r,rev) && rev==3 && s.cancellations==1);
    r.Resolution=24;
    CHECK(h.Queue(r,rev) && rev==4);
    s.Ready(B::Source::Gpu);
    s.failPublish=true;
    FS::Mesh original{{{{17,3,2},{1,0,0}}},{}};
    CHECK(h.Read(rev,original)==Out::Failed && original.vertices[0].position.x==17);
}
void Quarantine()
{
    for (unsigned mode=0;mode<4;++mode)
    {
        Service s; Hooks env; Host h(s,env);
        std::uint64_t r=0; FieldRecipes::Recipe recipe;
        CHECK(h.Queue(recipe,r)); PumpToRecord(h,s);
        if (mode==0)
        {
            // Next list began after Close failed; do not bind that list to
            // the previous list's reused pointer and pending fence.
            h.RecordBeforeEditorDraw();
            h.OnFrameExecuted();
            h.OnFrameSubmitted(env.pending);
            CHECK(!s.executes && !s.signals);
        }
        else
        {
            h.OnFrameExecuted();
            CHECK(s.executes==1);
            if (mode==2) h.OnFrameSubmitted(env.pending+1);
            CHECK(!s.signals);
        }
        FS::Mesh mesh;
        if (mode==0 || mode==2) CHECK(h.Read(r,mesh)==Out::Failed);
        if (mode==3)
        {
            env.healthy=false;
            s.loss=true;
            CHECK(h.ShutdownAfterGraphicsDrain(false) && s.stamp.fence==0);
        }
        else
        {
            CHECK(!h.ShutdownAfterGraphicsDrain(false) && s.stamp.fence!=0);
            CHECK(h.ShutdownAfterGraphicsDrain(true) && s.stamp.fence==0);
        }
    }
}
int main(){
    Native(); EmptyAndCpu(); Quarantine();
    std::cout<<"Field Mesh Editor Bake host: PASS ("<<checks<<" checks)\n";
}

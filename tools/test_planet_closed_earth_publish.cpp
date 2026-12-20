// Standalone single direct-queue ownership model. No device or renderer emulation.
#include "../source/rendering/field/planetclosedearthpublish.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <set>
#include <utility>
namespace P=UnifiedField::PlanetClosedEarthPublish;
namespace N=UnifiedField::PlanetNestedEarth;
static int checks;
static void Check(bool b,int line){++checks;if(!b){std::fprintf(stderr,"closed publish line %d\n",line);std::abort();}}
#define CHECK(...) Check(bool(__VA_ARGS__),__LINE__)
struct Lease
{
    std::set<int>* alive;
    int id;std::size_t bytes;
    Lease(std::set<int>& a,int i,std::size_t b):alive(&a),id(i),bytes(b){CHECK(a.insert(i).second);}
    Lease(Lease&& other) noexcept:alive(std::exchange(other.alive,nullptr)),id(other.id),bytes(other.bytes){}
    ~Lease(){if(alive)CHECK(alive->erase(id)==1);}
    std::size_t Bytes() const noexcept {return bytes;}
};
int main()
{
    P::Owner<Lease> c,other;
    std::set<int> alive;int allocations=0;bool allocate=true;
    std::size_t actualBytes=500,expectedLimit=P::MaxResourceBytes;
    auto factory=[&](const N::Result& r,std::size_t limit)->std::optional<Lease>{
        CHECK(limit==expectedLimit);CHECK(!r.mesh.vertices.empty()&&r.faces[5].indexCount);
        if(!allocate)return {};
        return std::optional<Lease>(std::in_place,alive,++allocations,actualBytes);
    };
    N::Request q;q.coarseCells=8;q.levels=2;
    auto build=[&](auto &owner){auto job=owner.TakeWork(); CHECK(job);return std::move(*job).Run();};
    auto b=c.Request(q);CHECK(b.owner&&b.revision==1);auto completed=build(c);
    CHECK(!other.Finish(std::move(completed))); // Foreign coordinator cannot steal the genuine completed job.
    CHECK(c.Finish(std::move(completed)));CHECK(!c.Visible().owner);
    CHECK(!c.BeginUpload({0,1},factory));CHECK(!c.BeginUpload({1,0},factory));CHECK(alive.empty());
    allocate=false;CHECK(!c.BeginUpload({1,1},factory));allocate=true;
    actualBytes=P::MaxResourceBytes+1;CHECK(!c.BeginUpload({1,1},factory));CHECK(alive.empty());actualBytes=500;
    auto rec=c.BeginUpload({1,1},factory);CHECK(rec);auto resource=rec->lease->id;CHECK(alive.count(resource));
    CHECK(!other.Submitted(rec->ticket));CHECK(!c.DiscardNeverSubmitted({b,{2,1}}));
    CHECK(!c.Observe(1,false));CHECK(!c.Observe(1,true));CHECK(c.Observe(0,true));CHECK(!c.Visible().owner);
    CHECK(c.Submitted(rec->ticket));CHECK(!c.DiscardNeverSubmitted(rec->ticket));CHECK(!c.BeginDraw({2,2}));
    CHECK(!c.Observe(UINT64_MAX,true));CHECK(c.Observe(1,true));CHECK(c.Visible()==b);CHECK(c.Bytes()==500);
    CHECK(!c.BeginDraw({1,2}));auto draw=c.BeginDraw({2,2});CHECK(draw&&draw->lease->id==resource);
    CHECK(c.Submitted(draw->ticket));CHECK(c.Observe(1,true));
    CHECK(N::SnapFocus(q,.25,-.25,q.focus));CHECK(q.focus.u==8&&q.focus.v==-8);
    auto d=c.Request(q);auto second=build(c);CHECK(c.Finish(std::move(second)));
    expectedLimit=P::MaxResourceBytes-500;
    auto up2=c.BeginUpload({3,3},factory);CHECK(up2&&up2->lease->id!=resource);CHECK(c.Submitted(up2->ticket));
    auto oldDraw=c.BeginDraw({4,4});CHECK(oldDraw&&oldDraw->lease->id==resource);
    CHECK(c.Observe(3,true));CHECK(c.Visible()==b); // no exchange while an old draw list is still recording
    CHECK(c.Submitted(oldDraw->ticket));CHECK(c.Observe(3,true));CHECK(c.Visible()==d&&alive.size()==2);
    CHECK(c.Bytes()==1000);CHECK(!c.Observe(2,true));CHECK(alive.count(resource));
    auto third=c.Request(q);CHECK(third.revision==3);
    auto outdated=build(c);auto fourth=c.Request(q);CHECK(fourth.revision==4);
    CHECK(!c.TakeWork());CHECK(!c.Finish(std::move(outdated))&&!outdated.Id().owner);auto fresh=build(c);CHECK(c.Finish(std::move(fresh)));
    CHECK(!c.BeginUpload({5,5},factory));CHECK(c.Visible()==d); // both slots occupied by fence-pinned cohorts
    CHECK(c.Observe(4,true));CHECK(alive.size()==1&&!alive.count(resource));
    auto stale=c.BeginUpload({5,5},factory);CHECK(stale);const int staleId=stale->lease->id;
    q.limits.maxTriangles=0;auto bad=c.Request(q);CHECK(bad.revision==5);
    auto rejected=build(c);CHECK(!c.Finish(std::move(rejected)));
    CHECK(c.Submitted(stale->ticket));CHECK(c.Observe(4,true));CHECK(alive.count(staleId));
    CHECK(c.Observe(5,true));CHECK(!alive.count(staleId)&&c.Visible()==d);
    q.limits={};auto sixth=c.Request(q);auto v=build(c);CHECK(c.Finish(std::move(v)));
    auto unused=c.BeginUpload({6,6},factory);CHECK(unused);CHECK(c.DiscardNeverSubmitted(unused->ticket));
    CHECK(!c.Submitted(unused->ticket));CHECK(alive.size()==1&&c.Visible()==d);
    auto seventh=c.Request(q);auto v2=build(c);CHECK(c.Finish(std::move(v2)));
    auto partial=c.BeginUpload({7,6},factory);CHECK(partial&&partial->ticket.batch==seventh);
    CHECK(c.Submitted(partial->ticket,false));CHECK(c.Observe(5,true)&&alive.size()==2);
    CHECK(c.Observe(6,true)&&alive.size()==1&&c.Visible()==d);
    auto unsubmitted=c.BeginDraw({8,7});CHECK(unsubmitted);c.Stop();CHECK(!c.Request(q).owner);
    CHECK(!c.Drained()&&c.Observe(6,true)&&alive.size()==1);
    CHECK(c.DiscardNeverSubmitted(unsubmitted->ticket));CHECK(c.Observe(6,true)&&c.Drained()&&alive.empty());
    CHECK(sixth.revision==6);
    {
        P::Owner<Lease> late;
        auto gen=late.Request(q);auto worker=late.TakeWork();CHECK(worker&&worker->Id()==gen);
        late.Stop();CHECK(!late.Drained());CHECK(!late.WorkerStopped({gen.owner,gen.revision+1}));
        CHECK(late.WorkerStopped(gen)&&late.Drained());
    }
    {
        P::Owner<Lease> terminal;
        auto rev=terminal.Request(q);auto built=build(terminal);CHECK(terminal.Finish(std::move(built)));
        expectedLimit=P::MaxResourceBytes;actualBytes=P::MaxResourceBytes;
        auto candidate=terminal.BeginUpload({1,100},factory);CHECK(candidate&&candidate->ticket.batch==rev);
        CHECK(terminal.Bytes()==P::MaxResourceBytes);CHECK(terminal.Submitted(candidate->ticket));
        CHECK(!terminal.Observe(UINT64_MAX,true));CHECK(!terminal.Observe(100,false));CHECK(alive.size()==1);
        terminal.Stop();CHECK(!terminal.Drained()&&terminal.Observe(99,true)&&alive.size()==1);
        terminal.ConfirmDeviceLost();CHECK(terminal.Drained()&&alive.empty()&&!terminal.Request(q).owner);
    }
    {
        // Real CPU Earth bakes at distinct within-face camera positions, staged
        // through two mock upload leases. A superseded CPU job cannot replace
        // either one, even when the replacement exceeds its geometry budget.
        P::Owner<Lease> moving;
        using Key=N::VertexKey;
        std::array<std::vector<Key>,2> seen;
        int uploaded=0;
        auto capture=[&](const N::Result& result,std::size_t)->std::optional<Lease>{
            auto& keys=seen[uploaded++];keys=result.vertexKeys;
            std::sort(keys.begin(),keys.end());
            CHECK(keys.size()==result.mesh.vertices.size()&&keys.end()==std::adjacent_find(keys.begin(),keys.end()));
            return std::optional<Lease>(std::in_place,alive,++allocations,1024);
        };
        for(int layer=0;layer<2;++layer)
        {
            q.focus={layer?8:-8,layer?-4:4};auto id=moving.Request(q);
            auto gen=build(moving);CHECK(moving.Finish(std::move(gen)));
            auto lease=moving.BeginUpload({unsigned(layer+1),unsigned(layer+1)},capture);CHECK(lease);
            CHECK(moving.Visible()!=id);CHECK(moving.Submitted(lease->ticket));
            CHECK(moving.Observe(layer+1,true)&&moving.Visible()==id&&alive.size()==1);
        }
        CHECK(seen[0]!=seen[1]);
        auto old=moving.Visible();q.focus={1,1};
        auto invalid=moving.Request(q);auto failed=build(moving);
        CHECK(failed.Id()==invalid&&failed.Status()==N::Status::InvalidInput&&!moving.Finish(std::move(failed)));
        CHECK(!moving.BeginUpload({3,3},capture)&&moving.Visible()==old&&uploaded==2);
        moving.Stop();CHECK(moving.Observe(2,true)&&moving.Drained()&&alive.empty());
    }
    std::printf("PASS %d closed Earth publication/ownership checks\n",checks);
}

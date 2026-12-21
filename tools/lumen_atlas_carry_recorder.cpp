// Compiled by test_lumen_atlas_carry.py with the unmodified production C++ command bodies.
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>
#include "lumenscheduler.h"

using UINT = unsigned;
enum { D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST };
struct Resource
{
    int state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    std::vector<uint64_t> data;
    Resource* Get() { return this; }
    Resource* Get() const { return const_cast<Resource*>(this); }
};
struct D3D12_RESOURCE_BARRIER
{
    Resource* res;
    int before, after;
    static D3D12_RESOURCE_BARRIER UAV(Resource* a) {return {a,0,0};}
    static D3D12_RESOURCE_BARRIER Transition(Resource* a,int before,int after) {return {a,before,after};}
};
using CD3DX12_RESOURCE_BARRIER = D3D12_RESOURCE_BARRIER;
struct D3D12_BOX {UINT left,top,front,right,bottom,back;};
struct CD3DX12_TEXTURE_COPY_LOCATION
{
    Resource* res;
    explicit CD3DX12_TEXTURE_COPY_LOCATION(Resource* res, UINT mip):res(res){assert(mip==0);}
};
struct ID3D12GraphicsCommandList
{
    UINT copies=0, slots=0, transitions=0, uavs=0;
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b)
    {
        for (UINT i=0;i<n;++i) {
            auto& x=b[i];assert(x.res->state==x.before);x.res->state=x.after;
            if(x.before!=x.after)++transitions;else ++uavs;
        }
    }
    void Copy(Resource* dst,Resource* src,UINT first,UINT end)
    {
        assert(src!=dst && src->state==1 && dst->state==2 && first<end && end<=256);
        const auto stride=src->data.size()/256;
        std::copy(src->data.begin()+stride*first,src->data.begin()+stride*end,dst->data.begin()+stride*first);
        ++copies;slots+=end-first;
    }
    void CopyResource(Resource* dst,Resource* src){Copy(dst,src,0,256);}
    void CopyTextureRegion(const CD3DX12_TEXTURE_COPY_LOCATION* dst,UINT x,UINT y,UINT z,
                           const CD3DX12_TEXTURE_COPY_LOCATION* src,const D3D12_BOX* b)
    {
        assert(!x&&!z&&y==b->top && b->left==0&&b->right==96&&b->top%16==0&&b->bottom%16==0&&!b->front&&b->back==1);
        Copy(dst->res,src->res,b->top/16,b->bottom/16);
    }
};
struct LumenSurfaceCache
{
    static constexpr UINT Capacity=256,CardSize=16,AtlasWidth=96;
    std::array<Resource,8> m_Atlases;
    struct {struct {UINT y=0,z=0;}Counts;}m_Constants;
    struct {std::vector<Lumen::Work> Captures,Updates;}m_Schedule;
    std::vector<UINT> m_DirtySlots;
    UINT m_Read=0;
    bool m_Clear=true,m_FullCopy=true;
    UINT samples;
    std::vector<bool> valid;
    explicit LumenSurfaceCache(UINT samples) : samples(samples), valid(256*samples,false)
    {
        for(UINT j=4;j<8;++j)m_Atlases[j].data.assign(256*samples,0);
    }
    void ClearBarrier(ID3D12GraphicsCommandList*)const;
    void CaptureBarrier(ID3D12GraphicsCommandList*)const;
    void BeginLighting(ID3D12GraphicsCommandList*);
    void OldBegin(ID3D12GraphicsCommandList*);
    void EndLighting(ID3D12GraphicsCommandList*);
    void OracleCarry(ID3D12GraphicsCommandList* cmd)
    {
        if(!m_Constants.Counts.z)return;
        if(m_Clear){m_FullCopy=false;m_DirtySlots.clear();}
        if(!m_FullCopy&&m_DirtySlots.empty())return;
        std::sort(m_DirtySlots.begin(),m_DirtySlots.end());
        for(auto base : {4u,6u}) {
            auto& src=m_Atlases[base+m_Read];auto& dst=m_Atlases[base+(1^m_Read)];
            auto trans=[&](int a,int b,int c,int d){D3D12_RESOURCE_BARRIER bs[]={{&src,a,b},{&dst,c,d}};cmd->ResourceBarrier(2,bs);};
            trans(0,1,0,2);
            if(m_FullCopy)cmd->CopyResource(&dst,&src);
            else for(size_t i=0;i<m_DirtySlots.size();){
                UINT first=m_DirtySlots[i++], last=first;
                while(i<m_DirtySlots.size()&&m_DirtySlots[i]<=last+1)last=m_DirtySlots[i++];
                cmd->Copy(&dst,&src,first,last+1);
            }
            trans(1,0,2,0);
        }
        m_FullCopy=false;
    }
    void Capture(const Lumen::Schedule& schedule,UINT frame, ID3D12GraphicsCommandList& list)
    {
        m_Schedule.Captures=schedule.Captures;m_Schedule.Updates=schedule.Updates;
        m_Constants.Counts={UINT(schedule.Captures.size()),UINT(schedule.Updates.size())};
        if(m_Clear){
            for(UINT j=4;j<8;++j) std::fill(m_Atlases[j].data.begin(),m_Atlases[j].data.end(),0);
            ClearBarrier(&list);
        }
        for(auto w:schedule.Captures)for(UINT x=0;x<samples;++x){
            UINT p=w.Slot*samples+x;
            valid[p]=((p*57u+frame*23u) % 7 < 4)&&((w.Instance+frame)%11!=0);
            for(UINT j=4;j<8;++j)m_Atlases[j].data[p]=0;
        }
        if(!schedule.Captures.empty())CaptureBarrier(&list);
    }
    void Update(UINT frame,ID3D12GraphicsCommandList& list)
    {
        for(auto w:m_Schedule.Updates)for(UINT x=0;x<samples;++x){
            UINT p=w.Slot*samples+x;
            if(!valid[p])continue;
            for(UINT j:{4u,6u}){
                auto& src=m_Atlases[j+m_Read].data;auto& dst=m_Atlases[j+(m_Read^1)].data;
                // Include an arbitrary different read-bank card, like a GI bounce.
                dst[p]=src[p]*1234567u+src[(p+3077)%src.size()]+(uint64_t(frame+1)<<32)+(p^j);
            }
        }
        EndLighting(&list);
    }
};
#include "methods.inc"

struct Stats {uint64_t frames=0,origSlots=0,newSlots=0,origRegions=0,newRegions=0,origTrans=0,newTrans=0,words=0;};
struct Compare
{
    LumenSurfaceCache a,b;
    Stats& stats;
    Compare(UINT samples,Stats& stats):a(samples),b(samples),stats(stats){}
    void step(const Lumen::Schedule& s,UINT index,bool clear=false,bool full=false)
    {
        ID3D12GraphicsCommandList old{},now{};
        if(clear)a.m_Clear=b.m_Clear=true;
        if(full)a.m_FullCopy=b.m_FullCopy=true;
        a.Capture(s,index,old);b.Capture(s,index,now);
        a.OldBegin(&old);b.BeginLighting(&now);
        // The current frame's old GI bank is visible throughout. Only the stale destination may differ until Update.
        for(auto base:{4u,6u})assert(a.m_Atlases[base+a.m_Read].data==b.m_Atlases[base+b.m_Read].data);
        assert(now.copies<=old.copies && now.slots<=old.slots && now.transitions<=old.transitions);
        if(old.transitions && !now.transitions)assert(now.uavs >= (s.Captures.empty()?4u:8u)); // per-resource ordering
        a.Update(index,old);b.Update(index,now);
        assert(a.m_Read==b.m_Read);
        for(UINT j=4;j<8;++j){
            assert(a.m_Atlases[j].data==b.m_Atlases[j].data);
            assert(!a.m_Atlases[j].state && !b.m_Atlases[j].state);
            stats.words+=b.m_Atlases[j].data.size();
        }
        ++stats.frames;stats.origSlots+=old.slots;stats.newSlots+=now.slots;
        stats.origRegions+=old.copies;stats.newRegions+=now.copies;
        stats.origTrans+=old.transitions;stats.newTrans+=now.transitions;
    }
};
int main()
{
    Stats st{};
    std::mt19937 rng(53249);
    // The actual 96 x 4096 working atlas (six 16x16 faces/slot), including the last texel/face/card.
    Compare full(1536,st);
    Lumen::Schedule workload;
    for(UINT f=0;f<48;++f){
        workload={};
        for(UINT slot=0;slot<256;++slot){
            if(!f || f%6==2 || (rng()%19==0 && f%6==1))workload.Captures.push_back({slot,slot});
            if(!f || (f%6!=4 && (f%6==1 ? rng()%7==0 : slot%4<3)))workload.Updates.push_back({slot,slot});
        }
        full.step(workload,f,f==12,f==38);
    }
    // Use the production scheduler for stable, small resident and oversubscribed/dynamic populations.
    for(UINT mode=0;mode<8;++mode){
        const auto start=st;
        Compare comp(9,st);Lumen::Scheduler scheduler(256);std::vector<Lumen::Input> inputs;
        Lumen::Schedule sched;
        UINT N=mode==0?6:mode==1?12:mode==2?23:mode==3?200:mode==4?256:400;
        for(UINT i=0;i<N;++i)inputs.push_back({i+1,1,float(i)});
        for(UINT f=0;f<300;++f){
            if(mode>=5)for(UINT k=0;k<40;++k){auto& in=inputs[rng()%N];++in.Revision;in.Distance=float(rng()%4096);}
            if(mode==7 && f%4==0)std::shuffle(inputs.begin(),inputs.end(),rng);
            scheduler.Prepare(inputs,mode==7?rng()%12:8,mode>=5?rng()%38:16,sched);
            comp.step(sched,f,mode==7&&f%29==4);
        }
        if(mode==0)assert(st.newSlots==start.newSlots && st.origSlots>start.origSlots);
        if(mode==1)assert(st.newSlots==start.newSlots && st.origSlots>start.origSlots);
        std::printf("schedule%u: atlas payload %llu -> %llu bytes\n",mode,
                (unsigned long long)((st.origSlots-start.origSlots)*12288u),(unsigned long long)((st.newSlots-start.newSlots)*12288u));
    }
    // Irregular sets. Updates never run against uninitialized cards in production; initialize all once.
    Compare random(7,st);
    for(UINT f=0;f<4096;++f){
        workload={};
        for(UINT slot=0;slot<256;++slot){
            if(!f || (rng()%29==0 && f%8!=3))workload.Captures.push_back({slot,slot});
            if(!f || (f%6!=4 && (rng()&31)<f%29))workload.Updates.push_back({slot,slot});
        }
        std::shuffle(workload.Updates.begin(),workload.Updates.end(),rng);
        random.step(workload,f,f%71==4,f%97==2);
    }
    std::printf("%llu frames, %llu atlas words after flips, copied %llu -> %llu bytes; copy commands %llu -> %llu; "
                "COPY transitions %llu -> %llu.\n",
                (unsigned long long)st.frames,(unsigned long long)st.words,(unsigned long long)(st.origSlots*12288),
                (unsigned long long)(st.newSlots*12288),(unsigned long long)st.origRegions,(unsigned long long)st.newRegions,
                (unsigned long long)st.origTrans,(unsigned long long)st.newTrans);
}

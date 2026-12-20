// Full GPULODSelectionCS dispatch test for test_lod_decision_demand.py.
#include "harness.inc"
using U4 = std::array<uint32_t,4>;
using F4 = std::array<float,4>;
struct Constants {
    float view[16]{}, proj[16]{}, prev[16]{};
    uint32_t slots, meshes, groups, levels, occlusion, enable, reset, force;
    float dbias, bias, size[2];
    uint32_t mips, debug, native, pad;
};
struct Instance {
    float transforms[32]{};
    uint32_t mesh{}, material{}, flags{}, entity{};
    F4 center{}, extents{}, localCenter{}, localExtents{}, distances{};
    uint32_t group{}, virtualAsset{}, pad[2]{};
    F4 emission{}, science{};
};
struct Level {uint32_t mesh; float threshold, hysteresis; uint32_t pad;};
static_assert(sizeof(Instance)==272 && sizeof(Constants)==256 && sizeof(Level)==16);
using Counts = std::array<uint64_t,4>;
int main() {
    constexpr uint32_t cap=576, active=513, ng=16, nl=ng*8, nm=nl+1, invalid=~0u;
    Harness h; h.Init();
    Buffer cb, ins, geo, group, level, result, history, stats, demand;
    h.Alloc(cb,sizeof(Constants)); h.Bind(0,cb);
    h.Alloc(ins,cap*sizeof(Instance)); h.Bind(1,ins);
    h.Bind(2,ins); // unused t1
    h.Alloc(geo,nm*sizeof(U4)); h.Bind(3,geo);
    h.Alloc(group,ng*sizeof(U4)); h.Bind(4,group);
    h.Alloc(level,nl*sizeof(Level)); h.Bind(5,level);
    h.Alloc(result,cap*sizeof(U4)); h.Bind(6,result);
    h.Alloc(history,cap*sizeof(U4)); h.Bind(7,history);
    h.Alloc(stats,80); h.Bind(8,stats);
    h.Alloc(demand,16); h.Bind(9,demand);
    const std::array<VkPipeline,4> pipe={
        h.Compile("before.spv","main"),h.Compile("after.spv","main"),
        h.Compile("before-plain.spv","main"),h.Compile("after-plain.spv","main")
    };
    uint32_t rng=0x985621;
    auto random=[&](){rng=rng*1664525u+1013904223u;return rng;};
    Counts old{},now{}; uint64_t words=0;
    bool exceeded=false, changed=false;
    uint64_t seen[8]={};
    for(uint32_t f=0;f<104;++f) {
        Constants c{};
        for(auto i:{0,5,10,15}) c.view[i]=1;
        // Reversed-Z perspective zclip=1, wclip=view-z.
        c.proj[0]=c.proj[5]=c.proj[11]=c.proj[14]=1;
        c.slots=(f<4?active:std::array<uint32_t,8>{0,1,63,64,65,177,400,513}[f%8]);
        c.meshes=nm; c.groups=ng; c.levels=nl; c.enable=1; c.force=invalid;
        c.bias=f<4?0.f:float(int(f%7)-3)*.5f;
        if(f==1 || (f>3 && f%5==3)) c.force=std::array<uint32_t,4>{0,3,7,200}[f%4];
        if(f>3) {
            c.native=f%2;
            if(f%17==0)c.enable=0;
            if(f%9==0)c.levels-=7;
            if(f%13==0)c.groups-=5;
            if(f%19==0)c.meshes-=2;
            if(f%11==0)c.view[14]=-30;
        }
        *cb.As<Constants>()=c;
        for(uint32_t j=0;j<ng;++j) {
            U4 g={j*8u,f==2?1u:8u,0,0};
            if(f>=4) {
                g[1]=(3u*j+f)%12u; // zero, one, all levels and clamped >8.
                if(j==ng-2)g[0]=nl-2;
                if(j==ng-1)g[0]=invalid;
            }
            group.As<U4>()[j]=g;
        }
        for(uint32_t j=0;j<nl;++j) {
            Level l{j+1, .5f/std::pow(2.f,float(j%8)), (f<4?.1f:float(j%4)*.1f), 0};
            if(f>=4 && (j+f)%11==0)l.mesh=invalid;
            if(f>=4 && (j+f)%13==0)l.mesh=nm;
            level.As<Level>()[j]=l;
        }
        for(uint32_t j=0;j<nm;++j) {
            U4 g={j,101+7*j,11,j+1};
            if(j>0 && f>=4 && (j+f)%9==0)g[1]=0;
            if(j>0 && f>=4 && (j+f)%7==0)g[3]=0;
            geo.As<U4>()[j]=g;
        }
        std::vector<U4> res(cap),hist(cap);
        for(uint32_t i=0;i<cap;++i) {
            Instance x{};
            x.center={.1f,-.3f, 2.f+float((i*541)%4100), 0};
            x.extents={0,0,1,0};
            x.distances={10,30,0,0};x.group=i%ng;
            uint32_t state=1,prev=i%8;
            if(f==3)prev=invalid; // exclusively cold history
            if(f>=4) {
                x.group=(random()>>16)%(ng+2);
                x.flags=((random()>>16)%4==0)?16:0;
                if((i+f)%19==0)x.center[2]=.1f; // crosses near plane
                if((i+f)%23==0)x.center[2]=-5; // behind camera
                if((i+f)%11==0)x.extents[0]=0.321345f;
                if((i+f)%29==0)x.extents[2]=0; // degenerate bounds
                if((i+f)%41==0)x.extents[1]=std::numeric_limits<float>::infinity(); // fallback
                if((i+f)%47==0)x.center[0]=std::numeric_limits<float>::quiet_NaN();
                if((i+f)%7==0)x.center[2]=1+std::ldexp(2.f,int(i%8)); // threshold equality
                if((i+f)%17==0)x.center[2]=std::nextafter(x.center[2],10.f);
                state=(i%6<2)?(i%5):1;
                prev=(random()>>16)%11;
                if(i%7==0)prev=invalid;
            }
            ins.As<Instance>()[i]=x;
            res[i]={i,0,0xaeaeaeaeu,state}; hist[i]={prev,random(),random(),random()};
        }
        std::vector<U4> expectedResult,expectedHistory;
        std::array<uint32_t,20> expectedStats{};
        U4 a{},b{};
        for(uint32_t version=0;version<pipe.size();++version) {
            std::memcpy(result.data,res.data(),result.size);
            std::memcpy(history.data,hist.data(),history.size);
            h.Fill(demand,0);
            for(uint32_t j=0;j<20;j++)stats.As<uint32_t>()[j]=0xffff0000u+j;
            h.Dispatch({{pipe[version],cap/64}});
            if(version==0) {
                expectedResult.assign(result.As<U4>(),result.As<U4>()+cap);
                expectedHistory.assign(history.As<U4>(),history.As<U4>()+cap);
                std::memcpy(expectedStats.data(),stats.data,stats.size);
                a=*demand.As<U4>();
            } else {
                Require(!std::memcmp(expectedResult.data(),result.data,result.size),"selected result changed");
                Require(!std::memcmp(expectedHistory.data(),history.data,history.size),"history changed");
                Require(!std::memcmp(expectedStats.data(),stats.data,stats.size),"statistics changed");
                if(version==1)b=*demand.As<U4>();
                else Require(*demand.As<U4>()==U4{},"work probe leaked into production");
            }
        }
        words+=2*cap*4+20;
        std::array<uint32_t,20> oracle{};
        for(uint32_t j=0;j<20;j++)oracle[j]=0xffff0000u+j;
        for(uint32_t i=0;i<cap;i++) {
            auto r=expectedResult[i],z=expectedHistory[i];
            if(i>=c.slots || res[i][3]!=1) {
                Require(r==res[i] && z==hist[i],"inactive/guard touched");
                continue;
            }
            Require(r[0]==res[i][0] && r[3]==1u && r[1]<c.meshes && r[2]<8,"invalid result");
            Require(z==U4{r[2],hist[i][1],hist[i][2],hist[i][3]},"history collateral");
            const uint32_t count=geo.As<U4>()[r[1]][1];
            ++oracle[5];oracle[6]+=count/3;oracle[7]+=count;++oracle[8+r[2]];++seen[r[2]];
        }
        Require(oracle==expectedStats,"inconsistent grouped statistics");
        for(unsigned j=0;j<4;++j){old[j]+=a[j];now[j]+=b[j];exceeded|=b[j]>a[j];}
        if(f<4) {
            std::printf("%s projection/cold/history/hysteresis: %u/%u/%u/%u -> %u/%u/%u/%u\n",
                std::array<const char*,4>{"warm","forced","one-level","cold"}[f],
                a[0],a[1],a[2],a[3],b[0],b[1],b[2],b[3]);
            if(f==0)changed=(a[1]>active && b[1]==0 && a[3]==b[3]);
            if(f==1 || f==2)changed&=(a[0]==active && b==U4{});
            if(f==3)changed&=(a==b && a[1]>active);
        }
    }
    Require(!exceeded,"increased decision work");
    for(auto n:seen)Require(n>0,"untested LOD output");
    std::printf("104 cases (plain and instrumented A/B), %llu output words per comparison; projection/cold/history/hysteresis "
                "%llu/%llu/%llu/%llu -> %llu/%llu/%llu/%llu\n",(unsigned long long)words,
                (unsigned long long)old[0],(unsigned long long)old[1],(unsigned long long)old[2],(unsigned long long)old[3],
                (unsigned long long)now[0],(unsigned long long)now[1],(unsigned long long)now[2],(unsigned long long)now[3]);
    std::fflush(stdout);
    Require(changed,"overwritten LOD decision work not removed");
}

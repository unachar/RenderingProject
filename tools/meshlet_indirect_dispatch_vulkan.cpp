#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U = uint32_t;
using U2 = std::array<U, 2>; using U4 = std::array<U, 4>; using F4 = std::array<float, 4>;
#include "image.inc"
struct Params { F4 vp[4], prev[4], camera; U4 sizes, flags; float bias, w, h; U mips; };
struct Instance { F4 world[4], prev[4]; U4 id; F4 other[8]; };
struct Bounds { F4 sphere, cone; };
static_assert(sizeof(Params)==192 && sizeof(Instance)==272 && sizeof(Bounds)==32);

int main() { try {
    Harness h; h.Init(); Require(h.HasWaveOperations(),"subgroups");
    const U maxActive=std::getenv("MESHLET_INDIRECT_LARGE")?2000000u:16384u;
    constexpr U guard=0xcdcdcdcdu, types=8;
    const size_t sizes[]={sizeof(Params),types*sizeof(Instance),types*sizeof(Bounds),types*sizeof(U4),types*3200,
                          (maxActive+16)*sizeof(U4),(maxActive+16)*sizeof(U2),64};
    Buffer b[8],args;for(U j=0;j<8;++j){h.Alloc(b[j],sizes[j]);h.Bind(j,b[j]);}
    h.Alloc(args,32);h.Bind(9,args);Pyramid hiz(h,64,64,5);
    const auto build=h.Compile("args.spv","main"), cull=h.Compile("cull.spv","main"), mesh=h.Compile("mesh.spv","main");
    for(U j=0;j<types;++j){
        Instance& v=b[1].As<Instance>()[j];for(U k=0;k<4;++k)v.world[k][k]=v.prev[k][k]=1.f;
        v.id={0,j,j==4?8u:0u,j};
        b[2].As<Bounds>()[j]={{j%4==1?5.f:j%4==3?.45f:-.45f,.1f,.45f,.02f},{0,0,j%4==2?1.f:-1.f,.2f}};
        b[3].As<U4>()[j]={j*63,j+1,j*126,j+5};
    }
    std::vector<U4> input(maxActive+16);uint64_t checked=0;U cases=0;
    for(U cap:{1u,63u,65u,2048u,16384u,131072u,262144u,2000000u,4000000u})
    for(U supplied:{0u,1u,7u,63u,64u,65u,2047u,maxActive,0xffffffffu}) {
        const U count=std::min(cap,supplied);
        if(count>maxActive || (count>16384 && cap!=maxActive))continue;
        for(U mode=0;mode<3;++mode) {
            if(count>16384 && mode==1)continue;
            Params p{};for(U k=0;k<4;++k)p.vp[k][k]=p.prev[k][k]=1;
            p.camera={0,0,-1,1};p.sizes={cap,types,types,types};p.flags={1,1,1,1};p.bias=.005f;p.w=p.h=64;p.mips=hiz.levels;
            *b[0].As<Params>()=p;const U len=count+16u;
            std::fill_n(input.begin(),len,U4{guard,guard,guard,guard});
            for(U i=0;i<count;++i){U j=(i*13u+(i>>3))%types;input[i]={j,j,(mode==2||(mode==1&&i%3==1))?2u:0u,i};}
            const bool makeMesh=(cases&1)!=0;
            auto submit=[&](bool indirect,bool finalMesh){
                if(indirect && finalMesh)h.Dispatch({{build,1},{cull,UINT32_MAX},{mesh,1}},args.handle);
                else if(indirect)h.Dispatch({{build,1},{cull,UINT32_MAX}},args.handle);
                else if(finalMesh)h.Dispatch({{cull,(cap+63u)/64u},{mesh,1}});
                else h.Dispatch({{cull,(cap+63u)/64u}});
            };
            struct Out {std::vector<U4> cand;std::vector<U2> visible;std::vector<U> stats, meshArgs;};
            auto capture=[&](bool indirect){
                std::copy_n(input.begin(),len,b[5].As<U4>());std::fill_n(b[6].As<U2>(),len,U2{guard,guard});
                h.Fill(b[7],0);b[7].As<U>()[0]=supplied;h.Fill(args,0xcd);submit(indirect,makeMesh);
                auto* c=b[5].As<U4>();auto* v=b[6].As<U2>();auto* s=b[7].As<U>();auto* a=args.As<U>();
                Require(s[0]==supplied&&s[1]<=count,"reservation/visible count");
                Require(std::equal(c+count,c+len,input.begin()+count),"candidate guard");
                Require(std::all_of(v+s[1],v+len,[=](U2 x){return x==U2{guard,guard};}),"visible guard");
                Require(a[3]==(indirect?(count+63u)/64u:guard)&&a[4]==(indirect?1u:guard)&&a[5]==a[4]
                    && a[6]==guard && a[7]==guard,"cull argument slot/guard");
                const U x=std::min(s[1],65535u),y=s[1]?(s[1]+x-1)/x:1;
                Require(a[0]==(makeMesh?x:guard)&&a[1]==(makeMesh?y:guard)&&a[2]==(makeMesh?1u:guard),"independent mesh args");
                Out out{{c,c+len},{v,v+s[1]},{s,s+16},{a,a+3}};
                std::sort(out.visible.begin(),out.visible.end());return out;
            };
            auto old=capture(false),now=capture(true);
            Require(old.cand==now.cand&&old.visible==now.visible&&old.stats==now.stats&&old.meshArgs==now.meshArgs,"differential");
            ++cases;checked+=len*4u+old.visible.size()*2u+19;
            if(std::getenv("MESHLET_INDIRECT_BENCH") && supplied!=UINT32_MAX && ((cap==131072||cap==262144||cap==2000000||cap==16384)
               && (supplied==0u||supplied==2047||supplied==maxActive)&&mode!=1)){
                std::array<std::vector<double>,2> us;
                // Same submission contains build, compute -> indirect barrier, and cull. No CPU readback between stages.
                const U reps=count>16384?11:25;
                for(U r=0;r<reps;++r)for(U k=0;k<2;++k){U i=k^(r&1u);h.Fill(b[7],0);b[7].As<U>()[0]=supplied;
                    auto t=std::chrono::steady_clock::now();submit(i!=0,false);
                    if(r>=3)us[i].push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count());}
                for(auto& v:us)std::sort(v.begin(),v.end());
                std::printf("capacity %u candidates %u skipped-mode %u: %.1f -> %.1f us\n",cap,count,mode,us[0][us[0].size()/2],us[1][us[1].size()/2]);
            }
        }
    }
    std::printf("%u indirect-vs-direct cases, %llu checked output words including candidates, visible, counters, mesh arguments.\n",cases,(unsigned long long)checked);
} catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what());return 1; } }

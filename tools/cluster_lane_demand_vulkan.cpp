#include "harness.inc"
#include <chrono>
#include <cstdlib>
#include <cstddef>
using U=uint32_t;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
struct Params {F4 vp[4],old[4],camera;U4 sizes,flags;float bias;float w,h;U mips;};
struct Instance {F4 world[4],prev[4]; U4 id;F4 other[8];};
struct Cluster {U4 range;F4 sphere,cone;};
static_assert(sizeof(Params)==192 && sizeof(Instance)==272 && sizeof(Cluster)==48);
constexpr U Guard=0xc5c5c5c5, N=1000,MaxChildren=256,MaxCand=N*128;
int main(){
  try{
  Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups");
  Buffer b[12];Input hiz;
  std::array<size_t,12> sizes{sizeof(Params),N*sizeof(Instance),N*16,4*16,4*129*sizeof(Cluster),4,N*24,3200*2,N*4,(MaxCand+16)*16,64,N*24};
  for(U i=0;i<12;++i){h.Alloc(b[i],sizes[i]);h.Bind(i,b[i]);}
  hiz.Init(h,12,64,64,true,[](U x,U y){return F4{(x/3+y/3)%3==0?.1f:.9f,0,0,0};});
  std::vector<VkPipeline> v{h.Compile("original.spv","main"),h.Compile("candidate.spv","main")};
  U cases=0;uint64_t totalRecords=0;
  for(U scen=0;scen<18;++scen)for(U cn:{1u,4u,12u,32u,65u,128u,256u}){
    Params p{};for(U k=0;k<4;++k) p.vp[k][k]=p.old[k][k]=1;
    p.camera={0,0,-1,1};p.sizes={MaxCand,N,4,2};p.flags={1,1,1,1};p.w=p.h=64;p.mips=1;
    bool multi=scen==2,mixed=scen==3||scen==6||scen==7,useNative=scen==4||scen==5||scen==9,fullNative=scen==9,small=scen>=8 && scen<=11 && !fullNative;
    U used=small?1:N;
    if(cn>32) used=std::min(used,(MaxCand/4)/cn);
    if(scen==12||scen==13) { used=std::min(used,128u); p.flags={0,0,0,0}; }
    if(scen==12) p.sizes[0]=(used/3)*cn;
    if(scen==13) used=0;
    if(scen>=14) used=std::min(N/2,MaxCand/(129*cn));
    if(scen==1||scen==5||scen==11) p.flags={0,0,0,0};
    if(scen==7||scen==10) p.flags={0,0,1,1};
    if(scen==8) p.sizes[0]=cn-1;
    auto* ranges=b[3].As<U4>();auto* clusters=b[4].As<Cluster>();
    for(U m=0;m<4;++m){
        U n=multi?4:mixed?m+1:1;
        if(scen>=14) { const U wide[]={64,65,128,129}; n=wide[scen-14]; }
        ranges[m]={m*129*MaxChildren,n*cn,129*m,n};
        for(U c=0;c<n;++c) clusters[129*m+c]={{m*129*MaxChildren+c*cn,cn,0,0},{c*.03f,m*.01f,.43f,.013f},{.0f,.0f,-1.f,c==2?1.f:.1f}};
    }
    std::memcpy(b[0].data,&p,sizeof(p));
    b[5].As<U>()[0]=used;
    for(U i=0;i<used;++i){
        auto& in=b[1].As<Instance>()[i];in={};
        for(U k=0;k<4;++k) in.world[k][k]=in.prev[k][k]=1.f;
        in.world[3][0]=scen==6?4.f:float(int(i%19)-9)*.14f;
        in.world[3][1]=float(int(i%17)-8)*.06f;in.prev[3]=in.world[3];
        if(i%11==3) in.prev[3][2]=-.3f;
        in.id={0,i%2,(i%13==3)?8u:0u,i};b[2].As<U4>()[i]={i,(scen==6 && i%7==0)?4u:i%4,0,0};
        for(U q=0;q<6;++q)b[6].As<U>()[6*i+q]=q==1?(i%5):i*6+q;
        b[8].As<U>()[i]=useNative&&(fullNative||i%2)?(i%9+1):0;
    }
    struct Out{std::vector<U4> cand;std::vector<U> cmd,stats;};
    auto capture=[&](unsigned prog){
        std::memset(b[10].data,0,64);std::fill_n(b[9].As<U4>(),MaxCand+16,U4{Guard,Guard,Guard,Guard});std::fill_n(b[11].As<U>(),6*N,Guard);
        h.Dispatch({{v[prog],std::max(1u,used)}});
        const U sz=b[10].As<U>()[0];Require(sz<=p.sizes[0],"reservation");
        auto* c=b[9].As<U4>();Require(std::all_of(c+sz,c+MaxCand+16,[](auto t){return t[0]==Guard&&t[1]==Guard&&t[2]==Guard&&t[3]==Guard;}),"tail");
        Out o{{c,c+sz},{b[11].As<U>(),b[11].As<U>()+6*used},{b[10].As<U>(),b[10].As<U>()+16}};
        // Reservation order between groups is not defined. Check the actual allocated
        // spans, ownership, reason ranges and fallback commands before canonicalizing.
        std::vector<bool> seen(used,false);
        U tested=0,passed=0,visibleMeshlets=0,culledMeshlets=0;
        for(U base=0;base<sz;) {
            U obj=c[base][0];
            Require(obj<used && !seen[obj],"each admitted object gets one span"); seen[obj]=true;
            U whichMesh=b[2].As<U4>()[obj][1]; Require(whichMesh<4 && !b[8].As<U>()[obj],"no invalid/native object reserved");
            auto range=ranges[whichMesh]; Require(base+range[1]<=sz,"complete object span");
            for(U j=0;j<range[3];++j) {
                U offset=range[2]+j;
                const auto r=clusters[offset].range;
                auto reason=c[base+(r[0]-range[0])][2]; Require(reason==0||reason==2,"reason");
                if(!p.flags[3]) Require(!reason,"disabled cluster culling");
                if(scen==6) Require(reason==2,"known outside-frustum");
                for(U k=0;k<r[1];++k) Require(c[base+r[0]+k-range[0]]==U4{obj,r[0]+k,reason,offset},"span ordering");
                ++tested; if(reason==0) {++passed;visibleMeshlets+=r[1];} else culledMeshlets+=r[1];
            }
            base+=range[1];
        }
        for(U i=0;i<used;++i) for(U k=0;k<6;++k) {
            auto want=b[6].As<U>()[i*6+k];
            if(k==1 && (seen[i] || b[8].As<U>()[i])) want=0;
            Require(o.cmd[i*6+k]==want,"all six indirect-command DWORDs");
        }
        Require(o.stats[2]==tested&&o.stats[3]==passed&&o.stats[10]==culledMeshlets&&o.stats[11]==visibleMeshlets,"independent statistics");
        std::sort(o.cand.begin(),o.cand.end());return o;
    };
    auto a=capture(0),z=capture(1);if(scen==12) {
        // Simultaneous capacity pressure: which groups win is unspecified even between two baseline runs.
        Require(a.stats==z.stats && z.stats[0]==p.sizes[0] && z.stats[9]==used-used/3,"capacity winners");
    } else Require(a.cand==z.cand&&a.cmd==z.cmd&&a.stats==z.stats,"candidate tuples, fallback or stats");++cases;totalRecords+=z.cand.size();
    if((std::getenv("CLUSTER_LANE_BENCH") || std::getenv("CLUSTER_NATIVE_BENCH")) && (scen<=5||scen==9||scen==15) && (cn==1||cn==32)){
      std::array<std::vector<double>,2> times;
      for(U rep=0;rep<15;++rep)for(U j=0;j<2;++j){
          auto ix=(rep+j)%2;std::memset(b[10].data,0,64);
          auto now=std::chrono::steady_clock::now();h.Dispatch({{v[ix],used}});
          double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-now).count();if(rep>=3)times[ix].push_back(us);
      }
      for(auto& t:times)std::sort(t.begin(),t.end());
      printf("scene%u n%u children%u old %.1f new %.1f ratio %.3f\n",scen,used,cn,times[0][6],times[1][6],times[1][6]/times[0][6]);
    }
  }
  printf("%u cases %llu candidate records matched; fallback/metrics matched\n",cases,(unsigned long long)totalRecords);
  }catch(const std::exception&e){fprintf(stderr,"%s\n",e.what());return 1;}
}

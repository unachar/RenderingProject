#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U2=std::array<U,2>;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
struct Params{F4 vp[4],prev[4],camera;U4 sizes,flags;float bias,w,h;U mips;};
struct Instance{F4 world[4],prev[4];U4 id;F4 other[8];};
struct Bounds{F4 sphere,cone;};
static_assert(sizeof(Params)==192 && sizeof(Instance)==272 && sizeof(Bounds)==32);
int main(){
 try {
  Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups"); Buffer b[8];
  constexpr U N=16384,T=16,G=0xcdcdcdcdu;
  const std::array<size_t,8> sizes{sizeof(Params),T*sizeof(Instance),N*sizeof(Bounds),N*sizeof(U4),T*3200,(N+16)*sizeof(U4),(N+16)*sizeof(U2),64};
  for(U i=0;i<8;++i){h.Alloc(b[i],sizes[i]);h.Bind(i,b[i]);h.Fill(b[i],0);}
  Pyramid hiz(h,64,64,5);
  std::vector<VkPipeline> vs;for(auto name:{"old","new"})
    vs.push_back(h.Compile((std::string(name)+".spv").c_str(),"main"));
  auto* it=b[1].As<Instance>();auto* bd=b[2].As<Bounds>();auto* records=b[3].As<U4>();
  std::array<Bounds,T> shape{};std::array<U4,T> sizesByShape{};
  for(U i=0;i<T;++i){
    auto& v=it[i];for(U j=0;j<4;++j)v.world[j][j]=v.prev[j][j]=1.f;
    v.id={0,i,0,i};shape[i]={{-.45f,.1f,.45f,.02f},{0,0,-1,.2f}};sizesByShape[i]={i*63,i+1,i*126,i+5};
    switch(i%4){ case 1:shape[i].sphere[0]=5.f;break;case 2:shape[i].cone={0,0,1,.2f};break;
                  case 3:shape[i].sphere[0]=.45f;break; }
    if(i==4){v.world[3][2]=v.prev[3][2]=.01f;v.id[2]=8u;}
    if(i==8){v.prev[3][2]=.1f;v.id[2]=64u;}
    if(i==12){b[4].As<U>()[i*800+10]=4u;v.world[0][1]=.03f;}
  }
  struct Snapshot{std::vector<U4> cand;std::vector<U2> visible;std::vector<U> stats;};
  U cases=0;uint64_t words=0;std::array<uint64_t,6> reasons{};
  for(U mode=0;mode<11;++mode)for(U n:{0u,1u,7u,8u,9u,31u,32u,33u,63u,64u,65u,2047u,N}){
    Params p{};for(U i=0;i<4;++i)p.prev[i][i]=p.vp[i][i]=1.f;
    p.camera={0,0,-1,1};p.sizes={N,N,T,T};
    if(mode==8)p.sizes[0]=n/2; // clamp a count from upstream
    p.flags=mode==7?U4{0,0,0,0}:U4{1,1,1,1};p.bias=.005f;p.w=p.h=64;p.mips=hiz.levels;
    if(mode==9){p.vp[3][3]=0;p.prev[3][3]=0;p.vp[2][3]=2;p.prev[2][3]=2;}
    *b[0].As<Params>()=p;
    std::vector<U4> initial(N+16,{G,G,G,G});
    for(U i=0;i<n;++i){
      U r=uint32_t(i*0x9e3779b9)^uint32_t(i<<13);r^=r>>17;U a=r%T;
      if(mode<4)a=(a&~3u)+mode;  // all visible, frustum, cone or occluded
      bool skip=mode==5 ? (r&8)!=0:mode==6 ? true:mode==8 ? (i/64)%4==0:mode==10 ? (i/64)%3==0:false;
      const U meshlet=mode==9?(i*701u+79u)%(N):i;
      bd[meshlet]=shape[a];records[meshlet]=sizesByShape[a];
      initial[i]={a,meshlet,skip?2u:0u,i}; // every candidate has a unique ID, including repeated instances
    }
    auto run=[&](U v){
      std::copy(initial.begin(),initial.end(),b[5].As<U4>());h.Fill(b[6],0xcd);h.Fill(b[7],0);
      b[7].As<U>()[0]=n;h.Dispatch({{vs[v],N/64}});
      auto* s=b[7].As<U>();auto* c=b[5].As<U4>();auto* vis=b[6].As<U2>();
      U count=std::min(n,p.sizes[0]);Require(s[0]==n&&s[1]<=count,"count");
      Snapshot z{{c,c+N+16},{vis,vis+N+16},{s,s+16}};
      std::vector<U2> oracle;U sc[16]{};sc[0]=n;
      for(U i=0;i<count;++i){
        const auto o=initial[i];const auto k=c[i];Require(k[0]==o[0]&&k[1]==o[1]&&k[3]==o[3]&&k[2]<=5&&k[2]>0,"candidate corruption");
        if(o[2]==2)Require(k[2]==2,"preserve cluster culls");else{
          Require(k[2]!=2,"invented cluster cull");
          if(mode<4)Require(k[2]==std::array<U,4>{1,3,4,5}[mode],"single-reason oracle");
          if(mode==7)Require(k[2]==1,"no cull disabled");
          if(k[2]==1){oracle.push_back({k[0],k[1]});++sc[1];sc[7]+=records[k[1]][1];sc[8]+=records[k[1]][3];}
          else ++sc[k[2]+1];
        }
        if(v==0)++reasons[k[2]];
      }
      Require(std::equal(c+count,c+N+16,initial.begin()+count),"candidate tail");
      Require(std::equal(s,s+16,sc),"statistics");
      Require(std::all_of(vis+s[1],vis+N+16,[&](U2 a){return a==U2{G,G};}),"visible tail");
      std::sort(oracle.begin(),oracle.end());std::sort(z.visible.begin(),z.visible.begin()+s[1]);
      Require(std::equal(oracle.begin(),oracle.end(),z.visible.begin()),"visible tuples");
      return z;
    };
    Snapshot ref=run(0);
    for(U i=1;i<vs.size();++i){auto a=run(i);Require(a.cand==ref.cand&&a.visible==ref.visible&&a.stats==ref.stats,"GPU differential");}
    ++cases;words+=(N+16)*6+16;
    if(std::getenv("MESHLET_PACK_BENCH")&&(n==2047||n==N)){
     // Repeated dispatches may reuse the candidate buffer: the only sticky flag is reason 2.
     // Every other reason is overwritten by both versions. Reset append counters before timing.
     std::vector<std::vector<double>> t(vs.size());const U iters=45;
     for(U k=0;k<iters;++k)for(U j=0;j<vs.size();++j){
       U v=(k+j)%vs.size();h.Fill(b[7],0);b[7].As<U>()[0]=n;
       auto a=std::chrono::steady_clock::now();h.Dispatch({{vs[v],N/64}});
       auto z=std::chrono::steady_clock::now();if(k>=5)t[v].push_back(std::chrono::duration<double,std::micro>(z-a).count());
     }
     for(auto& a:t)std::sort(a.begin(),a.end());
     std::printf("mode%02u count%05u old %.1f",mode,n,t[0][20]);for(U i=1;i<t.size();++i)std::printf(" %.1f/%.3f",t[i][20],t[i][20]/t[0][20]);std::printf("\n");std::fflush(stdout);
    }
  }
  std::printf("%u fixtures, %llu words, reason counts",cases,(unsigned long long)words);
  for(U i=1;i<6;++i){std::printf(" %llu",(unsigned long long)reasons[i]);}
  std::puts("");
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

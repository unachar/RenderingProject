// Driven by test_megalights_coarse_masks.py. Both cullers and their entire lighting grids
// run on the Vulkan device; comparisons normalize only global atomic allocation order.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
#include <random>
using U=uint32_t;using U2=std::array<U,2>;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "grid.inc"
struct Light {F4 p,d,color,extra,flags,ies;};
constexpr U guard=0xcdcdcdcdu;using Lists=std::vector<std::vector<U>>;
int main(){try{
 Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups");Buffer b[9];
 constexpr U maxObjs=4096u,maxFine=33*19*16,maxCoarse=9*5*4;
 // Keep render-path capacities bounded; compare extracted per-cell records, never global allocation order.
 constexpr U coarseSize=maxCoarse*maxObjs,fineSize=7*5*8*4096;
 const size_t sizes[]={304,(maxObjs+4)*sizeof(Light),33*19*8u,(maxCoarse+4)*8u,(coarseSize+4)*4u,(maxFine+4)*8u,(fineSize+4)*4u,16,512};
 for(U i=0;i<9;++i){h.Alloc(b[i],sizes[i]);h.Bind(i,b[i]);}
 VkPipeline v[]={h.Compile("old.spv","CoarseCull"),h.Compile("new.spv","CoarseCull")};auto fine=h.Compile("fine.spv","FineCull");
 std::mt19937 g(81331);auto rnd=[&](float a,float z){return a+(z-a)*float(g()%65537)/65536.f;};
 U cases=0;uint64_t records=0;
 for(U n:{0u,63u,128u,511u,512u,513u,1023u,1024u,2048u,2049u,4095u,4096u,4411u})for(U mode=0;mode<12;++mode){
  U gx=7,gy=5,slices=8;const bool overflow=mode>=6;
  const bool timed=std::getenv("MEGALIGHTS_COARSE_BENCH")&&(n==128||n==511||n==512||n==2048||n==4096)&&mode<=3;
  if(overflow&&mode<=8){gx=3;gy=2;slices=4;} // exactly one coarse workgroup: overflow winner is deterministic
  if(timed){gx=31;gy=17;slices=16;}
  const U cx=(gx+3)/4,cy=(gy+3)/4,cz=(slices+3)/4,nc=cx*cy*cz,nf=gx*gy*slices;
  Grid cb{};for(U i=0;i<4;++i)cb.worldToView[i][i]=cb.viewToWorld[i][i]=1;
  if(mode==3){cb.worldToView[0]={.8f,0,.6f,0};cb.worldToView[2]={-.6f,0,.8f,0};cb.worldToView[3]={4,2,-7,1};}
  cb.projection={1.4f,1.7f,0,0};cb.depth={.1f,-1,1,float(slices)/std::log(200.f/.1f)};cb.depth2={0,200,0,0};
  cb.grid={gx,gy,slices,1u|(mode==4?1u<<18:0u)};cb.screen={gx*16,gy*16,cx,cy};cb.counts={n,maxObjs,fineSize,overflow?(mode==6?0u:(mode==7?31u:mode==8?513u:mode==9?177u:mode==10?0u:619u)):coarseSize};
  *b[0].As<Grid>()=cb;
  for(U i=0;i<gx*gy;++i){U m=mode==4?(i%3==0?0u:0x52u):mode==5?0u:~0u;b[2].As<U2>()[i]={m,mode==1?0u:m&0xaau};}
  for(U i=0;i<maxObjs;++i){float z=std::exp(rnd(std::log(.11f),std::log(199.f)));
    auto& l=b[1].As<Light>()[i];l={};l.p={rnd(-1.5f,1.5f)*z,rnd(-1.5f,1.5f)*z,z,float(i%5+1)};
    float rad=(mode==0||mode==4)?rnd(.001f,.02f)*z:mode==1?rnd(.1f,.4f)*z:mode==2||(overflow&&mode!=9)?1e5f:(i%7==0?rnd(.05f,.4f)*z:0.f);l.d={0,0,1,rad};
  }
  bool full=(gx<10)&& !overflow;
  struct Snapshot {Lists coarse,fine;std::vector<U> counters,visible;std::vector<U2> coarseRanges;};
  auto run=[&](U prog){h.Fill(b[7],0);h.Fill(b[8],0);std::fill_n(b[3].As<U2>(),nc+4,U2{guard,guard});std::fill_n(b[5].As<U2>(),nf+4,U2{guard,guard});
    const U checkedCoarse=std::min(std::min(n,maxObjs)*nc,cb.counts[3]);std::fill_n(b[4].As<U>(),checkedCoarse+4,guard);
    h.Dispatch({{v[prog],cx}},cy,cz);
    Snapshot z;auto results=[&](U cells,U list,U nCells,U cap){Lists out(nCells);auto* a=b[cells].As<U2>();auto* ids=b[list].As<U>();std::vector<std::pair<U,U>> spans;
        for(U k=0;k<nCells;++k){auto [offset,sz]=a[k];if(!sz)continue;
          Require(offset<cap&&sz<=cap-offset,"bounds");out[k].assign(ids+offset,ids+offset+sz);spans.emplace_back(offset,offset+sz);
          for(U j=0;j<sz;j++)Require(ids[offset+j]<std::min(n,maxObjs)&&(j==0||ids[offset+j]>ids[offset+j-1]),"ordered unique IDs");
        }
        std::sort(spans.begin(),spans.end());U end=0;for(auto [s,e]:spans){Require(s==end,"contiguous reservations");end=e;}
        Require(std::all_of(a+nCells,a+nCells+4,[](U2 v){return v==U2{guard,guard};}),"cells overrun");return out;};
    z.coarse=results(3,4,nc,cb.counts[3]);z.coarseRanges.assign(b[3].As<U2>(),b[3].As<U2>()+nc);Require(std::all_of(b[4].As<U>()+checkedCoarse,b[4].As<U>()+checkedCoarse+4,[](U x){return x==guard;}),"coarse tail");
    if(full){h.Dispatch({{fine,cx}},cy,cz);z.fine=results(5,6,nf,cb.counts[2]);}
    auto* stats=b[7].As<U>();z.counters.assign(stats,stats+4);z.visible.assign(b[8].As<U>(),b[8].As<U>()+128);return z;};
  if(mode>=9){
    const U cap=cb.counts[3];cb.counts[3]=coarseSize;*b[0].As<Grid>()=cb;const auto reference=run(0);
    cb.counts[3]=cap;*b[0].As<Grid>()=cb;
    // The global allocator can choose any cell arrival order. Both old and new must retain
    // the same ascending prefix for that cell's actual reservation and report every overflow.
    for(U shader=0;shader<2;shader++){const auto x=run(shader);U trunc=0,stored=0;
      Require(x.counters[0]==reference.counters[0],"uncapped demand");
      for(U i=0;i<nc;i++){const auto& ids=reference.coarse[i];auto [off,k]=x.coarseRanges[i];
        U want=std::min<U>(U(ids.size()),off>=cap?0u:cap-off);trunc+=want<ids.size();stored+=k;
        Require(k==want&&std::equal(x.coarse[i].begin(),x.coarse[i].end(),ids.begin()),"multicell capacity prefix");
      }
      Require(stored==std::min(reference.counters[0],cap)&&trunc==x.counters[2],"multicell allocation/overflow");
    }++cases;records+=reference.counters[0];continue;
  }
  auto a=run(0),z=run(1);
  Require(a.coarse==z.coarse&&a.fine==z.fine&&a.counters==z.counters&&a.visible==z.visible,"coarse/fine/visibility/counter mismatch");
  if(mode==2||overflow)for(auto& l:z.coarse){U want=std::min(std::min(n,maxObjs),cb.counts[3]);Require(l.size()==want,"known all-hit size");for(U i=0;i<want;i++)Require(l[i]==i,"known all-hit original ID");}
  records+=z.counters[0]+z.counters[1];++cases;
  if(timed){std::array<std::vector<double>,2> us;
      for(U rep=0;rep<19;++rep)for(U j=0;j<2;++j){U k=(j+rep)%2;h.Fill(b[7],0);auto t=std::chrono::steady_clock::now();h.Dispatch({{v[k],cx}},cy,cz);
        if(rep>=4)us[k].push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count());}
      for(auto& u:us)std::sort(u.begin(),u.end());
      printf("lights%u coarseCells%u mode%u hits%u %.3f->%.3f ms ratio %.3f\n",n,nc,mode,z.counters[0],us[0][7],us[1][7],us[1][7]/us[0][7]);fflush(stdout);}
 }
 printf("%u cases %llu coarse/fine memberships plus light-visible words, counters and ordered capacity prefixes matched\n",cases,(unsigned long long)records);
 }catch(std::exception&e){fprintf(stderr,"%s\n",e.what());return 1;}}

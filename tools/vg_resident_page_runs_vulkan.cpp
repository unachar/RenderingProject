#include "harness.inc"
#include <chrono>
#include <cstdlib>
#include "cpu.inc"
using U=uint32_t;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
struct Params{F4 vp[4],prev[4],camera;U4 sizes,flags;float bias,w,h;U mips;float pixels,target;int force;U stateCap;U4 page,history;float hysteresis;U histOn,phase,ortho;};
struct Inst{F4 world[4],prev[4];U4 keys;F4 rest[5];U4 ids;F4 spare[2];};
struct Cluster{U4 ranges,detail;F4 bounds,cone;U4 misc;F4 apex;};
struct Group{U4 spans;F4 bounds;float minError,maxError;U page,flags;U4 level;};
static_assert(sizeof(Params)==256&&sizeof(Inst)==272&&sizeof(Cluster)==96&&sizeof(Group)==64);
static U noise(U x){x^=x>>16;x*=0x45d9f3bu;return x^(x>>16);}
static U pop(U x){return __builtin_popcount(x);}
struct Snap{std::vector<U> core,requests,rawRequests;std::vector<U4> visible;};
// Run the engine's CollectFeedback using the GPU-emitted payload, a fence/map shim,
// and the production ResidencyManager. RequestCapacity matches this fixture's allocation.
std::vector<U> cpuFeedback(U cap,U np,const U* msg,const U* usage){
 RequestCapacity=cap;State state{};current=&state;
 Require(state.Manager.AddPages(std::vector<uint8_t>(np),uint64_t(np)*65536u),"manager setup");
 for(U p=2;p<np;p+=13){state.Manager.Request(p,3);state.Manager.MarkPredicted(p,true);}
 auto& f=state.Frames[0];f.Fence=1;f.Serial=9;f.Pages=np;f.Words=(np+31)/32;
 f.storage.words.assign(msg,msg+4+cap);f.storage.words.insert(f.storage.words.end(),usage,usage+f.Words);
 f.Readback=&f.storage;f.ReadbackBytes=f.storage.words.size()*4;CollectFeedback();current=nullptr;
 std::vector<U> out{U(state.Stats.GpuRequests),U(state.Stats.RequestOverflow),U(state.Stats.CpuRequests),U(state.Stats.PrefetchRequests)};
 for(const auto& pg:state.Manager.Pages()){out.push_back(U(pg.State));out.push_back(U(pg.LastUsed));out.push_back(U(pg.Predicted));out.push_back(pg.Priority);}
 return out;
}
int main(){
 try{
  Harness h;h.Init();Require(h.HasWaveOperations(),"subgroups");Pyramid img(h,2,2,0);
  constexpr U R=48,B=2,K=32,O=16,C=R*(1+B+B*K),H=R*(1+B),S=C*O,NP=512,PS=NP/32,SENT=0xcecececeu;
  constexpr U4 sentinel{SENT,SENT,SENT,SENT};
  Buffer b[23];const size_t sizes[]={sizeof(Params),sizeof(Inst)*O,16*O,48,sizeof(Cluster)*C,sizeof(Group)*H,S*4,4*R,4,3200,16*NP,S*4,(S+8)*16,256,4*(O+4),S*4,4*(PS+4),4*(4+NP+4),4*(PS+4),O*H*4,O*32,768,O*64*16};
  for(U j=0;j<23;++j){h.Alloc(b[j],sizes[j]);h.Bind(j,b[j]);}
  std::vector<std::array<VkPipeline,2>> p(3);std::array<std::string,3> tag{"old","emit","new"};
  for(U v=0;v<3;++v)for(U n=0;n<2;++n)p[v][n]=h.Compile((tag[v]+(n?"Count":"")+".spv").c_str(),"Traverse");
  uint64_t works[3][3]{},visible=0,words=0,upgrade=0,overflow=0,predict=0;U fixtures=0;
  for(U q=0;q<9;++q)for(U policy=0;policy<11;++policy){
   // q0 packs siblings on the same page, q1 packs pairs, q2 alternates pages,
   // q3/q4 scatter, q5 includes repeated invalid ids, q6 single child, q7 wide nodes,
   // q8 touches the same pages from several objects. All cases keep the same hierarchy.
   U roots=q==6?1:q==7?R:q==8?24:15;
   U per=q==6?1:q==7?K:12;
   // Concurrent prefetch cases stay within the global forecast quota: a true
   // overflow intentionally admits a scheduling-dependent subset even on old/old.
   // Policy 9 separately exercises forecast saturation with one workgroup.
   if(policy==8){roots=std::min(roots,2u);per=std::min(per,4u);}
   U groups=roots*3,clusters=groups+roots*2*per;
   U objects=policy==4||policy==5||policy==9||q==6?1:policy==8?2:q==8?O:8;U pageBase=3;
   U np=policy==6?43:NP;
   Params par{};for(U i=0;i<4;++i)par.vp[i][i]=par.prev[i][i]=1.f;
   par.camera={0,0,0,9.95f};par.flags={U(policy==7),0,0,1};par.sizes={S,O,1,1};par.stateCap=S;
   par.w=par.h=2;par.mips=2;par.pixels=128;par.target=1;par.force=policy<5||policy==6||policy==7?0:policy==5?2:policy==10?0:-1;
   par.page={np,policy==3?0u:policy==4||policy==10?1u:NP,0x3ff7fdffu,U(policy==8||policy==9)};par.history={O,O*H,0,0};
   if(policy==7){par.sizes[0]=1;}
   par.histOn=policy>=8;par.hysteresis=.125f;par.ortho=policy>=8?0:1;
   *b[0].As<Params>()=par;*b[8].As<U>()=objects;
   U* as=b[3].As<U>();as[0]=0;as[1]=clusters;as[2]=0;as[3]=groups;as[4]=0;as[5]=roots;as[6]=pageBase;as[7]=NP-pageBase;as[8]=0;as[9]=3|(2<<8);as[10]=0;as[11]=S;
   for(U o=0;o<objects;++o){Inst a{};for(U i=0;i<4;++i)a.world[i][i]=a.prev[i][i]=1.f;
    if(policy>=8 && o%3==1)a.world[3][2]=a.prev[3][2]=-7;
    a.keys={0,0,4,o};a.ids={0,0,0,0};b[1].As<Inst>()[o]=a;b[2].As<U4>()[o]={o,0,0,0};
    b[20].As<U4>()[2*o]={0,0,0,o*H};b[20].As<U4>()[2*o+1]={groups,11,0,0};}
   U cursor=0;
   auto fillGroup=[&](U i,U lv,U parent,U first,U children){
    Group g{};g.spans[0]=cursor;g.spans[1]=children;for(U c=0;c<children;++c)b[6].As<U>()[cursor++]=first+c;
    g.spans[2]=cursor++;g.spans[3]=1;b[6].As<U>()[g.spans[2]]=parent;g.level[0]=lv;
    g.bounds={0,0,policy==7?.5f:10.f,.01f};g.maxError=lv?.2f:.04f;b[5].As<Group>()[i]=g;};
   for(U i=0;i<roots;++i){b[7].As<U>()[i]=i;fillGroup(i,1,i,roots+2*i,2);}
   for(U i=0;i<2*roots;++i)fillGroup(i+roots,0,i+roots,groups+i*per,per);
   for(U i=0;i<clusters;++i){
    auto& c=b[4].As<Cluster>()[i];c={};c.ranges[3]=1+(i*3)%124;
    c.detail[0]=i<roots?2:i<groups?1:0;c.detail[1]=i<roots?0xffffffffu:i<groups?(i-roots)/2:roots+(i-groups)/per;
    c.bounds={policy==7&&(i%4==0)?3.f:0.f,0,policy==7?.5f:10.f,.01f};c.cone={0,0,0,1};
    U pg=i<roots?0:i<groups?(1+(i-roots)/8):16;
    if(i>=groups){U l=i-groups;
     switch(q){case 0:pg+=l/per;break;case 1:pg+=l/3;break;case 2:pg+=l%17;break;case 3:case 4:pg+=noise(i)%256;break;
     case 5:pg=l/per%4==1?0xffffffffu:16+l/per;break;case 6:pg+=l;break;case 7:pg+=l/8;break;case 8:pg+=l/6%97;break;}}
    c.misc[1]=pg;
   }
   for(U i=0;i<NP;++i){bool ok=(i<pageBase+16)||policy==0||policy==5||policy==7;
    if(policy==1||policy==4||policy>=8)ok|=(i%3!=0);
    if(q==4 && i==pageBase)ok=false;
    b[10].As<U4>()[i]={i,0,U(ok),0};}
   U cap=par.page[1],seed=(policy==10?1:policy>=8?5:policy==2?3:0);
   auto prep=[&]{
    for(U j:{11u,12u,13u,14u,15u,16u,17u,18u,19u,21u,22u})h.Fill(b[j],0);
    std::fill_n(b[12].As<U4>(),S+8,sentinel);std::fill_n(b[14].As<U>()+objects,O+4-objects,SENT);
    for(U i=PS;i<PS+4;++i)b[16].As<U>()[i]=b[18].As<U>()[i]=SENT;
    for(U i=4;i<NP+8;++i)b[17].As<U>()[i]=SENT;
    auto* msg=b[17].As<U>();msg[0]=msg[2]=seed;
    for(U i=0;i<seed;++i){U pg=21+3*i;msg[4+i]=pg|0x80000000u;b[16].As<U>()[pg/32]|=1u<<(pg%32);}
    for(U o=0;o<objects;++o)for(U i=0;i<groups;++i)b[19].As<U>()[o*H+i]=22u|((i+o)&1);
   };
   Snap ref;
   for(U v=0;v<3;++v)for(U n=0;n<2;++n){
    prep();h.Dispatch({{p[v][n],objects}});Snap z;
    U* stat=b[13].As<U>();U out=stat[1];Require(out<=par.sizes[0],"visible capacity");
    auto* vis=b[12].As<U4>();z.visible.assign(vis,vis+out);std::sort(z.visible.begin(),z.visible.end());
    Require(std::all_of(vis+out,vis+S+8,[&](U4 c){return c==sentinel;}),"visible output tail");
    auto add=[&](U slot,U words0){auto* ptr=b[slot].As<U>();z.core.insert(z.core.end(),ptr,ptr+words0);};
    add(13,64);add(14,O+4);add(16,PS+4);add(18,PS+4);add(19,O*H);add(21,192);
    // StateBase and QueueBase reservations between objects are unordered. Sort the
    // arrays of per-object blocks, but not words within an object.
    auto blocks=[&](U slot,U stride,U total){auto* a=b[slot].As<U>();std::vector<std::vector<U>> bs;
     for(U j=0;j<total;++j){bs.emplace_back(a+j*stride,a+(j+1)*stride);}
     std::sort(bs.begin(),bs.end());
     for(const auto& bb:bs)z.core.insert(z.core.end(),bb.begin(),bb.end());};
    blocks(11,groups,objects);blocks(15,clusters,objects);
    auto* msg=b[17].As<U>();U used=std::min(cap,msg[0]);Require(msg[1]==msg[0]-used,"overflow count");
    U bits=0;for(U i=0;i<PS;++i)bits+=pop(b[16].As<U>()[i]);Require(bits==msg[0],"request dedup");
    for(U i=4+used;i<NP+8;++i)Require(msg[i]==SENT,"request overrun");
    for(U i=PS;i<PS+4;++i)Require(b[16].As<U>()[i]==SENT&&b[18].As<U>()[i]==SENT,"page mask guard");
    for(U o=objects;o<O+4;++o)Require(b[14].As<U>()[o]==SENT,"success guard");
    for(const auto& c:z.visible){
     U pg=pageBase+b[4].As<Cluster>()[c[1]].misc[1];Require(pg<np&&b[10].As<U4>()[pg][2]&&(b[18].As<U>()[pg/32]&(1u<<(pg%32))),"unmarked visible page");}
    auto manager=cpuFeedback(cap,np,msg,b[18].As<U>());z.core.insert(z.core.end(),manager.begin(),manager.end());
    z.core.insert(z.core.end(),msg,msg+4);z.rawRequests.assign(msg+4,msg+4+used);z.requests=z.rawRequests;
    for(auto& packed:z.requests){const U pg=packed&0x7fffffffu;
     // The first writer can be predictive even if a real request reaches the same page.
     // CollectFeedback treats such a record as real once its sticky usage bit is set.
     Require(pg<np && (b[16].As<U>()[pg/32]&(1u<<(pg%32))),"request page not eligible");
     if(b[18].As<U>()[pg/32]&(1u<<(pg%32)))packed=pg;
    }
    std::sort(z.requests.begin(),z.requests.end());
    if(v==0&&n==0){
     ref=z;++fixtures;words+=z.core.size()+z.requests.size()+4*z.visible.size();visible+=out;overflow+=msg[1];predict+=msg[2];
     for(U i=0;i<seed;++i){U pg=msg[4+i]&0x7fffffffu;if(b[18].As<U>()[pg/32]&(1u<<(pg%32)))++upgrade;}
     if(policy==0&&q!=4&&q!=5){Require(out==objects*roots*B*per,"fully resident fine cut");}
     if(policy==5&&q!=4){Require(out==objects*roots,"coarse-only cut");}
     if(q==4)Require(out==0,"missing root must not emit");
    }else if(ref.core!=z.core||ref.visible!=z.visible||ref.requests!=z.requests||((q==6||objects==1)&&ref.rawRequests!=z.rawRequests)){
     std::fprintf(stderr,"mismatch q%u pol%u v%u counted%u vis%zu/%zu req%zu/%zu core%d raw%d\n",q,policy,v,n,ref.visible.size(),z.visible.size(),ref.requests.size(),z.requests.size(),ref.core==z.core,ref.rawRequests==z.rawRequests);throw std::runtime_error("old/new resident traversal");}
    if(n){auto* wk=b[22].As<U4>();for(U i=0;i<objects*64;++i)for(U j=0;j<3;++j)works[v][j]+=wk[i][j];}
   }
   if(std::getenv("VG_PAGE_BENCH")&&(policy==0||policy==1)&&(q<=3||q>=6)){
    std::vector<double> t[3];for(int r=0;r<27;++r)for(U k=0;k<3;++k){U v=(U(r)+k)%3;prep();auto a=std::chrono::steady_clock::now();h.Dispatch({{p[v][0],objects}});auto z=std::chrono::steady_clock::now();
     if(r>=4)t[v].push_back(std::chrono::duration<double,std::micro>(z-a).count());}
    for(auto& ts:t){std::sort(ts.begin(),ts.end());}
    std::printf("layout%u policy%u %.1f us emit %.3f both %.3f\n",q,policy,t[0][11],t[1][11]/t[0][11],t[2][11]/t[0][11]);std::fflush(stdout);
   }
  }
  std::printf("%u fixtures, %lu words, %lu visible; overflows %lu forecast attempts %lu actual upgrades %lu\n",fixtures,words,visible,overflow,predict,upgrade);
  for(U v=0;v<3;++v)std::printf("%s probes %lu usage OR %lu request OR %lu\n",tag[v].c_str(),works[v][0],works[v][1],works[v][2]);
  Require(overflow&&upgrade&&predict&&works[0][0]>works[2][0]&&works[0][1]>works[2][1]&&works[0][2]>works[2][2],"coverage");
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

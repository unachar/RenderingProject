#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;
struct Frame{float projection[16],eye[3];U enabled;float viewport[2],texture[2];U groups,n,scenario,unused;};
static_assert(sizeof(Frame)==112);
static U hf(U x){x=(x^(x>>16))*0x45d9f3bu;return (x^(x>>16))*0x27d4eb2du;}
static void putU(void*p,U offset,U v){std::memcpy(static_cast<char*>(p)+offset,&v,4);}
static void putF(void*p,U offset,float v){std::memcpy(static_cast<char*>(p)+offset,&v,4);}
static void put16(void*p,U offset,U v){auto q=uint16_t(v);std::memcpy(static_cast<char*>(p)+offset,&q,2);}
static U bits(float x){U v;std::memcpy(&v,&x,4);return v;}
int main(){
try{
 Harness h;h.Init();constexpr U C=48,S=6144,G=384,N=G*32,GUARD=16;
 Buffer cb,heap,instances,assets,residency,materials,clusters,page0,page1,page2,output,corners;
 h.Alloc(cb,sizeof(Frame));h.Alloc(heap,C*S);h.Alloc(page0,C*S);h.Alloc(page1,C*S);h.Alloc(page2,C*S);h.Alloc(instances,C*272);h.Alloc(assets,C*48);
 h.Alloc(residency,C*16);h.Alloc(materials,C*3200);h.Alloc(clusters,C*96);h.Alloc(output,(N+GUARD)*16);
 h.Alloc(corners,(G*124*5+GUARD)*16);
 std::array<Buffer*,10> bufs{&cb,&heap,&instances,&assets,&residency,&materials,&clusters,&page0,&output,&corners};
 for(U b=0;b<bufs.size();++b)h.Bind(b,*bufs[b]);
 h.Bind(7,page1,VK_WHOLE_SIZE,1);h.Bind(7,page2,VK_WHOLE_SIZE,2);
 std::array<VkPipeline,4> pipes;U counter=0;for(auto s:{"old","new","oldCount","newCount"})pipes[counter++]=h.Compile((std::string(s)+".spv").c_str(),"main");
 uint64_t reads[2]{},lanes=0,vertices=0,hashes=0;U cases=0,levels=0;
 for(U scenario=0;scenario<11;++scenario){
  // Deliberately populate only the selected resident descriptor for this cluster.
  std::array<U,C> freq{};
  for(U j=0;j<C;++j){
   U slot=(j*5+1)%3;Buffer& page=slot==0?page0:slot==1?page1:page2;
   U kind=scenario<8?scenario:(j*13+3)%8;
   U cc=j*96,ac=j*48,ic=j*272,base=j*S;
   bool paged=kind!=1,comp=paged&&kind!=2;
   U nv=64, nf=scenario==9?124:scenario==10?1:std::array<U,14>{0,1,7,31,32,33,63,64,65,95,96,97,123,124}[j%14];freq[j]=nf;
   U4* r=residency.As<U4>();r[j]={slot,j,1,0};
   U* cl=clusters.As<U>(); cl[cc/4+0]=comp?base+64:paged?base+768:16;cl[cc/4+1]=nv;
   cl[cc/4+2]=paged?base+4608:4608;cl[cc/4+3]=nf;cl[cc/4+17]=comp?j:0;cl[cc/4+18]=comp?0x10000:0;
   U* as=assets.As<U>();as[ac/4+6]=paged?(comp?0:j):(base/48);as[ac/4+7]=paged?C:base;as[ac/4+9]=paged?2:0;
   for(U k=0;k<16;++k)putF(instances.data,ic+k*4,k%5?0.f:(k==15?1.f:float(1+(j+k)%9)*.36f));
   putF(instances.data,ic+48,float(int(j%8)-4)*3.875f);putF(instances.data,ic+52,float(int(j%6)-1)*4.1f);putF(instances.data,ic+56,float(j%11)*9.f);
   putU(instances.data,ic+136,(j%3)?0:64);putU(instances.data,ic+236,j%9);
   auto ma=materials.As<U>();ma[(j*3200+3184)/4]=bits(float(kind==5?-1:j%17));ma[(j*3200+3188)/4]=bits(j%15?1.f:0.f);
   bool rawPos=kind==6||j%5==0;bool half=kind==0||j%3==0;
   U vbase=base+64, pos=640,uv=2432,tri=4608;
   U dirCount=1+(j*7)%13,firstUv=dirCount>1?1+(j*3)%(dirCount-1):99;
   U width=j%3?1:2;putU(page.data,vbase+20,width);putU(page.data,vbase+24,tri);putU(page.data,vbase+28,dirCount);
   for(U k=0;k<3;++k){putF(page.data,vbase+32+k*4,float(int(j%8)-4));putF(page.data,vbase+44+k*4,float(1+k+j%4)/2048.f);}
   for(U d=0;d<dirCount;++d){
    U at=vbase+56+d*16;
    U semantic=d==0?0:(kind!=7 && d==firstUv?8:((d+3*j)%6+1));
    // A trailing duplicate UV descriptor must not override the first match.
    if(j%4==0&&firstUv<d&&d==dirCount-1)semantic=8;
    putU(page.data,at,semantic);putU(page.data,at+4,d==0?(rawPos?0:1):(half?4:0));
    putU(page.data,at+8,d==0?pos:(semantic==8&&d!=firstUv?uv+512:uv));putU(page.data,at+12,d==0?(rawPos?12:6):(half?4:8));
   }
   for(U v=0;v<nv;++v){
    for(U k=0;k<3;++k){
     U q=hf(v*73+j*17+k*253)%16384;
     float f=float(q)/1024.f-7.f;
     if(comp){
      if(rawPos)putF(page.data,vbase+pos+v*12+k*4,f);else put16(page.data,vbase+pos+v*6+k*2,q);
     }else putF(paged?page.data:heap.data,base+768+v*48+k*4,f);
    }
    if(comp){
     if(half){put16(page.data,vbase+uv+v*4,0x3000+(v*13)%2051);put16(page.data,vbase+uv+v*4+2,0x2800+(v*17)%3049);}
     else{putF(page.data,vbase+uv+v*8,float(int((v*73+j)%127)-32)/71.f);putF(page.data,vbase+uv+v*8+4,float(v%17)/5.f);}
    }else{putF(paged?page.data:heap.data,base+768+v*48+24,float(int((v*73+j)%127)-32)/71.f);putF(paged?page.data:heap.data,base+768+v*48+28,float(v%17)/5.f);}
   }
   for(U i=0;i<nf*3;++i){U v=hf(i*3+j*1877)%nv;U at=(comp?vbase+tri:base+4608)+i*(comp?width:1);
    if(comp&&width==2)put16(page.data,at,v);else static_cast<uint8_t*>(paged?page.data:heap.data)[at]=uint8_t(v);}
  }
  for(U camera=0;camera<6;++camera){
   Frame f{};f.projection[0]=1;f.projection[5]=camera%2?.638f:1.617f;f.projection[10]=1;f.projection[15]=camera%3?0.f:1.f;
   f.eye[0]=float(int(camera)-3)*13.5f;f.eye[1]=float(camera)*3.f;f.eye[2]=float(camera)*32.17f-17.f;
   f.viewport[0]=float(240+306*camera);f.viewport[1]=float(170+141*camera);f.texture[0]=float(32u<<camera);f.texture[1]=float(16u<<camera);
   f.groups=G;f.n=C;f.scenario=scenario;f.enabled=(camera!=5 && scenario!=5);*cb.As<Frame>()=f;
   std::vector<U4> plain(N),traced(N),audit(corners.size/16);
   for(U v=0;v<4;++v){
    h.Fill(output,0xcc);if(v>=2)h.Fill(corners,0xce);h.Dispatch({{pipes[v],G}});auto a=output.As<U4>();
    for(U i=0;i<N;++i){
     auto rr=a[i];auto& ref=(v<2?plain:traced)[i];
     if(v==0||v==2)ref=rr;
     if(v>=2){reads[v-2]+=rr[3];rr[3]=ref[3];}
     Require(rr==ref,"subdivision / geometry stream mismatch");Require(rr[0]<=7,"invalid edge level");
     if(v>=2){Require(rr[0]==plain[i][0]&&rr[1]==plain[i][1],"instrumentation changed subdivision");}
     if(!v){levels|=1u<<rr[0];if((i%32)>=freq[(i/32)%C])Require(rr[0]==0,"idle lane classified geometry");}
     if(v==2 && rr[2])++hashes;
     if(v==3){Require(a[i][3]<=traced[i][3],"increased descriptor visits");}
    }
    if(v==2)std::copy_n(corners.As<U4>(),audit.size(),audit.begin());
    if(v==3){
     Require(std::memcmp(corners.data,audit.data(),corners.size)==0,"decoded indices or position/UV differ");
     for(U g=0;g<G;++g)for(U face=0;face<124;++face){
      const U marker=audit[(g*124+face)*5][3];
      if(marker==0x600d10adu){Require(face<freq[g%C],"decoded inactive face");vertices+=3;}
      else Require(marker==0xcecececeu,"invalid face record");
     }
     for(U i=G*124*5;i<audit.size();++i)Require(audit[i]==U4{0xcececece,0xcececece,0xcececece,0xcececece},"corner overrun");
    }
    for(U i=N;i<N+GUARD;++i)Require(a[i]==U4{0xcccccccc,0xcccccccc,0xcccccccc,0xcccccccc},"tail modified");
   }
   lanes+=N;++cases;
   if(camera==1 && std::getenv("VG_SUBDIV_BENCH")){
    std::vector<double> ms[2],ratios;
    for(int r=0;r<26;++r)for(U k=0;k<2;++k){U v=(U(r)+k)%2;auto start=std::chrono::steady_clock::now();h.Dispatch({{pipes[v],G}});
     auto elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();if(r>=4)ms[v].push_back(elapsed);}
    for(U i=0;i<ms[0].size();++i){ratios.push_back(ms[1][i]/ms[0][i]);}
    std::sort(ratios.begin(),ratios.end());
    for(auto& t:ms){std::sort(t.begin(),t.end());}
    std::printf("fixture %u: %.1f -> %.1f us, paired %.3f\n",scenario,ms[0][11],ms[1][11],ratios[11]);std::fflush(stdout);
   }
  }
 }
 Require(levels==255&&hashes&&reads[1]*2<reads[0],"incomplete exercise of old/new streams");
 std::printf("%u fixtures, %lu lane subdivision + dispatch results and %lu corners (indices, position.xyz, uv.xy) matched; active-lane digests %lu, descriptor visits %lu -> %lu, levels %#x\n",cases,lanes,vertices,hashes,reads[0],reads[1],levels);
}catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

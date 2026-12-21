// Invoked by test_surface_atmosphere_receiver.py. RGB and volume contributions are compared bitwise.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;
struct P{F4 p0,p1,c0,c1,cam,m[12];U4 mode;};
int main(){try{
 Harness h;h.Init();constexpr U N=2048;Buffer c,o;h.Alloc(c,sizeof(P));h.Bind(0,c);h.Alloc(o,N*32);h.Bind(1,o);
 VkPipeline ps[3][2][2];const char* names[]={"old","eager","standalone"};for(U v=0;v<3;++v)for(U pp=0;pp<2;++pp)for(U t=0;t<2;++t)ps[v][pp][t]=h.Compile((names[v]+std::to_string(pp)+std::to_string(t)+".spv").c_str(),"main");
 uint64_t reads[3]{},total=0;U cas=0;std::vector<U4> orc(N),plain(N);std::array<uint64_t,3> nbad{};float worst=0;
 for(U pp=0;pp<2;++pp)for(U cam=0;cam<2;++cam)for(U active=0;active<3;++active)for(U lights:{0u,1u,4u,24u,96u})
 for(U dec=0;dec<4;++dec)for(U toon=0;toon<3;++toon){
  P p{};for(U j=0;j<12;++j)p.m[j][j%4]=1;
  p.p0={active==0?0.f:active==1?.5f:1.f,.54f,.31f,active==2?.9f:.0007f};p.p1={.033f,.73f,.445f,.09f};p.c0={.73f,.11f,1.07f,1.73f};p.c1={.55f,1.2f,.31f,2};p.cam={3.4f,1.2f,-23.f,1.f};
  if(cam==1){p.m[3][3]=0;p.m[3][2]=1;p.m[2][3]=1;p.m[2][2]=0;p.m[11][3]=0;}
  p.mode={lights,dec,0,toon};*c.As<P>()=p;
  for(U t=0;t<2;++t)for(U v=0;v<3;++v){h.Dispatch({{ps[v][pp][t],N/64}});auto a=o.As<U4>();for(U i=0;i<N;++i){if(!v&&!t)plain[i]=a[2*i];if(!v)orc[i]=a[2*i];
    Require(a[2*i]==plain[i],"instrumentation changed RGB or volume");
    if(orc[i]!=a[2*i]){++nbad[v];for(U k=0;k<4;++k){float a0,b0;std::memcpy(&a0,&orc[i][k],4);std::memcpy(&b0,&a[2*i][k],4);worst=std::max(worst,std::abs(a0-b0)/std::max(1.f,std::abs(a0)));}}
    if(t)reads[v]+=a[2*i+1][0];}}
  total+=N;++cas;
  if(std::getenv("SURFACE_ATMOSPHERE_BENCH")&&pp==0&&cam==1&&active!=1&&((lights==1&&dec==0&&toon==0)||(lights==24&&((dec==0&&toon==2)||(dec==1&&toon==0)||(dec==3&&toon==0)))||(lights==96&&dec==2&&toon==0))){
    std::vector<double>a[3],rat[2];
    for(U j=0;j<51;++j)for(U k=0;k<3;++k){U v=(j+k)%3;auto st=std::chrono::steady_clock::now();h.Dispatch({{ps[v][pp][0],N/64}});double dt=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-st).count();if(j>=6)a[v].push_back(dt);}
    for(U v=0;v<2;++v){for(U j=0;j<a[0].size();++j)rat[v].push_back(a[v+1][j]/a[0][j]);std::sort(rat[v].begin(),rat[v].end());}for(auto&v:a)std::sort(v.begin(),v.end());
    std::printf("%u enabled %u lights, %u skip/%u toon %.2f -> %.2f / %.2f us (%.3f %.3f)\n",active,lights,dec,toon,a[0][22],a[1][22],a[2][22],rat[0][22],rat[1][22]);std::fflush(stdout);
  }
 }
 Require(!nbad[1]&&!nbad[2]&&reads[0]>reads[1]&&reads[0]==reads[2],"receiver lighting bits or fallback changed");
 std::printf("PASS %u configs,%llu sets, cached/standalone mismatches %llu / %llu worst %.8g; receiver basis %llu->%llu/%llu\n",cas,(unsigned long long)total,(unsigned long long)nbad[1],(unsigned long long)nbad[2],worst,(unsigned long long)reads[0],(unsigned long long)reads[1],(unsigned long long)reads[2]);
 }catch(const std::exception&e){std::fprintf(stderr,"%s\n",e.what());return 1;}}

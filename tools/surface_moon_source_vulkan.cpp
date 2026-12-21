// Invoked by test_surface_moon_source.py. Real 3D sampled noise and shader execution.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;
#include "image.inc"
struct Params{F4 sun,sky,atmo,ray,quality,rparams;U4 mode;};
int main(){try{
 Harness h;h.Init();constexpr U N=2048;Buffer c,b,r;h.Alloc(c,480);h.Bind(0,c);h.Alloc(b,sizeof(Params));h.Bind(1,b);h.Alloc(r,32*N);h.Bind(5,r);
 Input base,detail;for(U i=0;i<2;++i)(i?detail:base).Init(h,2+i,16,16,16,[&](U x,U y,U z){return F4{float(((x+17*y+145*z+i)*2246822519u>>22)&511u)/512.f,0,0,1};});
 auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;
 VkSampler sam{};CALL(vkCreateSampler(h.device,&si,nullptr,&sam));VkDescriptorImageInfo info{sam,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED};auto ds=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);ds.dstSet=h.descriptorSet;ds.dstBinding=4;ds.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;ds.descriptorCount=1;ds.pImageInfo=&info;vkUpdateDescriptorSets(h.device,1,&ds,0,nullptr);
 VkPipeline ps[2][2][2];for(U q=0;q<2;++q)for(U t=0;t<2;++t)for(U v=0;v<2;++v)ps[q][t][v]=h.Compile(((v?std::string("new"):std::string("old"))+std::to_string(q)+std::to_string(t)+".spv").c_str(),"Check");
 float*p=c.As<float>();std::fill_n(p,120,0.f);p[0]=20;p[1]=160;p[2]=.62f;p[3]=1.1f;p[4]=.006f;p[5]=.04f;p[6]=.5f;p[7]=.04f;c.As<U>()[17]=5;c.As<U>()[19]=1;p[24]=4000;p[116]=0;p[117]=32;p[118]=1600;p[119]=1337;
 std::vector<U4> old(N),before(N);uint64_t checks=0,active=0,elided[4]{},baseCounts[4]{},newCounts[4]{};U cases=0;
 for(U rt=0;rt<2;++rt)for(U f=0;f<8;++f)for(U sky=0;sky<3;++sky)for(U cloud=0;cloud<3;++cloud)for(U vmode=0;vmode<3;++vmode){
   Params cfg{};cfg.sun={0,sky?-.23f:.7f,1,0};cfg.sky={sky==2?0.f:1.f,.2f,1,1};cfg.atmo={.4f,.42f,.075f,.36f};cfg.ray={0,(f&1)?1.f:(f&4?.5f:0.f),(f&2)?1.f:(f&4?.5f:0.f),0};cfg.quality={float(f&1),0,0,0};cfg.rparams={500,.01f,0,0};cfg.mode={vmode,0,0,0};*b.As<Params>()=cfg;
   p[26]=p[27]=cloud?1.f:0.f;p[116]=cloud==2?1.f:0.f;
   bool provider=rt&&cfg.ray[1]>.5f&&cfg.ray[2]>.5f;
   for(U t=0;t<2;++t)for(U v=0;v<2;++v){h.Dispatch({{ps[rt][t][v],N/64}});auto rr=r.As<U4>();
    for(U i=0;i<N;++i){if(!t&&!v)before[i]=rr[2*i];if(!v)old[i]=rr[2*i];Require(old[i]==rr[2*i],"changed moon RGB");Require(rr[2*i]==before[i],"instrumentation changed actual RGB");if(t)for(U k=0;k<4;++k){U n=rr[2*i+1][k];if(!v)baseCounts[k]+=n;else{newCounts[k]+=n;if(!provider)Require(n==0,"providerless moon did work");}}
    if(!provider){const float e0=.2f*float(i%13u);Require(!std::memcmp(&e0,rr[2*i].data(),4),"nonzero moon without provider");}
    if(t&&v&&provider&&vmode!=0&&sky==1){float c0;std::memcpy(&c0,&rr[2*i][0],4);if(c0>.2f*float(i%13u)+1e-6f)++active;}
    }}
   checks+=N;++cases;
 }
 if(std::getenv("SURFACE_MOON_BENCH")){
  for(U name=0;name<6;++name){
   const U rt=(name!=0);const bool provider=(name==3||name==5);
   Params cfg{};cfg.sun={0,name==4?.7f:-.23f,1,0};cfg.sky={1,.2f,1,1};cfg.atmo={.4f,.42f,.075f,.36f};cfg.ray={0,float(provider),1,0};cfg.quality={1,0,0,0};cfg.rparams={500,.01f,0,0};cfg.mode={2,0,0,0};*b.As<Params>()=cfg;
   p[26]=p[27]=name==1?0.f:1.f;p[116]=(name==4||name==5)?1.f:0.f;
   std::vector<double>a[2],ratio;
   for(U j=0;j<58;++j)for(U k=0;k<2;++k){U v=(k+j)&1u;auto start=std::chrono::steady_clock::now();h.Dispatch({{ps[rt][0][v],N/64}});auto dt=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();if(j>=7)a[v].push_back(dt);}
   for(U j=0;j<a[0].size();++j)ratio.push_back(a[1][j]/a[0][j]);
   for(auto& a0:a){std::sort(a0.begin(),a0.end());}std::sort(ratio.begin(),ratio.end());
   std::printf("Uninstrumented software case %u %.2f->%.2f us, paired %.3f\n",name,a[0][25],a[1][25],ratio[25]);
  }
 }
 for(U k=0;k<4;++k){elided[k]=baseCounts[k]-newCounts[k];Require(elided[k]>0&&newCounts[k]>0,"no branch coverage");}
 Require(active>0,"enabled moon never lit geometry");
 std::printf("PASS %u configs, %llu direct PBR pixels bit-equal; %llu positive enabled. Runs before -> after (moon, atmosphere, cloud, shadow):",cases,(unsigned long long)checks,(unsigned long long)active);
 for(U k=0;k<4;++k){std::printf(" %llu->%llu",(unsigned long long)baseCounts[k],(unsigned long long)newCounts[k]);}std::puts("");
 vkDestroySampler(h.device,sam,nullptr);
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}

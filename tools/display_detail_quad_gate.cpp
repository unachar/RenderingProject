// Actual 2D compute quads and sampled RGBA32F; all edge helpers participate.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U2=std::array<U,2>;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "input.inc"
struct CB{U2 extent,internal;F4 detail;U mode,seed,pad0,pad1;};
static_assert(sizeof(CB)==48);
int main(){
  try{
    Harness h;h.Init();constexpr U W=513,H=281,N=((W+7)/8*8)*((H+7)/8*8),guard=16;
    Buffer cb,res;h.Alloc(cb,sizeof(CB));h.Bind(0,cb);h.Alloc(res,(N+guard)*16);h.Bind(2,res);
    std::array<VkPipeline,4> pipes{};U j=0;for(auto s:{"old","new","oldCount","newCount"})pipes[j++]=h.Compile((std::string(s)+".spv").c_str(),"main");
    uint64_t words=0,samples[2]{},active=0,pass=0;unsigned cases=0;
    for(U pattern=0;pattern<6;++pattern){
        Input img;img.Init(h,1,W,H,false,[&](U x,U y){
            U k=(x*17389+y*2413)*2654435761u;k^=k>>13;
            if(pattern==0)return F4{.25f,.25f,.25f,1}; // flat
            if(pattern==1){float v=float(k%130000)*.01f;return F4{v,float((k>>16)%9)*.5f,1,1};}
            if(pattern==2){float v=((x/13+y/7)%2)?16.f:.125f;return F4{v,v,-2.f,1};}
            if(pattern==3){float v=.012f/(1.f-.012f);v=std::nextafter(v,(k&1u)?1.f:0.f);
                if((x+y)%2==0)v=0;
                return F4{v,v,v,1};}
            if(pattern==4){float v=(x%5?float(y%7)*.01f:std::numeric_limits<float>::infinity());
                return F4{v,(x+y)%3?0.f:std::numeric_limits<float>::quiet_NaN(),0,1};}
            float v=(x%2)?float(y%7)*.03f:-float(y%13);return F4{v,v,v,1};
        });
        for(U2 e:{U2{1,1},U2{1,37},U2{9,1},U2{7,9},U2{8,8},U2{19,17},U2{79,85},U2{257,131},U2{W,H}}){
            U gx=(e[0]+7)/8,gy=(e[1]+7)/8,n=gx*gy*64;
            for(U f=0;f<19;++f){
                CB c{e,{std::max(1u,e[0]>>U(f%3)),std::max(1u,e[1]>>U((f+1)%3))},
                    {(f%3==0?0.f:float(int(f%7)-3)*.43f/e[0]),(f%4==0?0.f:float(int(f%7)-3)*.29f/e[1]),1,
                        f%5==0?0.f:f%5==1?.001f:f%5==2?.125f:f%5==3?1.f:11.f},f,0x178u+f,0,0};
                *cb.As<CB>()=c;std::vector<U4> reference(n);
                for(U v=0;v<4;++v){
                    h.Fill(res,0xce);h.Dispatch({{pipes[v],gx}},gy);auto pp=res.As<U4>();
                    if(v==0)std::copy_n(pp,n,reference.begin());
                    for(U i=0;i<n;++i){
                        auto a=pp[i];Require(a[0]<=1 && a[1]<=a[0] && a[3]==0x3f800000u,"invalid result/quad layout");
                        U read=a[2];a[2]=0;Require(a==reference[i],"quad gate disagrees");
                        if(v<2)Require(read==0,"work probe on plain kernel");else{
                            Require(read==(a[0]?(v==2?4u:1u):0),"scene demand mismatch");samples[v-2]+=read;
                        }
                        if(!v){
                            const U x=i%(gx*8),y=i/(gx*8),bx=x&~1u,by=y&~1u;
                            const U qx=std::min(x,e[0]-1)&~1u,qy=std::min(y,e[1]-1)&~1u;
                            U mask=f<16?f:((qx*2909u+qy*131u+c.seed)*2654435761u)>>28;
                            bool any=false;for(U k=0;k<4;++k)
                                any|=(bx+(k&1)<e[0] && by+(k>>1)<e[1] && ((mask>>k)&1u)!=0);
                            Require(a[0]==U(any),"quad vote or 2D lane layout is wrong");
                            active+=a[0];pass+=a[1];
                        }
                    }
                    for(U k=n;k<n+guard;++k)Require(pp[k]==U4{0xcececece,0xcececece,0xcececece,0xcececece},"output overrun");
                }
                words+=4ull*n;++cases;
            }
        }
        if(std::getenv("DISPLAY_QUAD_BENCH") && (pattern==0||pattern==1||pattern==2))
          for(U mode:{1u,15u,17u}){
            CB c{{W,H},{321,173},{.0002f,-.0007f,1,1},mode,41,0,0};*cb.As<CB>()=c;
            std::vector<double> ts[2],ratio;U gx=(W+7)/8,gy=(H+7)/8;
            for(U i=0;i<39;++i)for(U k=0;k<2;++k){
                U v=(i+k)%2;auto a=std::chrono::steady_clock::now();h.Dispatch({{pipes[v],gx}},gy);auto b=std::chrono::steady_clock::now();
                if(i>=5)ts[v].push_back(std::chrono::duration<double,std::micro>(b-a).count());
            }
            for(U i=0;i<ts[0].size();++i)ratio.push_back(ts[1][i]/ts[0][i]);
            std::sort(ratio.begin(),ratio.end());for(auto& t:ts)std::sort(t.begin(),t.end());
            std::printf("pattern %u mask %u: %.1f -> %.1f us, paired %.3f\n",pattern,mode,ts[0][17],ts[1][17],ratio[17]);
          }
    }
    Require(pass && pass<active&&samples[0]==samples[1]*4,"insufficient gate coverage");
    std::printf("%u cases, %llu words matched; active/pass %llu/%llu, lighting reads %llu -> %llu\n",cases,
        (unsigned long long)words,(unsigned long long)active,(unsigned long long)pass,(unsigned long long)samples[0],(unsigned long long)samples[1]);
  }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

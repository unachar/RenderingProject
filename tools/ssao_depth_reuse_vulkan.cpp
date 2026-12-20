#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t; using F4=std::array<float,4>; using U4=std::array<U,4>; using U2=std::array<U,2>;
#include "input.inc"
struct Params { F4 matrix[4];U4 size; F4 effect; U4 flags; };
static_assert(sizeof(Params)==112);
int main(){
 try{
    Harness h; h.Init();
    bool bench=std::getenv("SSAO_BENCH")!=nullptr;
    U W=bench?513:127,H=bench?259:81,N=W*H,G=((W+7)/8*8)*((H+7)/8*8);
    Buffer params,out,reads;
    h.Alloc(params,sizeof(Params));h.Bind(0,params);
    h.Alloc(out,(N+8)*4);h.Bind(3,out); h.Alloc(reads,(G+8)*4);h.Bind(4,reads);
    VkPipeline pipe[2][2];
    for (U v=0;v<2;++v)for(U c=0;c<2;++c){
        std::string file=v?"new":"old";file+=(c?"-count.spv":".spv");pipe[v][c]=h.Compile(file.c_str(),c?"Count":"main");
    }
    uint64_t total[2]{},cases=0,words=0,nonwhite=0,defaultCounts[2]{};
    for(U mode : {0u,1u,2u,3u,4u}){
        Input images[2];
        images[0].Init(h,1,W,H,true,[=](U x,U y){
            U k=(x+3*y)*2654435761u;
            float d=mode==0?0:mode==1?.55f:mode==2?float(1+k%1023)/1024.f:
                    ((x/9+y/5)%4==0?0.f:.25f+float(k%41)/100.f);
            if(mode==4 && (x+7*y)%17==0) d=std::numeric_limits<float>::quiet_NaN();
            if(mode==4 && (3*x+y)%13==0) d=-.1f;
            return F4{d,0,0,0};
        });
        images[1].Init(h,2,W,H,false,[=](U x,U y){return (x%11<4)?F4{.5f,.5f,1,1}:
            F4{float(x%9)/8.f,float(y%7)/6.f,.875f,1};});
        for(auto dim: {U2{1,1},U2{1,33},U2{7,7},U2{8,8},U2{9,11},U2{31,16},U2{83,37},U2{127,81}}){
            U w=dim[0],ht=dim[1],n=w*ht,gx=(w+7)/8,gy=(ht+7)/8,threads=gx*gy*64;
            for(float r:{.1f,.55f,1.15f,2.f,3.25f,4.f})for(U proj:{0u,1u}){
                Params p{};p.matrix[0]={1.4f,.08f,0,0};p.matrix[1]={.12f,1.3f,0,0};
                p.matrix[2]={.4f,-.07f,-4.f,proj?1.3f:0.f};p.matrix[3]={.03f,.1f,0,.9f};
                p.size={w,ht,0,0};p.effect={r,proj?1.75f:1.f,0,0};*params.As<Params>()=p;
                std::vector<U> expected;uint64_t count[2]{};
                for(U v=0;v<2;++v)for(U c=0;c<2;++c){
                    auto* o=out.As<U>();auto* b=reads.As<U>();
                    std::fill(o,o+n+8,0xccccccccu);std::fill(b,b+threads+8,0xccccccccu);
                    h.Dispatch({{pipe[v][c],gx}},gy);
                    if(!v&&!c){expected.assign(o,o+n);for(U i=0;i<n;++i){
                        float f=out.As<float>()[i];Require((f>=0&&f<=1)||(mode==4&&std::isnan(f)),"reference AO range");nonwhite+=f<.9999f;}}
                    else Require(std::equal(expected.begin(),expected.end(),o),"AO bits changed");
                    for(U i=n;i<n+8;++i)Require(o[i]==0xccccccccu,"output overrun");
                    if(c){for(U i=0;i<threads;++i){Require(b[i]<=25,"counter overrun or unwritten");count[v]+=b[i];}
                        for(U i=threads;i<threads+8;++i)Require(b[i]==0xccccccccu,"counter guard");}
                }
                Require(count[1]<=count[0],"increased texture requests");
                if(!mode)Require(count[0]==n && count[1]==n,"sky field did extra gathers");
                for(U v=0;v<2;++v){total[v]+=count[v];if(r==1.15f&&mode==2&&w==127&&!proj)defaultCounts[v]=count[v];}
                ++cases;words+=n;
            }
        }
        if(bench && mode<4){
            for(float r : {1.15f,4.f}){
                auto& p=*params.As<Params>();p.size={W,H,0,0};p.effect[0]=r;
                std::vector<double> times[2];double pair[2];std::vector<double> ratio;
                for(U i=0;i<17;++i){for(U j=0;j<2;++j){
                    U v=(i+j)&1;auto t=std::chrono::steady_clock::now();h.Dispatch({{pipe[v][0],(W+7)/8}},(H+7)/8);
                    pair[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count();
                    if(i>=4)times[v].push_back(pair[v]);}
                    if(i>=4)ratio.push_back(pair[1]/pair[0]);}
                for(auto& t:times)std::sort(t.begin(),t.end());
                std::sort(ratio.begin(),ratio.end());
                std::printf("llvmpipe %ux%u mode %u radius %.2f: %.1f -> %.1f us, paired %.3f (not RTX)\n",
                            W,H,mode,r,times[0][6],times[1][6],ratio[6]);
            }
        }
    }
    std::printf("%llu cases, %llu AO values (%llu non-white) bit-identical. Depth fetches %llu -> %llu; default dense %llu -> %llu.\n",
        (unsigned long long)cases,(unsigned long long)words,(unsigned long long)nonwhite,(unsigned long long)total[0],
        (unsigned long long)total[1],(unsigned long long)defaultCounts[0],(unsigned long long)defaultCounts[1]);
    Require(nonwhite>100 && total[1]<total[0] && defaultCounts[1]<defaultCounts[0],"no depth reuse");
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

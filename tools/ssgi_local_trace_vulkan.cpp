// Real sampled image arrays and tiled groups. Compare packed float output, padding and bin membership.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;using U2=std::array<U,2>;
#include "input.inc"
struct Params {F4 m[4];U4 size;F4 effect;U4 flags;};
int main(){
 try{
    Harness h;h.Init();bool bench=std::getenv("SSGI_LOCAL_BENCH")!=nullptr;
    const U W=bench?513:185,H=bench?289:127,G=((W+7)/8)*((H+7)/8)*64;
    Buffer params,order,out,keys;h.Alloc(params,sizeof(Params));h.Bind(0,params);h.Alloc(order,(G+9)*4);h.Bind(4,order);
    h.Alloc(out,(W*H+17)*16);h.Bind(5,out);h.Alloc(keys,(G+9)*4);h.Bind(6,keys);
    auto bin=h.Compile("bin.spv","main"),trace=h.Compile("trace.spv","main"),fused=h.Compile("fused.spv","main");
    auto identity=h.Compile("identity.spv","main");
    auto bins=h.Compile("bins.spv","main"),lanes=h.Compile("lanes.spv","main");
    uint64_t cases=0,words=0,lit=0,ranked=0;
    for(U mode=0;mode<6;++mode){
        Input img[3];
        for(U t=0;t<3;++t)img[t].Init(h,t+1,(W+3)/4,(H+3)/4,t==0,[=](U x,U y){
            U k=(x+(y+31u)*3781u)*2654435761u;
            if(t==0&&mode==3)return F4{0,0,0,0};
            if(t==1&&mode==4)return F4{.5f,.5f,0,1};
            if(t==1&&mode==5)return F4{1,.5f,.5f,1};
            if(t==0)return F4{mode==0?.66f:(mode==2&&(x+y)%7==0?0.f:.62f+.045f*float((k>>6)%481u)/481.f),0,0,0};
            if(t==1)return F4{mode==0?.5f:.1f+.8f*float((k>>4)%781u)/781.f,.65f,.9f,1};
            return F4{.2f+float(x%71)/24,.4f+float(y%87)/30,.6f+float(k%239)/100,1};
        });
        std::vector<U2> sizes={{1,1},{8,8},{9,9},{63,123},{W,H}};
        for(U y=1;y<=8;++y)for(U x=1;x<=8;++x)sizes.push_back({8+x,8+y});
        for(auto wh:sizes)for(U enabled=0;enabled<2;++enabled)for(U tiled=0;tiled<2;++tiled){
            U w=wh[0],ht=wh[1],gx=(w+7)/8,gy=(ht+7)/8,ng=gx*gy,n=w*ht;
            auto& cb=*params.As<Params>();cb={};cb.size={w,ht,(w+3)/4,(ht+3)/4};cb.flags[0]=enabled;cb.effect[2]=.85f;
            U gxc=tiled?gx:ng,gyc=tiled?gy:1;auto keysGpu=keys.As<U>(),ord=order.As<U>();auto rgba=out.As<U4>();
            const U sentinel=0xeeeeeeeeu;U4 guard{~0u,~0u,~0u,~0u};
            if(enabled){
                std::fill(keysGpu,keysGpu+ng*64+9,sentinel);
                h.Dispatch({{bins,gxc}},gyc);std::vector<U> classes(keysGpu,keysGpu+ng*64);
                std::fill(keysGpu,keysGpu+ng*64+9,sentinel);h.Dispatch({{lanes,gx}},gy);
                for(U tile=0;tile<ng;++tile){
                    bool padded=false;uint64_t seen=0;U prev=0;
                    for(U j=0;j<64;++j){
                        U idx=tile*64+j,k=keysGpu[idx];
                        if(k==~0u){padded=true;continue;}
                        Require(k<64&&!padded,"invalid local lane or padding before live lanes");
                        U key=classes[tile*64+k];Require(key<16&&key>=prev,"different bin/group order");prev=key;
                        uint64_t mask=uint64_t(1)<<k;Require(!(mask&seen),"repeated local lane");seen|=mask;++ranked;
                    }
                    for(U j=0;j<64;++j){bool valid=tile%gx*8+j%8<w&&tile/gx*8+j/8<ht;
                        Require(bool(seen&(uint64_t(1)<<j))==valid,"missing valid or unexpected padded lane");}
                }
                for(U i=ng*64;i<ng*64+9;++i)Require(keysGpu[i]==sentinel,"key buffer overrun");
            }
            auto dispatch=[&](U v){if(!v)h.Dispatch({{bin,gxc},{trace,gxc}},gyc);else h.Dispatch({{enabled?fused:identity,gx}},gy);};
            std::vector<U4> ref;
            for(U v=0;v<2;++v){
                std::fill(rgba,rgba+n+17,guard);std::fill(ord,ord+ng*64+9,sentinel);dispatch(v);
                if(!v)ref.assign(rgba,rgba+n);else{
                    Require(std::equal(ref.begin(),ref.end(),rgba),"RGBA changed");words+=4*n;
                    Require(std::all_of(ord,ord+ng*64+9,[&](U x){return x==sentinel;}),"fused wrote global RayOrder");
                }
                for(U i=0;i<n;++i){Require(rgba[i][3]==0x3f800000u,"unwritten output");lit+=out.As<F4>()[i][0]>.01f;}
                for(U i=n;i<n+17;++i)Require(rgba[i]==guard,"output overrun");
            }
            ++cases;
            if(bench&&w==W&&tiled){std::vector<double> times[2],ratio;double ms[2];
                for(U j=0;j<16;++j){for(U k=0;k<2;++k){U v=(j+k)%2;auto ts=std::chrono::steady_clock::now();dispatch(v);
                    ms[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-ts).count();
                    if(j>=5)times[v].push_back(ms[v]);}
                    if(j>=5)ratio.push_back(ms[1]/ms[0]);}
                for(auto& v:times){std::sort(v.begin(),v.end());}std::sort(ratio.begin(),ratio.end());
                std::printf("scene %u bin=%u old/new %.1f/%.1f us, paired %.3f\n",mode,enabled,times[0][5],times[1][5],ratio[5]);
                std::fflush(stdout);
            }
        }
    }
    Require(lit>0&&ranked>0,"no live shading or rank validation");
    std::printf("%llu cases; %llu FP32 words equal, %llu lit; %llu locally ranked lanes verified.\n",
        (unsigned long long)cases,(unsigned long long)words,(unsigned long long)lit,(unsigned long long)ranked);
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

// Uses the production binner, key calculation and SSGI shader (SSGI output remapped to FP32 buffer for bit comparisons).
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using F4=std::array<float,4>;using U4=std::array<U,4>;using U2=std::array<U,2>;
#include "input.inc"
struct Params {F4 m[4];U4 size;F4 effect;U4 flags;};
int main(){
 try{
    Harness h;h.Init();const bool bench=std::getenv("RAY_BIN_BENCH")!=nullptr;
    const U W=bench?513:185,H=bench?289:127,N=16*((W+3)/4)*((H+3)/4),G=((W+7)/8)*((H+7)/8)*64;
    Buffer params,order,out,keys;h.Alloc(params,sizeof(Params));h.Bind(0,params);h.Alloc(order,(G+9)*4);h.Bind(4,order);
    h.Alloc(out,(N+17)*16);h.Bind(5,out);h.Alloc(keys,(G+9)*4);h.Bind(6,keys);
    VkPipeline binner[2][3],timed[2],trace[2];
    for(U v=0;v<2;++v){
        std::string tag=v?"now":"old";
        for(U tiled=0;tiled<(h.HasWaveOperations()?3u:2u);++tiled)binner[v][tiled]=h.Compile((tag+std::to_string(tiled)+".spv").c_str(),tiled?"main2D":"main");
        timed[v]=h.Compile((tag+"bench.spv").c_str(),"main2D");
        trace[v]=h.Compile(("trace"+std::to_string(v)+".spv").c_str(),"main");
    }
    uint64_t cases=0,indexChecks=0,shadedWords=0,shaded=0,oldAdds=0,newAdds=0;
    for(U mode=0;mode<3;++mode){
        Input img[3];
        for(U t=0;t<3;++t)img[t].Init(h,t+1,(W+3)/4,(H+3)/4,t==0,[=](U x,U y){
            U k=(x+(y+31u)*3781u)*2654435761u;
            if(t==0)return F4{mode==0?.66f:(mode==2&&(x+y)%7==0?0.f:.62f+.045f*float((k>>6)%481u)/481.f),0,0,0};
            if(t==1)return F4{mode==0?.5f:.1f+.8f*float((k>>4)%781u)/781.f,.65f,.9f,1};
            return F4{.2f+float(x%71)/24,.4f+float(y%87)/30,.6f+float(k%239)/100,1};
        });
        std::vector<U2> sizes={{1,1},{8,8},{9,9},{63,123},{W,H}};
        for(U y=1;y<=8;++y)for(U x=1;x<=8;++x)sizes.push_back({8+x,8+y});
        for(auto wh:sizes)for(U enabled=0;enabled<2;++enabled)for(U tiled=0;tiled<(h.HasWaveOperations()?3u:2u);++tiled) {
            U w=wh[0],ht=wh[1],gx=(w+7)/8,gy=(ht+7)/8,ng=gx*gy,lanes=ng*64;
            auto& cb=*params.As<Params>();cb={}; cb.size={w,ht,(w+3)/4,(ht+3)/4};
            cb.flags[0]=enabled;cb.effect[2]=.85f;cb.effect[3]=1.f;
            std::vector<U4> ref[2];std::vector<U> refKeys;unsigned int gxc=tiled?gx:ng,gyc=tiled?gy:1;
            // Disturb same-bin order through the independently compiled original, then compare both trace consumers.
            for(U v=0;v<2;++v) {
                U *sorted=order.As<U>(),*bin=keys.As<U>();
                std::fill(sorted,sorted+lanes+9,0xeeeeeeeeu);std::fill(bin,bin+lanes+9,0xeeeeeeeeu);
                h.Dispatch({{binner[v][tiled],gxc}},gyc);
                if(!v)refKeys.assign(bin,bin+lanes);else Require(std::equal(refKeys.begin(),refKeys.end(),bin),"bin classification changed");
                std::vector<uint8_t> seen(w*ht);
                for(U tile=0;tile<ng;++tile){
                    bool suffix=false;U last=0;
                    for(U j=0;j<64;++j){
                        U i=tile*64+j,id=sorted[i];U x=(tile%gx)*8+(j&7),y=(tile/gx)*8+(j>>3);
                        if(!enabled)Require(id==(x<w&&y<ht?y*w+x:~0u),"identity order changed");
                        if(id==~0u){suffix=true;continue;}
                        Require(id<w*ht && !seen[id]++,"duplicate/missing ray");
                        U px=id%w,py=id/w;Require(px/8==tile%gx && py/8==tile/gx,"escaped tile");
                        if(enabled){
                            U key=bin[tile*64+((py%8)*8)+(px%8)];
                            Require(!suffix && key<16 && key>=last,"incorrect grouping or interior sentinel");last=key;
                        }
                    }
                }
                Require(std::find(seen.begin(),seen.end(),0)==seen.end(),"incomplete covering");
                for(U k=lanes;k<lanes+9;++k)Require(sorted[k]==0xeeeeeeeeu&&bin[k]==0xeeeeeeeeu,"padding overwrite");
                indexChecks+=lanes;
                for(U direct=0;direct<2;++direct){
                    U n=direct?w*ht:cb.size[2]*cb.size[3]*16;auto rgba=out.As<U4>();U4 guard{~0u,~0u,~0u,~0u};
                    std::fill(rgba,rgba+n+17,guard);h.Dispatch({{trace[direct],gxc}},gyc);
                    for(U i=n;i<n+17;++i)Require(rgba[i]==guard,"trace overrun");
                    if(!v){ref[direct].assign(rgba,rgba+n);for(U y=0;y<ht;++y)for(U x=0;x<w;++x){
                        U idx=direct?y*w+x:(((y&3)*4+(x&3))*cb.size[3]+y/4)*cb.size[2]+x/4;
                        Require(rgba[idx]!=guard,"trace did not shade pixel");shaded+=out.As<F4>()[idx][0]>.001f;}}
                    else {Require(std::equal(ref[direct].begin(),ref[direct].end(),rgba),"SSGI output changed");shadedWords+=4*n;}
                }
            }
            if(enabled){oldAdds+=uint64_t(lanes)+w*ht;newAdds+=uint64_t(w)*ht;}
            ++cases;
            if(bench && w==W && enabled && tiled==1){
                std::vector<double> ratio;double ms[2]{};
                for(U j=0;j<16;++j){for(U k=0;k<2;++k){U v=(j+k)%2;
                    auto ts=std::chrono::steady_clock::now();h.Dispatch({{timed[v],gx}},gy);
                    ms[v]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-ts).count();}
                    if(j>=5)ratio.push_back(ms[1]/ms[0]);}
                std::sort(ratio.begin(),ratio.end());std::printf("mode %u, median paired binner ratio %.3f\n",mode,ratio[ratio.size()/2]);
            }
        }
    }
    Require(shaded>0,"only black GI");
    std::printf("%llu cases, %llu scheduled lane IDs checked, %llu FP32 trace words bit-identical (%llu nonblack pixels); "
                "LDS atomic adds %llu -> %llu.\n",(unsigned long long)cases,(unsigned long long)indexChecks,
                (unsigned long long)shadedWords,(unsigned long long)shaded,(unsigned long long)oldAdds,(unsigned long long)newAdds);
 }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

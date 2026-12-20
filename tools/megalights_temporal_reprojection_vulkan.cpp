// Driven by test_megalights_temporal_reprojection.py. Vulkan G-buffer texels are backed by read-only SSBOs.
#include "harness.inc"
#include <chrono>

namespace {
using U = uint32_t;
using F4 = std::array<float,4>;
using U4 = std::array<U,4>;
struct Grid {
    float worldToView[16]; F4 projection,depth,depth2; U4 grid,counts,screen,stochastic; F4 stochasticParams;
    float viewToWorld[16]; F4 screenTrace; U4 sampleGrid,rtxdi;
};
struct Denoise {
    F4 prevViewZ; U historyValid,maxHistory,step,flags; float alpha,mAlpha,depthTol,normThresh;
    F4 unused;
};
static_assert(sizeof(Grid)==304 && sizeof(Denoise)==64);
U bits(float f){ U u; std::memcpy(&u,&f,4); return u; }
constexpr U maxN=512*256, guard=16;
}

int main() {
    try {
        Harness h; h.Init();
        Buffer buffers[12];
        const size_t nbytes[]={sizeof(Grid),sizeof(Denoise),16,16,16,16,4,16,16,16,16,4};
        for(U b=0;b<12;++b){
            h.Alloc(buffers[b],nbytes[b]*(b<2?1:maxN+guard)); h.Bind(b,buffers[b]);
        }
        auto reference=h.Compile("ref.spv","Temporal"), lazy=h.Compile("lazy.spv","Temporal");
        VkPipeline countPipelines[]={h.Compile("ref-count.spv","CountReads"),h.Compile("lazy-count.spv","CountReads")};
        size_t cases=0, verified=0, clampedPixels=0, empty=0, mature=0;
#ifdef ML_TEST_NEIGHBOR_DEMAND
        uint64_t samples[2]{};
#endif
        auto run=[&](U w,U height,U mask,U history,U fireflies,bool bench){
            U n=w*height, gx=(w+7)/8,gy=(height+7)/8;
            auto& grid=*buffers[0].As<Grid>(); grid={};
            for(U i=0;i<4;++i) grid.worldToView[5*i]=grid.viewToWorld[5*i]=1;
            grid.projection={1,1,0,0}; grid.depth={0,1,.1f,1}; grid.depth2={0,100,0,0}; grid.screen={w,height,0,0};
            bool ortho=w%2 && history==1;
            if(ortho){grid.grid[3]|=1u<<18; grid.depth={1,0,.1f,1};}
            grid.viewToWorld[11]=3.f; // column 2, row 3 in the HLSL column-major storage
            *buffers[1].As<Denoise>()={{0,0,1,0},history,32,1,fireflies,.02f,.05f,.04f,.8f,{}};
            auto raw=buffers[2].As<F4>(), prev=buffers[3].As<F4>(),normal=buffers[5].As<F4>(), vel=buffers[7].As<F4>();
            auto mom=buffers[4].As<U4>(); auto depth=buffers[6].As<float>();

            for(U y=0;y<height;++y) for(U x=0;x<w;++x){
                U i=y*w+x, p=i*1664525u+1013904223u;
                float a=mask==1?float(i%3!=0):mask==2?float(i%53==3):mask==3?0.f:1.f;
                // Include isolated extremes on either side of tile boundaries, black and signed HDR inputs.
                raw[i]={x%8==0 && y%8==7?120.f:float(p%73)/11.f-1.f,
                        float((p>>9)%63)/8.f-2.f, float((p>>16)%103)/15.f-2.f,a};
                if(mask==4 || (mask==5 && ((x/8+y/8)%2)==0)) raw[i]={0.f,-.25f,0.f,a};
                depth[i]=(mask>0 && mask<4 && i%17==5)?0.f:.5f;
                normal[i]={.5f,.5f,1.f,0};
                vel[i]={0,0,(i%3==1?.55f:0.f)/w,(i%5==3?1.25f:0.f)/height};
                prev[i]={1.25f, .25f, 2.f, history==2?10.f:(i%3==0?2.f:10.f)};
                mom[i]={bits(.5f),bits(1.125f),bits((history!=2 && i%7<2)?8.f:(ortho?3.5f:5.f)),0x80008000};
            }
            std::vector<unsigned char> outputs[3];
            for(U pass=0;pass<2;++pass){
                for(U k=8;k<11;++k) std::memset(buffers[k].data,0xcd,16*(n+guard));
                h.Dispatch({{pass?lazy:reference,gx}},gy);
                for(U k=8;k<11;++k){
                    auto bytes=buffers[k].As<unsigned char>();
                    Require(std::all_of(bytes+16*n,bytes+16*(n+guard),[](auto v){return v==0xcd;}),"overwrote guard");
                    if(!pass)outputs[k-8].assign(bytes,bytes+16*n);
                    else {
                        auto pos=std::mismatch(outputs[k-8].begin(),outputs[k-8].end(),bytes);
                        Require(pos.first==outputs[k-8].end(),"A/B differs: w="+std::to_string(w)+" h="+
                                std::to_string(height)+" mask="+std::to_string(mask)+" history="+std::to_string(history)+
                                " firefly="+std::to_string(fireflies)+" buffer="+std::to_string(k)+
                                " byte="+std::to_string(pos.first-outputs[k-8].begin()));
                    }
                }
            }
            for(U i=0;i<n;++i){
                const auto c=buffers[8].As<F4>()[i], hist=buffers[9].As<F4>()[i];
                if(raw[i][3]<.5f||depth[i]==0.f){Require(c[3]==-1.f&&hist[3]==0.f,"missing coverage masking");++empty;}
                else if(hist[3]>=4.f)++mature;
                else if(!history && fireflies && raw[i][0]>c[0]+.01f)++clampedPixels;
            }
            ++cases; verified+=n*12;
#ifdef ML_TEST_NEIGHBOR_DEMAND
            (void)bench;
            std::vector<U> counts[2];
            for(U k=0;k<2;++k){
                h.Dispatch({{countPipelines[k],gx}},gy);
                counts[k].assign(buffers[11].As<U>(),buffers[11].As<U>()+n);
            }
            for(U i=0;i<n;++i){
                auto before=counts[0][i],after=counts[1][i];
                const auto& rawPixel=raw[i];
                bool covered=rawPixel[3]>=.5f && depth[i]>0;
                bool bright=rawPixel[0]>0 || rawPixel[1]>0 || rawPixel[2]>0;
                bool needed=buffers[9].As<F4>()[i][3]<4.f || (fireflies && bright);
                U x=i%w, y=i/w;
                U neighbors=(1u+(x>0)+(x+1<w))*(1u+(y>0)+(y+1<height));
                Require(before==(covered?neighbors-1:0) && after==(covered&&needed?neighbors-1:0),
                        "raw luminance texel count changed unexpectedly");
                samples[0]+=before; samples[1]+=after;
            }
#else
            if(bench){
                std::vector<double> t[2];
                for(U it=0;it<12;++it)for(U j=0;j<2;++j){
                    U p=(j+it)%2; auto start=std::chrono::steady_clock::now();
                    h.Dispatch({{p?lazy:reference,gx}},gy);
                    if(it>=3)t[p].push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count());
                }
                for(auto& v:t)std::sort(v.begin(),v.end());
                uint64_t reads[2]{};
                for(U k=0;k<2;++k){
                    h.Dispatch({{countPipelines[k],gx}},gy);
                    for(U i=0;i<n;++i)reads[k]+=buffers[11].As<U>()[i];
                }
                Require(reads[1] == (history ? reads[0] : 0),"motion load count did not match history validity");
                std::printf("%ux%u mask=%u history=%u firefly=%u, old/new motion texels %llu/%llu; "
                            "software submit+wait medians %.0f / %.0f us\n",w,height,mask,history,fireflies,
                            (unsigned long long)reads[0],(unsigned long long)reads[1],
                            t[0][t[0].size()/2],t[1][t[1].size()/2]);
            }
#endif
        };
        for(auto sz:{std::pair<U,U>{1,1},{2,7},{7,8},{8,8},{9,9},{17,16},{33,25},{79,61}})
            for(U mask=0;mask<6;++mask)for(U hist=0;hist<3;++hist)for(U f=0;f<2;++f)
                run(sz.first,sz.second,mask,hist,f,false);
#ifdef ML_TEST_NEIGHBOR_DEMAND
        for(U hist:{0u,2u}) for(U f=0;f<2;++f) run(160,90,0,hist,f,false);
        std::printf("Raw neighborhood texels %llu -> %llu\n", (unsigned long long)samples[0], (unsigned long long)samples[1]);
#else
        for(U mask:{0u,2u,3u})for(U hist:{0u,1u})run(512,256,mask,hist,1,true);
#endif
        Require(clampedPixels && mature && empty,"fixtures failed to exercise firefly/history/empty paths");
        std::printf("%zu cases, %zu A/B output words bit-identical, %zu clamped, %zu mature, %zu empty pixels.\n",
                    cases,verified,clampedPixels,mature,empty);
    } catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

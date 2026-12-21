// Driven by test_motion_blur_tap_reads.py; uses the production ResolvePixel body.
#include "harness.inc"
using U = uint32_t;
using F4 = std::array<float,4>;
using U4 = std::array<U,4>;
using U2 = std::array<U,2>;
struct Params { U4 extent, features; F4 motion, local, exposure; };
static_assert(sizeof(Params) == 80);
int main() {
    try {
        Harness h; h.Init();
        constexpr U N=127*65, guard=8;
        Buffer b[7];
        const size_t bytes[]{sizeof(Params),16*N,4*N,16*N,16*(N+guard),8*(N+guard),4*(4+12)};
        for(U i=0;i<7;++i) {h.Alloc(b[i],bytes[i]);h.Bind(i,b[i]);}
        VkPipeline ab[]{h.Compile("before.spv","Run"),h.Compile("unpaired.spv","Run"),h.Compile("after.spv","Run")};
        auto exp=b[6].As<float>();
        for(U i=0;i<16;++i) exp[i]=i<4 ? .6f : float(i%5);
        auto color=b[1].As<F4>(),vel=b[3].As<F4>(); auto depth=b[2].As<float>();
        auto counts=b[5].As<U2>(); auto out=b[4].As<U4>();
        uint64_t all=0,words=0,readsOld=0,readsNew=0,planar=0,gated=0,unpairedEight=0,pairedEight=0,slowOld=0,slowNew=0,edgeGated=0,edgePaired=0;
        for(auto sz:{U2{1,1},U2{2,7},U2{17,18},U2{127,65}})
        for(U half:{0u,1u}) for(U exposure:{0u,1u,2u})
        for(U mode=0;mode<7;++mode) for(U taps:{2u,7u,8u,9u,32u}) {
            U w=sz[0], height=sz[1], ow=half?(w+1)/2:w, oh=half?(height+1)/2:height;
            U n=ow*oh;
            *b[0].As<Params>()={{w,height,all%2?321u:17u,0},{0,exposure!=0,mode!=4,half},
                                 {1,12,float(taps),0},{float((w+31)/32),float((height+31)/32),exposure==2?.9f:0.f,0},{-12,18,0,0}};
            for(U y=0;y<height;++y)for(U x=0;x<w;++x){
                U i=y*w+x, r=i*2654435761u;
                color[i]={float(r%29)-2.f,float((r>>3)%43)*.25f,float((r>>9)%51)*.125f,float(i%11)/10.f};
                // Mode 0 = a flat moving surface; mode 1 = two silhouettes; mode 2 = mixed depths/motion;
                // mode 3 = values straddling the exact depth-rejection epsilon; mode 4 = blur disabled; mode 5 = slow camera, mode 6 = slow streak behind stationary silhouettes.
                depth[i]=mode==1 ? (x%13>4?.75f:0.f) : mode==2 ? float(r%27)/32.f :
                         mode==3 ? .25f+float(i%7)*.00001f : .5f;
                float dx=(mode==0) ? 7.f : (i%8==0 ? 0.f : float(int(r%73)-36));
                float dy=(mode==0) ? -2.f : (i%8==0 ? 0.f : float(int(r%29)-14));
                if(mode==5){ dx=1.75f;dy=-.9f; }
                if(mode==6){
                    bool foreground=(x%4u==0u || y%6u==0u);
                    depth[i]=foreground?.75f:.125f;
                    dx=foreground?0:1.875f;dy=foreground?0:-1.5f;
                }
                vel[i]={0,0,dx/w,dy/height};
            }
            std::vector<U4> reference;
            std::vector<U2> baseline,prior;
            for(U variant=0;variant<3;++variant){
                std::memset(out,0xcd,(n+guard)*sizeof(*out));std::memset(counts,0xcd,(n+guard)*sizeof(*counts));
                h.Dispatch({{ab[variant],(ow+7)/8}},(oh+7)/8);
                for(U j=n;j<n+guard;++j)
                    Require(out[j]==U4{0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu,0xcdcdcdcdu}&&
                            counts[j]==U2{0xcdcdcdcdu,0xcdcdcdcdu},"out-of-bounds write");
                if(!variant){reference.assign(out,out+n);baseline.assign(counts,counts+n);continue;}
                Require(std::equal(reference.begin(),reference.end(),out),"resolve RGBA changed");
                if(variant==1){prior.assign(counts,counts+n);continue;}
                for(U i=0;i<n;++i){
                    Require(baseline[i][0]==baseline[i][1] && prior[i][0]==baseline[i][0] && counts[i][0]<=prior[i][0] && counts[i][1]<=prior[i][1] && counts[i][1]<=counts[i][0],"unexpected reads");
                    if(mode==0) {Require(counts[i][0]>0 && counts[i][0]<=taps && counts[i][1]==0,"neighbor velocities read for flat moving surface");planar+=taps;}
                    if(mode==4) Require(counts[i]==U2{0,0},"disabled blur performed tap reads");
                    if(taps!=8)Require(counts[i]==prior[i],"nondefault sampling path changed its read counts");
                    if(taps==8){unpairedEight+=prior[i][0];pairedEight+=counts[i][0];}
                    if(taps==8 && mode==5){slowOld+=prior[i][0];slowNew+=counts[i][0];}
                    if(taps==8 && mode==6){edgeGated+=prior[i][1];edgePaired+=counts[i][1];}
                    gated+=prior[i][1];
                    readsOld+=baseline[i][1];readsNew+=counts[i][1];
                }
            }
            ++all;words+=4*n;
        }
        Require(slowNew*4<=slowOld*3 && edgeGated>edgePaired && edgePaired>0, "slow or fractional foreground fixtures missing");
        std::printf("Slow motion per-texture neighbor texels %llu -> %llu; stationary silhouette velocity reads %llu -> %llu.\n",
            (unsigned long long)slowOld,(unsigned long long)slowNew,(unsigned long long)edgeGated,(unsigned long long)edgePaired);
        Require(unpairedEight>pairedEight && gated>readsNew,"no paired load savings");
        std::printf("Default 8-tap neighbor color/depth texels each %llu -> %llu; previously gated neighboring velocity texels %llu -> %llu.\n",
             (unsigned long long)unpairedEight,(unsigned long long)pairedEight,(unsigned long long)gated,(unsigned long long)readsNew);
        Require(readsNew>0 && readsOld>readsNew && planar>0,"fixtures missed a depth path");
        std::printf("%llu cases, %llu matching RGBA words; neighboring motion texels %llu -> %llu (planar %llu -> 0).\n",
                    (unsigned long long)all,(unsigned long long)words,(unsigned long long)readsOld,
                    (unsigned long long)readsNew,(unsigned long long)planar);
    } catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

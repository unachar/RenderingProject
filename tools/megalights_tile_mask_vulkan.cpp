// Driven by test_megalights_tile_mask.py. Unmodified production TileSliceMask
// executes on sampled R32 depth; instrumentation is restricted to companion pipelines.
#include "harness.inc"
using U = uint32_t;
using F4 = std::array<float,4>;
using U4 = std::array<U,4>;
using U2 = std::array<U,2>;
#include "sampled_image.inc"

struct Grid {
    F4 worldToView[4], projection, depth, depth2;
    U4 grid, counts, screen, stochastic;
    F4 stochasticParams, viewToWorld[4], screenTrace;
    U4 sampleGrid, rtxdi;
};
static_assert(sizeof(Grid)==304);
constexpr U W=271,H=119,GX=(W+15)/16,GY=(H+15)/16,guard=8;
constexpr U2 poison{0xcdcdcdcdu,0xcdcdcdcdu};

int main() {
  try {
    Harness h; h.Init(); Require(h.HasWaveOperations(),"CPU ICD lacks subgroup arithmetic/ballot");
    Buffer constants, masks, counts;
    h.Alloc(constants,sizeof(Grid)); h.Bind(0,constants);
    h.Alloc(masks,(GX*GY+guard)*sizeof(U2)); h.Bind(2,masks);
    h.Alloc(counts,(GX*GY*256+guard)*sizeof(U2)); h.Bind(3,counts);
    const VkPipeline p[2][2]={{h.Compile("ref.spv","TileSliceMask"),h.Compile("ref-counts.spv","Count")},
                              {h.Compile("opt.spv","TileSliceMask"),h.Compile("opt-counts.spv","Count")}};
    uint64_t cases=0, words=0, logs[2]{}, atomics[2][2]{}, seenSky=0, seenGaps=0, seen31=0;
    // Perspective, reversed perspective, infinite reversed Z, both orthographic conventions.
    for (U camera=0;camera<5;++camera) for (U slices:{1u,8u,31u,32u}) {
        const bool ortho=camera>=3, reversed=camera==1 || camera==2 || camera==4;
        const float n=ortho?.125f:.015625f, f=2048.f, sliceFar=512.f;
        const float A=ortho?(reversed?-1.f:1.f)/(f-n):camera==2?0.f:(reversed?-n:f)/(f-n);
        const float B=ortho?(reversed?f:-n)/(f-n):camera==2?n:(reversed?1.f:-1.f)*f*n/(f-n);
        const float sky=reversed?0.f:1.f;
        Grid cb{};
        cb.depth={A,B,n,float(slices)/std::log(sliceFar/n)};
        cb.depth2={sky,f,0,0};
        for (U kind=0;kind<6;++kind) {
            std::vector<float> depths(W*H);
            Input image;
            image.Init(h,1,W,H,true,[&](U x,U y){
                const U tile=y/16*GX+x/16, hash=(x+17*y+29*tile+1)*2654435761u;
                float z=n;
                if(kind==0) { // Tile-constant: an error in even one slice cannot hide in its neighbors' OR.
                    const float jitter[7]={.998998f,.999f,.9999999f,1.f,1.0000001f,1.001f,1.001002f};
                    z=n*std::exp(float(tile % (slices+1))/cb.depth[3])*jitter[(tile/(slices+1))%7];
                } else if(kind==4) { // Non-contiguous low + high geometry and in-bounds far-plane clear.
                    z=(x%16<8)?2*n:sliceFar*1.6f;
                } else if(kind==5) {
                    // Some full tiles (and the padded last tile) are fully geometry, sky, or a single corner pixel.
                    z=tile%2==0?n*2:sliceFar*1.3f;
                } else {
                    z=n*std::exp(float(hash%65536)/65535.f*std::log(f/n));
                }
                float d=std::clamp(ortho?A*z+B:A+B/z,0.f,1.f);
                if (kind==1 || (kind==2 && hash%13u==0u) ||
                    (kind==5 && (tile%4==1 || (tile%4==3 && (x%16!=0 || y%16!=0))))) d=sky;
                depths[y*W+x]=d;return F4{d,0,0,0};
            });
            for (U2 dim:{U2{1,1},U2{16,16},U2{17,31},U2{W,H}})
              for(U vol=0;vol<2;++vol) {
                const U w=dim[0],ht=dim[1],gx=(w+15)/16,gy=(ht+15)/16,k=gx*gy;
                cb.screen={w,ht,(gx+3)/4,(gy+3)/4};
                cb.grid={gx,gy,slices,1u|(ortho?1u<<18:0u)|(vol?1u<<16:0u)};
                *constants.As<Grid>()=cb;
                std::vector<U> tileHasSky(k),tileHasGeometry(k);
                U pixels=0;
                for(U y=0;y<ht;++y)for(U x=0;x<w;++x) {
                    const U t=y/16*gx+x/16;
                    if(depths[y*W+x]==sky)tileHasSky[t]=1;
                    else {tileHasGeometry[t]=1;++pixels;}
                }
                std::vector<U2> baseline;uint64_t passAtomics[2]{};
                for(U v=0;v<2;++v)for(U c=0;c<2;++c) {
                    auto* out=masks.As<U2>(); auto* ct=counts.As<U2>();
                    std::fill(out,out+k+guard,poison);
                    if(c)std::fill(ct,ct+k*256+guard,poison);
                    h.Dispatch({{p[v][c],gx}},gy);
                    if(v==0 && c==0)baseline.assign(out,out+k);
                    else Require(std::equal(baseline.begin(),baseline.end(),out),
                                 "mismatch camera/scene/slices "+std::to_string(camera)+"/"+
                                 std::to_string(kind)+"/"+std::to_string(slices));
                    Require(std::all_of(out+k,out+k+guard,[](U2 a){return a==poison;}),"tile output overrun");
                    if(c) {
                        uint64_t s=0,a=0;
                        for(U i=0;i<k*256;++i){s+=ct[i][0];a+=ct[i][1];}
                        Require(s==uint64_t(pixels)*(v?2:3),"log evaluations do not track geometry");
                        Require(std::all_of(ct+k*256,ct+k*256+guard,[](U2 a){return a==poison;}),"counter overrun");
                        logs[v]+=s;atomics[vol][v]+=a;passAtomics[v]=a;
                    }
                }
                Require(vol?passAtomics[1]<=passAtomics[0]:passAtomics[1]*2==passAtomics[0],
                        "redundant shared atomics");
                for (U t=0;t<k;++t) {
                    const U tile=baseline[t][0],geometry=baseline[t][1];
                    Require((geometry!=0)==bool(tileHasGeometry[t]),"in-bounds geometry classification");
                    U expanded=geometry;
                    for(U shift:{1u,2u,4u,8u,16u}) expanded|=expanded>>shift;
                    Require(tile==(!vol?geometry:tileHasSky[t]?~0u:expanded),"sky/prefix/occupancy contract");
                    seenGaps+=expanded!=geometry && (geometry&1) && geometry>1;
                    seen31+=(geometry>>31)!=0;seenSky+=tileHasSky[t];
                }
                ++cases;words+=2*k;
            }
        }
    }
    Require(seenSky && seenGaps && seen31,"missing adversarial mask patterns");
    std::printf("%llu cases, %llu mask words bit-identical. Slice logs %llu -> %llu. Shared atomics "
                "nonvolumetric %llu -> %llu, volumetric %llu -> %llu.\n",
                (unsigned long long)cases,(unsigned long long)words,(unsigned long long)logs[0],(unsigned long long)logs[1],
                (unsigned long long)atomics[0][0],(unsigned long long)atomics[0][1],
                (unsigned long long)atomics[1][0],(unsigned long long)atomics[1][1]);
    return 0;
  } catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what());return 1; }
}

// Execute the original eligibility predicate and its producer-certified equivalent on real packed records.
#include "harness.inc"
#include "rendering/gpuscene/visibilitymaterialrate.h"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;
struct Packed {
    struct Float4 {float x{},y{},z{},w{};} AssetSurface,AssetParallax;
    struct Uint4 {U x{},y{},z{},w{};} AssetTextures;
    struct Noise {U Width{};} AssetNoise[3];
};
static_assert(sizeof(float)==4);
static U mix(U x){x^=x>>16;x*=0x846ca68bu;x^=x>>16;return x;}
int main(){
    Harness h;h.Init(); constexpr U n=4096,stride=800;
    Buffer cb,mat,out;h.Alloc(cb,16);h.Bind(0,cb);h.Alloc(mat,n*stride*4);h.Bind(1,mat);
    h.Alloc(out,16*n*4);h.Bind(3,out);
    auto a=h.Compile("before.spv","main"),b=h.Compile("after.spv","main");
    U* records=mat.As<U>();U* output=out.As<U>();
    uint64_t yes=0,no=0,legacy=0,invalid=0,checked=0;
    for(U pass=0;pass<42;++pass){
        for(U i=0;i<n;++i){
            U rnd=mix(i+pass*619u),key=i%23;U* r=records+i*stride;
            auto f=[&](U j,float v){r[j]=std::bit_cast<U>(v);};
            auto vec=[&](U offset){return 16+offset*4;};
            Packed p{};p.AssetSurface.z=key==0?.5f:key==1?std::nextafter(.5f,1.f):key==2?std::nextafter(.5f,0.f):
                           ((rnd&1)?1.f:0.f);
            p.AssetParallax.x=(rnd&4)?0.2f:0.f;
            p.AssetParallax.z=(rnd&8)?-1.f:16.f;
            U flags=(rnd>>16)&~1u, normal=~0u;
            p.AssetTextures.x=512;p.AssetTextures.y=~0u;p.AssetTextures.z=512;
            p.AssetTextures.w=(rnd&0xFC00FFFFu);
            if(key==4)flags|=1u;
            if(key==5)normal=(rnd>>12)%512;
            if(key==6)p.AssetTextures.x=511;
            if(key==7)p.AssetTextures.y=0;
            if(key==8)p.AssetTextures.z=1;
            if(key==9||key==10)p.AssetTextures.w|=1u<<16;
            if(key==11||key==12||key==13)p.AssetNoise[key-11].Width=1u<<(rnd&31);
            if(key==14)p.AssetParallax.x=std::bit_cast<float>(0x80000000u);
            if(key==15)p.AssetParallax.z=std::bit_cast<float>(0x80000000u);
            if(key==16)p.AssetParallax.z=std::bit_cast<float>(0x80000001u);
            if(key==17)p.AssetParallax.x=std::bit_cast<float>(1u);
            if(key==18)p.AssetSurface.z=std::bit_cast<float>(0x7fc00001u);
            if(key==19)p.AssetParallax.x=std::bit_cast<float>(0x7f800000u);
            U tag=VisibilityMaterialRate::Classify(flags,normal,p);
            if(key>=16&&key<=19){Require(tag==0,"unstable float must use original GPU comparison");++invalid;}
            if(key==20||key==21){tag=key==20?0u:0xdeadbeefu;++legacy;}
            r[9]=normal;r[10]=flags;r[15]=tag;
            f(vec(147)+2,p.AssetSurface.z);
            r[vec(149)]=p.AssetTextures.x;r[vec(149)+1]=p.AssetTextures.y;
            r[vec(149)+2]=p.AssetTextures.z;r[vec(149)+3]=p.AssetTextures.w;
            f(vec(150),p.AssetParallax.x);f(vec(150)+2,p.AssetParallax.z);
            for(U c=0;c<3;++c)r[vec(151+13*c)]=p.AssetNoise[c].Width;
        }
        *cb.As<U4>()={n,0,0,0};h.Dispatch({{a,n/64}});
        std::vector<U> orig(output,output+n);
        h.Dispatch({{b,n/64}});
        for(U i=0;i<n;++i){
            Require(output[i]==orig[i],"cached/legacy GPU decision mismatch");
            U t=records[i*stride+15];if(t==1||t==2)Require((t==2)==(orig[i]!=0),"CPU writer disagrees with old shader");
            (orig[i]?yes:no)++;++checked;
        }
    }
    Require(yes && no && invalid && legacy,"missing eligibility witnesses");
    printf("%llu material decisions: allowed %llu, per-pixel %llu, forced legacy/reserved %llu, unstable float fallback %llu; CPU/old GPU/new GPU matched\n",
        (unsigned long long)checked,(unsigned long long)yes,(unsigned long long)no,(unsigned long long)legacy,(unsigned long long)invalid);
    if(std::getenv("VISIBILITY_MATERIAL_RATE_BENCH")) {
        constexpr U pixels=n*16,g=pixels/64;
        // Known current records, rather than the special-float/legacy stress mix above.
        for(U i=0;i<n;++i){
            U* r=records+i*stride; r[9]=~0u; r[10]=i&1; r[15]=(i&1)?1u:2u;
            r[16+147*4+2]=0;r[16+149*4+3]=0;
            for(U c=0;c<3;++c)r[16+(151+13*c)*4]=0;
        }
        for(U mode=1;mode<=2;++mode){
            *cb.As<U4>()={pixels,mode,n,19};h.Dispatch({{a,g}});std::vector<U> ref(output,output+pixels);h.Dispatch({{b,g}});
            Require(std::memcmp(ref.data(),output,pixels*4)==0,"benchmark payload mismatch");
            std::vector<double> ms[2],ratios;
            for(U i=0;i<29;++i)for(U j=0;j<2;++j){
                U v=(i+j)&1u;auto p=v?b:a;auto start=std::chrono::steady_clock::now();
                h.Dispatch({{p,g},{p,g},{p,g},{p,g}});
                if(i>=6)ms[v].push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/4);
            }
            for(U i=0;i<ms[0].size();++i)ratios.push_back(ms[1][i]/ms[0][i]);
            for(auto& samples:ms)std::sort(samples.begin(),samples.end());
            std::sort(ratios.begin(),ratios.end());
            printf("software eligibility only, %u pixel quads, %s material order, 23 paired medians %.4f -> %.4f ms (ratio %.3f)\n",
                   pixels,mode==1?"coherent":"scrambled",ms[0][11],ms[1][11],ratios[11]);
        }
    }
}

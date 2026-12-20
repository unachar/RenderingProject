/*
Actual Vulkan compute dispatch of the production optical path, with fixed
camera projection (not a CloudRaymarchPS lighting or an engine render).
Optional CLOUD_GAUSSIAN_DUMP=1 writes three matched pure/noise frame pairs
(R=opacity, G=path mass, B=centroid depth, A=transmission) in the scratch dir.
From the repository root:

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
scratch=$(mktemp -d)
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > software_harness.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "${VULKAN_INCLUDE:-/usr/include}" -I "$scratch" -I "$root/source" "$root/tools/test_cloud_gaussian4d_vulkan.cpp" -l:libvulkan.so.1 -o test
"$compiler" -E main -T cs_6_0 -O3 -WX -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-bind-register b9 0 0 0 -fvk-bind-register u0 0 4 0 -fvk-bind-register t31 0 31 0 -fvk-bind-register t32 0 32 0 -fvk-bind-register s3 0 33 0 -I "$root/shader/hlsl" "$root/tools/cloud_gaussian4d_fixture.hlsl" -Fo cloud4d_preview.spv
./test
*/
#include "software_harness.inc"

int main(){
    try {
        Harness h;
        h.Init();
        constexpr uint32_t W=400,H=224,n=2*W*H;
        Buffer cb, out;
        h.Alloc(cb,480);
        float* p=cb.As<float>();
        p[0]=20; p[1]=40; p[2]=0.55f; p[3]=1;
        p[4]=0.006f; p[5]=0.04f; p[7]=0.12f;
        cb.As<uint32_t>()[19]=1;
        p[116]=1; p[118]=1600; p[119]=1337;
        h.Alloc(out,16*n);
        h.Bind(0,cb);
        h.Bind(4,out);
        const auto shader=h.Compile("cloud4d_preview.spv","main");
        struct Pixel { float opacity, mass, depth, transmission; };
        static_assert(sizeof(Pixel)==16);
        using Frame=std::vector<Pixel>;
        auto render=[&](int clock,float erosion,float receiver){
            p[6]=erosion; p[24]=receiver; p[117]=float(clock);
            h.Dispatch({{shader,(n+63)/64}});
            Frame pic(n);
            std::memcpy(pic.data(),out.data,n*sizeof(Pixel));
            for(const auto& v:pic){
                Require(std::isfinite(v.mass)&&v.mass>=0,"negative/nonfinite path integral");
                Require(std::isfinite(v.depth),"nonfinite centroid");
                Require(v.mass==0 || (v.depth>=0 && v.depth<=receiver),"centroid behind receiver");
                Require(v.opacity>=0 && v.opacity<=1 && v.transmission>=0 && v.transmission<=1,"invalid optical result");
                Require(std::abs(v.opacity+std::expm1(-double(p[7])*v.mass))<5e-6,"opacity disagrees with path mass");
                Require(std::abs(v.opacity+v.transmission-1)<5e-6,"opacity and transmission disagree");
            }
            return pic;
        };
        auto compare=[&](const Frame& pure,const Frame& noisy,bool bothViews){
            std::array<uint32_t,2> changed{};
            float minRatio=1,maxRatio=0;
            for(uint32_t i=0;i<n;++i){
                const Pixel a=pure[i], b=noisy[i];
                // Different arithmetic implementations can differ by floating-point rounding.
                Require(b.mass<=a.mass+2e-6f*(1+a.mass),"erosion added mass");
                Require(b.opacity<=a.opacity+2e-6f,"erosion increased opacity");
                if(a.mass==0) Require(b.mass==0 && b.opacity==0,"noise created cloud outside Gaussian support");
                if(a.mass>.05f){
                    const float ratio=b.mass/a.mass;
                    minRatio=std::min(minRatio,ratio); maxRatio=std::max(maxRatio,ratio);
                    changed[i/(W*H)]+=a.opacity-b.opacity>0.001f;
                }
            }
            Require(changed[1]>100 && (!bothViews || changed[0]>100),"noise did not alter same-camera cloud opacity");
            Require(maxRatio-minRatio>.05f,"noise looks like a single opacity multiplier");
            std::printf("same-camera erosion: [%u, %u] pixel opacities decreased by >0.001; retained mass ratio [%.3f, %.3f]\n",
                        changed[0],changed[1],minRatio,maxRatio);
        };
        auto save=[&](const Frame& img,int t,bool noisy){
            if(!std::getenv("CLOUD_GAUSSIAN_DUMP")) return;
            std::string name=noisy ? "opacity-noise-" : "opacity-";
            std::ofstream file(name+std::to_string(t)+".bin",std::ios::binary);
            file.write(reinterpret_cast<const char*>(img.data()),n*sizeof(Pixel));
            Require(file.good(),"write diagnostic output");
        };
        Frame pureZero,noiseZero;
        for(int clock:{0,32,64,128}){
            auto pure=render(clock,0,2000);
            auto noisy=render(clock,1,2000);
            compare(pure,noisy,true);
            if(clock==0){ pureZero=pure; noiseZero=noisy; }
            else {
                bool samePure=std::memcmp(pureZero.data(),pure.data(),n*sizeof(Pixel))==0;
                bool sameNoise=std::memcmp(noiseZero.data(),noisy.data(),n*sizeof(Pixel))==0;
                Require(samePure==(clock==128) && sameNoise==(clock==128),"motion or 128 s wrap changed");
            }
            std::printf("t=%3d s, pure / noise verified in both views\n",clock);
            if(clock!=128){ save(pure,clock,false); save(noisy,clock,true); }
        }
        auto half=render(0,0.5f,2000);
        for(uint32_t i=0;i<n;++i){
            Require(half[i].mass<=pureZero[i].mass+2e-6f*(1+pureZero[i].mass) &&
                    half[i].mass+2e-6f*(1+half[i].mass)>=noiseZero[i].mass,"erosion strength is not monotone");
        }
        // Check that both artist-facing spatial scales affect the rendered field,
        // not just its shadow or a disconnected density preview.
        for(size_t channel:{4u,5u}){
            const float authored=p[channel];
            p[channel]=authored*0.25f;
            auto retuned=render(0,1,2000);
            p[channel]=authored;
            uint32_t changed=0;
            for(uint32_t i=0;i<n;++i) changed+=std::abs(noiseZero[i].opacity-retuned[i].opacity)>.0001f;
            Require(changed>100,"spatial scale did not affect the optical path");
            std::printf("%s scale: %u samples changed opacity by >0.0001\n",channel==4u ? "base" : "detail",changed);
        }
        // Orthographic camera at y=200: cloud is inside [160,180] along the downward ray.
        auto pureClipped=render(32,0,170);
        auto noiseClipped=render(32,1,170);
        compare(pureClipped,noiseClipped,false);
        uint32_t frontHits=0;
        for(uint32_t i=W*H;i<n;++i){
            const auto& v=noiseClipped[i];
            if(v.mass>.05f){ Require(v.depth>=160 && v.depth<=170,"partially clipped centroid outside near slab"); ++frontHits; }
        }
        Require(frontHits>100,"partial receiver test has no front cloud");
        for(float erosion:{0.f,1.f}){
            const auto foreground=render(32,erosion,2);
            for(const auto& v:foreground)
                Require(v.mass==0 && v.opacity==0 && v.transmission==1,"cloud leaked behind receiver");
        }
        std::printf("128 s wrap bit-exact in both modes. Partial receiver: %u visible overhead samples; foreground: %u rays clear in each mode.\n",frontHits,n);
        return 0;
    }
    catch(std::exception const& e){ std::fprintf(stderr,"%s\n",e.what()); return 1; }
}

/*
Actual Vulkan compute dispatch of the production optical path, with fixed
camera projection (not a CloudRaymarchPS lighting or an engine render).
Optional CLOUD_GAUSSIAN_DUMP=1 writes the first three frames in the scratch dir.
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
        h.Alloc(cb, 480);
        float* p=cb.As<float>();
        p[0]=20; p[1]=40; p[2]=0.55f; p[3]=1;
        p[7]=0.12f;
        cb.As<uint32_t>()[19]=1;
        p[24]=2000;
        p[116]=1; p[118]=1600; p[119]=1337;
        h.Alloc(out, 16*n);
        h.Bind(0,cb);
        h.Bind(4,out);
        auto shader=h.Compile("cloud4d_preview.spv","main");
        std::vector<float> wrap;
        unsigned different=0;
        for(int clock:{0,32,64,128}){
            p[117]=float(clock);
            h.Dispatch({{shader,(n+63)/64}});
            auto* pic=out.As<float>();
            double sum[2]={}; unsigned visible[2]={};
            for(uint32_t i=0;i<n;++i){
                Require(std::isfinite(pic[4*i])&&pic[4*i]>=0&&pic[4*i]<=1,"opacity outside [0,1]");
                Require(std::isfinite(pic[4*i+1])&&pic[4*i+1]>=0,"negative/nonfinite path length");
                Require(pic[4*i]<=0 || (pic[4*i+2]>=0 && pic[4*i+2]<=2000),"centroid beyond trace distance");
                sum[i/(W*H)]+=pic[4*i]; visible[i/(W*H)]+=pic[4*i]>.05f;
            }
            if(!clock) wrap.assign(pic,pic+4*n);
            if(clock==32 || clock==64)
                different+=std::memcmp(wrap.data(),pic,16*n)!=0;
            if(clock==128){
                Require(std::memcmp(wrap.data(),pic,16*n)==0,"128 s output changed");
                puts("0 s / 128 s are bit-exact.");
                continue;
            }
            Require(visible[0]>0 && visible[1]>0,"expected visible clouds");
            std::printf("t=%3d s: [%6u, %6u] visible pixels; mean opacity [%g, %g]\n",clock,visible[0],visible[1],sum[0]/(W*H),sum[1]/(W*H));
            if(std::getenv("CLOUD_GAUSSIAN_DUMP")){
                std::ofstream file("opacity-"+std::to_string(clock)+".bin",std::ios::binary);
                file.write(reinterpret_cast<const char*>(out.data),16*n);
                Require(file.good(),"write diagnostic output");
            }
        }
        Require(different==2,"advancing time did not change both snapshots");
        p[24]=2; // Receiver too close to reach even the deepest camera ray.
        p[117]=32;
        h.Dispatch({{shader,(n+63)/64}});
        const auto* clipped=out.As<float>();
        for(uint32_t i=0;i<n;++i)
            Require(clipped[4*i]==0 && clipped[4*i+1]==0,"cloud leaked behind receiver");
        std::puts("Receiver-depth clip: 179200 pixels clear.");
        return 0;
    }
    catch(std::exception const& e){ std::fprintf(stderr,"%s\n",e.what()); return 1; }
}

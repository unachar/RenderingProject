/*
Actual light-list CS. Compare every output word (including untouched tails) to
an independent CPU builder. To compare a second SPIR-V built from a reference
HLSL, pass LIGHT_TILE_REFERENCE=/absolute/path/to/reference.hlsl.
Linux, from the repository root with DXC and a Vulkan 1.2 CPU device:

set -eu
root=$PWD
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^using V3 =/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > software_harness.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "${VULKAN_INCLUDE:-/usr/include}" -I "$scratch" -I "$root/source" "$root/tools/test_light_tile_direct_vulkan.cpp" -l:libvulkan.so.1 -o test
compiler=${DXC:-dxc}
src="$root/shader/hlsl/LightInstanceBuilderCS.hlsl"
compile_spv() { "$compiler" -E main -T cs_6_0 -WX -O3 -spirv -fspv-target-env=vulkan1.2 -fvk-b-shift 0 0 -fvk-t-shift 1 0 -fvk-u-shift 2 0 "$1" -Fo "$2"; }
"$compiler" -E main -T cs_6_0 -WX -O3 "$src" -Fo shader.dxil -Fc shader.ll
compile_spv "$src" candidate.spv
if [ -n "${LIGHT_TILE_REFERENCE:-}" ]; then compile_spv "$LIGHT_TILE_REFERENCE" reference.spv; fi
./test
*/

#include "software_harness.inc"
#include <random>
#include <chrono>
#include <cstdlib>

namespace {
using U = uint32_t;
struct Light { U x0, y0, x1, y1, id, begin, end, volume; };
struct Params { U n, w, h, budget, mode, volumes, stride, padding; };
static_assert(sizeof(Light) == 32 && sizeof(Params) == 32);
constexpr U Empty = ~0u, Guard = 0xc5c5c5c5u, Tiles = 120 * 68, VolumeCapacity = 160;
using Vec = std::vector<U>;

void Check(const Vec& expected, Buffer& actual, const char* field) {
    const auto* output = actual.As<U>();
    const auto mismatch = std::mismatch(expected.begin(), expected.end(), output);
    if (mismatch.first != expected.end())
        throw std::runtime_error(std::string(field) + " differs at word " +
                                 std::to_string(mismatch.first - expected.begin()));
}
}

int main() {
    try {
        Harness h; h.Init();
        Buffer cb, input, tiles, volumes, count;
        h.Alloc(cb, sizeof(Params));
        h.Alloc(input, sizeof(Light) * 160);
        h.Alloc(tiles, sizeof(U) * (Tiles * 8 + 16));
        h.Alloc(volumes, sizeof(U) * (VolumeCapacity + 16));
        h.Alloc(count, sizeof(U) * 16);
        h.Bind(0, cb); h.Bind(1, input); h.Bind(2, tiles); h.Bind(3, volumes); h.Bind(4, count);
        std::vector<VkPipeline> programs{h.Compile("candidate.spv", "main")};
        if (std::ifstream("reference.spv").good()) programs.push_back(h.Compile("reference.spv", "main"));
        std::mt19937 rng(721334);
        const auto pick = [&](U limit) { return U(rng() % limit); };
        size_t cases = 0, outputWords = 0;
        const auto run = [&](const Params& p, bool dense) {
            *cb.As<Params>() = p;
            auto* lights = input.As<Light>();
            for (U i=0; i<160; ++i) {
                U x0 = pick(p.w), y0 = pick(p.h);
                // Mix both categories, disabled/unsupported ranges and lights with no volume contribution.
                U begin = U(i % 8 < 5 ? 0 : 5);
                U end = i % 9 == 1 ? begin : (begin ? 8u : 5u);
                if (i % 13 == 7) end = 15;
                lights[i] = {x0, y0, x0 + pick(15), y0 + pick(12), 2000u+i, begin, end, pick(3)};
                if (dense || i % 14 == 0) {
                    lights[i].x0=lights[i].y0=0; lights[i].x1=p.w-1; lights[i].y1=p.h-1;
                }
            }
            U tileWords=p.w*p.h*p.stride;
            Vec tileOut(tileWords + 16, Guard), volOut(VolumeCapacity + 16, Guard), counts(16, Guard);
            // In clear mode the host dispatch must cover both output ranges. In build mode it covers tiles.
            U groups = (std::max(p.mode ? p.w*p.h : std::max(tileWords,p.volumes),1u)+63)/64;
            if (!p.mode) {
                std::fill_n(tileOut.begin(), tileWords, Empty);
                std::fill_n(volOut.begin(), p.volumes, Empty);
                counts[0]=0;
            } else {
                const U n=std::min(p.n,160u), cap=std::min(p.stride,8u);
                counts[0]=0;
                for (U i=0; i<n && counts[0]<p.volumes; ++i)
                    if (lights[i].volume) volOut[counts[0]++]=lights[i].id;
                std::fill(volOut.begin()+counts[0], volOut.begin()+p.volumes, Empty);
                for (U y=0;y<p.h;++y) for(U x=0;x<p.w;++x) {
                    Vec selected;
                    U filled[2]{};
                    for(U i=0; i<n && selected.size()<std::min(p.budget,cap); ++i) {
                        const auto& l=lights[i];
                        const U end=std::min(cap,l.end), category=U(l.begin!=0);
                        if (l.begin>=end || filled[category]>=end-l.begin) continue;
                        if (x<l.x0 || x>l.x1 || y<l.y0 || y>l.y1) continue;
                        selected.push_back(l.id);
                        ++filled[category];
                    }
                    if(selected.size()<p.stride) selected.push_back(Empty);
                    std::copy(selected.begin(), selected.end(), tileOut.begin()+(y*p.w+x)*p.stride);
                }
            }
            for(const auto program : programs) {
                std::fill_n(tiles.As<U>(),tileOut.size(),Guard);
                std::fill_n(volumes.As<U>(),volOut.size(),Guard);
                std::fill_n(count.As<U>(),counts.size(),Guard);
                h.Dispatch({{program,groups}});
                Check(tileOut, tiles, "tile indices"); Check(volOut, volumes, "volume list"); Check(counts, count, "counter");
                outputWords+=tileOut.size()+volOut.size()+counts.size();
            }
            ++cases;
        };
        for(U w:{1u,63u,64u,65u,129u}) for(U budget:{0u,1u,5u,8u,15u})
            for(U n:{0u,1u,65u,160u,177u}) for(bool dense:{false,true})
                run({n,w,2,budget,1,n%3==0?0u:160u,8,0},dense);
        for(U stride:{0u,1u,3u,8u}) for(U n:{0u,17u,160u}) for(U mode:{0u,1u})
            run({n,17,5,6,mode,17,stride,0},false);
        for(U i=0;i<75;++i)
            run({pick(188),1+pick(120),1+pick(12),pick(12),1,pick(161),pick(9),0}, false);
        for(U budget:{0u,8u}) run({160,120,68,budget,1,160,8,0},false);
        std::printf("%zu light-list cases; %zu output words matched for %zu shader(s).\n",cases,outputWords,programs.size());
        // Optional software-dispatch diagnostic; not a native GPU timing or a frame-time estimate.
        if(std::getenv("LIGHT_TILE_BENCH") && programs.size()==2) {
            for(U fixture=0;fixture<3;++fixture) {
                run({160,120,68,fixture?8u:0u,1,160,8,0},fixture==1);
                std::array<std::vector<double>,2> times;
                for(U i=0;i<12;++i) for(U j=0;j<2;++j) {
                    const U which=(i+j)%2;
                    auto start=std::chrono::steady_clock::now();
                    h.Dispatch({{programs[which],(Tiles+63)/64}});
                    auto end=std::chrono::steady_clock::now();
                    if(i>=2) times[which].push_back(std::chrono::duration<double,std::micro>(end-start).count());
                }
                for(auto& v:times)std::sort(v.begin(),v.end());
                std::printf("software fixture=%u, median submit+wait us: reference %.1f, candidate %.1f\n",fixture,times[1][5],times[0][5]);
            }
        }
    } catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    return 0;
}

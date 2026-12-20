"""Compile the production RebuildLightCache selection against a full-sort reference; no GPU needed.

Run: python tools/test_shadow_light_selection.py [--bench]
"""
import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>
using namespace std;
using UINT = unsigned;
using EntityID = uint32_t;
constexpr auto g_kINVALID_ENTITY = UINT32_MAX;
enum class LightType { Point, Directional, Spot, Capsule, Rect };
enum class LightRenderMode { Physical, Other };
enum class ShadowMapMethod { Standard, VirtualShadowMap };
struct XMFLOAT3 { float x{}, y{}, z{}; };
struct LightComponent {
    EntityID Id{g_kINVALID_ENTITY}, Camera{3};
    LightRenderMode RenderMode{LightRenderMode::Physical};
    LightType Type{LightType::Point};
    bool Active{true}, CastShadow{true};
    float Range{};
    bool IsActiveForCamera(EntityID shot) const { return Active && Camera == shot; }
};
struct TransformComponent { XMFLOAT3 Position{}; };
struct RuntimeLightState { LightComponent Component{}; XMFLOAT3 Position{}; bool HasLight{}; };
vector<LightComponent> lights;
vector<TransformComponent> transforms;
vector<EntityID> order;
struct Counts { unsigned LightReads{}, TransformReads{}, WeightCalls{}, ShadowMapsSkipped{}; } counts;
namespace RendererState { constexpr UINT g_kMAX_SHADOW_LIGHTS = 8; }
namespace Raytracing { bool raster; bool NeedsRasterShadowMaps() { return raster; } }
namespace RendererSettings {
    UINT budget;
    UINT GetShadowLightBudget() { return budget; }
    ShadowMapMethod GetShadowMapMethod() { return ShadowMapMethod::Standard; }
}
namespace Camera { EntityID GetCameraEntity() { return 3; } }
XMFLOAT3 camera{};
XMFLOAT3 GetActiveCameraPosition() { return camera; }
namespace World { template<class... T> const auto& GetView() { return order; } }
namespace ComponentManager {
    template<class T> const T& GetComponentUnchecked(EntityID e) {
        if constexpr (is_same_v<T, LightComponent>) { ++counts.LightReads; return lights[e]; }
        else { ++counts.TransformReads; return transforms[e]; }
    }
}
float LightInfluenceRadius(const LightComponent& l) { return max(l.Range, 0.01f); }
namespace RenderCulling {
    float LightWeight(const XMFLOAT3& p, float radius, bool) {
        ++counts.WeightCalls;
        return p.x < -radius ? 0.f : 1.f;
    }
    auto& MutableStats() { return counts; }
}
struct Result {
    EntityID any{g_kINVALID_ENTITY}, dir{g_kINVALID_ENTITY}, local{g_kINVALID_ENTITY};
    UINT count{}, skipped{}, culls{};
    bool dirShadow{};
    array<EntityID, RendererState::g_kMAX_SHADOW_LIGHTS> ids{};
    bool operator==(const Result&) const = default;
};
Result production() {
    RuntimeLightState g_CachedDirectionalLight{}, g_CachedAnyLight{}, g_CachedShadowLight{};
    @COLLECT@
    Result r;
    auto pack = [](const RuntimeLightState& light) {
        if (!light.HasLight) return g_kINVALID_ENTITY;
        const auto id = light.Component.Id;
        const auto pos = transforms.at(id).Position;
        const auto same = [](float a, float b) { return a == b || (isnan(a) && isnan(b)); };
        if (!(same(light.Position.x,pos.x) && same(light.Position.y,pos.y) && same(light.Position.z,pos.z)))
            abort();
        return id;
    };
    r.dir = pack(g_CachedDirectionalLight); r.any = pack(g_CachedAnyLight); r.local = pack(g_CachedShadowLight);
    r.dirShadow = hasDirectionalCandidate; r.count = candidateCount;
    r.skipped = counts.ShadowMapsSkipped; r.culls = counts.WeightCalls;
    for (UINT i=0; i<r.count; ++i) r.ids[i] = candidates[i].second;
    return r;
}
Result reference() {
    static vector<pair<float, EntityID>> sorted;
    sorted.clear();
    for (const auto id : order) {
        const auto& l = ComponentManager::GetComponentUnchecked<LightComponent>(id);
        if (!l.IsActiveForCamera(Camera::GetCameraEntity()) || l.Type == LightType::Capsule ||
            l.RenderMode != LightRenderMode::Physical) continue;
        const auto& p = ComponentManager::GetComponentUnchecked<TransformComponent>(id).Position;
        const float dx=p.x-camera.x, dy=p.y-camera.y, dz=p.z-camera.z;
        float key=dx*dx+dy*dy+dz*dz;
        if (l.Type == LightType::Directional) key=-1;
        else if (l.Range>0 && key>l.Range*l.Range) key+=1.0e12f;
        // std::sort has no specified order for NaN keys. Impose the production last-place convention.
        if (isnan(key)) key=numeric_limits<float>::infinity();
        sorted.emplace_back(key,id);
    }
    sort(sorted.begin(), sorted.end());
    Result r;
    for (const auto& [key, id] : sorted) {
        const auto& l=ComponentManager::GetComponentUnchecked<LightComponent>(id);
        const auto& p=ComponentManager::GetComponentUnchecked<TransformComponent>(id).Position;
        const bool dir=l.Type==LightType::Directional;
        if (r.any==g_kINVALID_ENTITY) r.any=id;
        if (dir && r.dir==g_kINVALID_ENTITY) r.dir=id;
        if (!dir && r.local==g_kINVALID_ENTITY) r.local=id;
        if (!Raytracing::raster || !l.CastShadow) continue;
        if (!dir && RenderCulling::LightWeight(p, LightInfluenceRadius(l),false)<=0) {
            ++counts.ShadowMapsSkipped; continue;
        }
        if (r.count<min(RendererSettings::budget, RendererState::g_kMAX_SHADOW_LIGHTS)) {
            r.ids[r.count++]=id; r.dirShadow|=dir;
        }
    }
    if (r.local==g_kINVALID_ENTITY) r.local=r.dir;
    r.skipped=counts.ShadowMapsSkipped; r.culls=counts.WeightCalls;
    return r;
}
mt19937 rng(23450801);
void makeScene(UINT n, UINT mode) {
    lights.assign(n, {}); transforms.assign(n, {}); order.clear();
    for (UINT i=0; i<n; ++i) {
        auto& l=lights[i]; l.Id=i; order.push_back(i);
        if (mode>=2) {
            l.Type=static_cast<LightType>(rng()%5);
            l.Active=(rng()%11)!=0; l.Camera=rng()%6 ? 3 : 2;
            l.RenderMode=(rng()%9) ? LightRenderMode::Physical : LightRenderMode::Other;
            l.CastShadow=(rng()%4)!=0;
        } else if (mode==1) l.Type=LightType::Directional;
        l.Range=float(int(rng()%13)-2);
        auto sample=[](){return float(int(rng()%32)-16);};
        auto& p=transforms[i].Position;
        p={sample(),sample(),sample()};
        if (mode==3 && i%13==0) p.x=numeric_limits<float>::infinity();
        if (mode==3 && i%17==0) p.x=numeric_limits<float>::quiet_NaN();
        if (mode==3 && i%19==0) p.y=numeric_limits<float>::max();
        if (mode==4) p={-0.0f, 2.0f, 0.0f}; // All distance ties, independent of dense order.
    }
    shuffle(order.begin(), order.end(),rng);
}
unsigned cases=0;
void check() {
    counts={}; const auto old=reference(); counts={}; const auto now=production();
    if (!(old==now)) {
        fprintf(stderr,"mismatch case=%u n=%zu budget=%u raster=%u\n",cases,order.size(),
                RendererSettings::budget,unsigned(Raytracing::raster)); abort();
    }
    ++cases;
}
uint64_t sink=0;
void bench() {
    constexpr unsigned n=2000;
    makeScene(n,0);
    camera={}; RendererSettings::budget=8;
    for (const bool raster : {false,true}) {
        Raytracing::raster=raster;
        array<vector<double>, 2> samples;
        array<Counts,2> work;
        for(int pass=-8;pass<129; ++pass) {
            // Alternate order so neither path consistently gets the first measurement.
            for(int j=0; j<2; ++j) {
                const int k=j ^ ((pass+8)&1);
                counts={}; auto start=chrono::steady_clock::now();
                auto result=k ? production() : reference();
                auto end=chrono::steady_clock::now();
                sink+=result.count+result.skipped+result.any+result.ids[0];
                if(pass>=0) samples[k].push_back(chrono::duration<double,micro>(end-start).count());
                work[k]=counts;
            }
        }
        for(auto& s:samples) sort(s.begin(),s.end());
        printf("2000 lights / raster=%d: full-sort %.2f us -> bounded %.2f us (CPU fixture median); "
               "ECS reads %u -> %u; shadow tests %u -> %u\n",int(raster),samples[0][64],samples[1][64],
               work[0].LightReads+work[0].TransformReads,work[1].LightReads+work[1].TransformReads,
               work[0].WeightCalls,work[1].WeightCalls);
    }
}
int main(int argc, char**) {
    for (const unsigned n : {0u,1u,2u,7u,8u,9u,24u,129u,2000u}) {
        for (unsigned mode=0; mode<5; ++mode) {
            makeScene(n,mode);
            for(int orderType=0;orderType<3;++orderType) {
                if(orderType==1) sort(order.begin(),order.end());
                if(orderType==2) reverse(order.begin(),order.end());
                for (UINT budget=0; budget<=10; ++budget) for(const bool raster : {false,true}) {
                    Raytracing::raster=raster; RendererSettings::budget=budget; check();
                }
            }
        }
    }
    for(unsigned i=0; i<1500; ++i) {
        camera={float(int(rng()%97)-48),float(int(rng()%97)-48),float(int(rng()%97)-48)};
        makeScene(rng()%601,rng()%5); Raytracing::raster=rng()%2; RendererSettings::budget=rng()%15; check();
    }
    printf("Matched full-sort fallback light IDs and positions, ordered shadow slots, directional allocation and "
           "culling counters: %u cases\n", cases);
    if(argc>1) bench();
    return sink==~uint64_t(0);
}
"""

src = (ROOT / "source/rendering/lightingresources.cpp").read_text(encoding="utf-8-sig")
start = src.index("        const bool needsRasterShadowMaps =", src.index("    void RebuildLightCache("))
end = src.index("        // Reconfigure before assigning", start)
with tempfile.TemporaryDirectory() as tmp:
    folder = pathlib.Path(tmp)
    cpp = folder / "shadow_light_selection.cpp"
    cpp.write_text(FIXTURE.replace("@COLLECT@", src[start:end]), encoding="utf-8")
    exe = folder / ("selection.exe" if os.name == "nt" else "selection")
    if os.name == "nt":
        args = ["cl", "/nologo", "/std:c++20", "/O2", "/EHsc", "/utf-8", str(cpp), "/Fe:" + str(exe)]
    else:
        args = [os.environ.get("CXX","c++"), "-std=c++20", "-O2", str(cpp), "-o", str(exe)]
    subprocess.run(args, cwd=folder, check=True)
    subprocess.run([str(exe), *sys.argv[1:]], check=True)

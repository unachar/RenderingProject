"""Native CPU differential for the real PrepareFrame entry. No D3D12 allocations or rendering.

Uses production ECS query selection/order/cache and material slot and mode resolution. The fixture
supplies component payloads, visibility and the CreateResources result; visits count entities
iterated by PrepareFrame (not ECS cache rebuild work).
"""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
def read(path):
    return (ROOT / 'source' / path).read_text(encoding='utf-8-sig')
def block(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]
shadow = read('rendering/transmittanceshadows.cpp')
actual = block(shadow, 'void TransmittanceShadows::PrepareFrame()', 'bool TransmittanceShadows::HasCasters()')
actual, n = re.subn(r'(for \(EntityID entity : [^\n]+\n    \{)', r'\1\n        ++visits;', actual)
assert n == 1
manager = read('assets/materialmanager.cpp')
manager_h = read('assets/materialmanager.h')
resolve_decl = re.search(r'static (const MaterialComponent& Resolve\([^;]+;)', manager_h)[1]
slots = block(manager, 'AssetHandle MaterialManager::SlotHandle(', 'bool MaterialManager::SetEditing(')
slots = slots.replace('const auto handle = SlotHandle', '++resolves; const auto handle = SlotHandle')
mats = read('systems/materialsystem.cpp')
modes = (block(mats, 'bool MaterialSystem::IsTransparentMaterial', 'bool MaterialSystem::IsTransparent(EntityID')
         + block(mats, 'bool MaterialSystem::CastsShadow(', 'bool MaterialSystem::CastsShadowInPass('))
ecs = read('ecs/ecs.h')
query = (block(ecs, '    struct QueryCacheEntry', '    // 複数型のクエリ結果。')
         + 'public:' + block(ecs, '    static uint64_t GetTypeVersion', '    static void Init();'))
view = block(read('core/world.h'), '    template <typename... T> static EntityView GetView()', '    // GetView<T...>')
fixture = r"""
#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <random>
#include <set>
#include <unordered_map>
#include <vector>
using namespace std;
using ComponentTypeID=unsigned; using UINT=unsigned; using EntityID=unsigned; using AssetHandle=uint64_t;
constexpr unsigned g_kMAX_ENTITIES=16384, g_kMAX_COMPONENTS=32;
using CachedEntityList=const vector<EntityID>*;
void _BitScanForward(unsigned long* i,unsigned bits){*i=countr_zero(bits);}
struct MaterialComponent;
struct TransformComponent{}; struct SpriteComponent{bool Is3D=false;}; struct MeshComponent{bool IsEnvironment=false;};
struct LightComponent{}; struct AnimationModelComponent{}; struct StaticModelComponent{};
enum class MaterialMode{Manual,Other}; enum class ShaderClass{Shadow,Opaque,Transparent,BTDF,BSDF};
enum class MaterialSurface{Opaque,Masked,Transparent}; enum class MaterialShadowMode{None,Opaque,AlphaTest,Transmittance,Auto};
struct MaterialComponent {vector<AssetHandle> MaterialSlots; AssetHandle RuntimeHandle{}; float Alpha=1; struct {float w=1;}BaseColor;
    bool IsTransparent{},LiveSurfaceOverride{}; MaterialMode ShaderClassMode=MaterialMode::Manual;
    ::ShaderClass ShaderClass=ShaderClass::Opaque; MaterialSurface AssetSurface{}; MaterialShadowMode ShadowMode=MaterialShadowMode::Auto;};
struct Data{unsigned mask{};bool hidden{};MeshComponent mesh;SpriteComponent sprite;MaterialComponent mat;};
vector<Data> scene;
struct Type {unsigned Value;};
template<class T> struct ComponentTypeTraits;
#define TRAIT(t,i) template<>struct ComponentTypeTraits<t>{static Type value(){return{i};}};
TRAIT(MaterialComponent,0) TRAIT(TransformComponent,1) TRAIT(SpriteComponent,2) TRAIT(MeshComponent,3)
TRAIT(LightComponent,4) TRAIT(StaticModelComponent,5) TRAIT(AnimationModelComponent,6)
struct EntityData{bool IsAlive; bitset<32> Mask;};
struct Registry{
    static inline array<vector<EntityID>,32> m_ActiveEntities; static inline vector<EntityData> m_Entities;
    static inline uint64_t m_TypeVersion[32]{};
    @QUERY@
};
@ENTITYVIEW@
struct World{ @VIEW@ };
struct ComponentManager{
    template<class T>static bool HasComponent(EntityID e){return scene[e].mask & (1u<<ComponentTypeTraits<T>::value().Value);}
    template<class T>static const T& GetComponentUnchecked(EntityID e){
        if(!HasComponent<T>(e))abort();
        if constexpr(is_same_v<T,MaterialComponent>)return scene[e].mat;
        if constexpr(is_same_v<T,MeshComponent>)return scene[e].mesh;
        if constexpr(is_same_v<T,SpriteComponent>)return scene[e].sprite;
    }
};
unsigned visits,resolves,creates,logs;bool ray,resources,g_HasCasters,g_HasMaskedCasters;
namespace Raytracing{bool UsesMaterialRayShadows(){return ray;}}
namespace EditorVisibility{bool IsHidden(EntityID e){return scene[e].hidden;}}
namespace Debug{void Log(const char*){++logs;}}
struct TransmittanceShadows{static void PrepareFrame();static bool CreateResources(){++creates;return resources;}};
struct Runtime{MaterialComponent Binding;}; array<Runtime,13> runtimes;
set<AssetHandle> touched;vector<AssetHandle> loads;
namespace MaterialManager{AssetHandle SlotHandle(const MaterialComponent&,size_t);@RESOLVE_DECL@
Runtime& GetRuntime(AssetHandle h){if(touched.insert(h).second)loads.push_back(h);return runtimes.at(h);}}
@SLOTS@
namespace MaterialSystem {bool CastsShadow(const MaterialComponent&);MaterialShadowMode ResolveShadowMode(const MaterialComponent&);bool IsTransparentMaterial(const MaterialComponent&);}
@MODES@
@ACTUAL@
void reference(){g_HasCasters=g_HasMaskedCasters=false;
    for(EntityID e:World::GetView<MaterialComponent>()){++visits;const auto& d=scene[e];
        bool sprite=(d.mask&4)!=0,mesh=(d.mask&8)!=0;
        if((ray&&!sprite)||d.hidden||(d.mask&16)||(mesh&&d.mesh.IsEnvironment)||(sprite&&!d.sprite.Is3D)||
            !(d.mask&2)||!(d.mask&(4|8|32|64)))continue;
        for(size_t s=0;s<=d.mat.MaterialSlots.size();++s){
            const auto& m=s==d.mat.MaterialSlots.size()?MaterialManager::Resolve(d.mat):MaterialManager::Resolve(d.mat,s);
            if(MaterialSystem::CastsShadow(m)){
                auto mode=MaterialSystem::ResolveShadowMode(m);g_HasCasters|=mode==MaterialShadowMode::Transmittance;
                g_HasMaskedCasters|=mode==MaterialShadowMode::AlphaTest;}
            if(g_HasCasters&&g_HasMaskedCasters)break;
        }
        if(g_HasCasters&&g_HasMaskedCasters)break;
    }
    if(g_HasCasters&&!TransmittanceShadows::CreateResources()){g_HasCasters=false;++logs;}
}
void indexScene(mt19937& rng){static uint64_t stamp; ++stamp; Registry::m_Entities.clear();
    for(unsigned t=0;t<7;++t){Registry::m_TypeVersion[t]=stamp;Registry::m_ActiveEntities[t].clear();}
    for(EntityID e=0;e<scene.size();++e){const auto bits=scene[e].mask;Registry::m_Entities.push_back({true,bits});
        for(unsigned t=0;t<7;++t)if(bits&(1u<<t))Registry::m_ActiveEntities[t].push_back(e);}
    for(unsigned t=0;t<7;++t)shuffle(Registry::m_ActiveEntities[t].begin(),Registry::m_ActiveEntities[t].end(),rng);
}
void reset(){touched.clear();loads.clear();visits=resolves=creates=logs=0;}
int main(){mt19937 rng(98642); unsigned failures=0; array<unsigned,4> coverage{}; unsigned rejectedResources=0;
    for(unsigned f=0;f<2048;++f){
        if(f<2){scene.assign(4096,{});for(unsigned e=0;e<scene.size();++e){
            auto& d=scene[e];d.mask=1|2|8|(e%1024==0?4:0);d.sprite.Is3D=true;d.mat.MaterialSlots={1};}
            ray=f==0;resources=true;}
        else{
            if(f%3!=0){scene.assign(rng()%115,{});for(auto& d:scene){d.mask=rng()%128;d.hidden=rng()%8==0;
                d.sprite.Is3D=rng()%4!=0;d.mesh.IsEnvironment=rng()%8==0;}}
            auto fill=[&](MaterialComponent& m){m.ShadowMode=MaterialShadowMode(rng()%5);m.AssetSurface=MaterialSurface(rng()%3);
                m.ShaderClassMode=MaterialMode(rng()%2);m.ShaderClass=ShaderClass(rng()%5);m.RuntimeHandle=rng()%4;
                m.LiveSurfaceOverride=rng()%2;m.BaseColor.w=rng()%2;m.Alpha=float(rng()%3)*.5f;m.IsTransparent=rng()%2;};
            for(auto& r:runtimes)fill(r.Binding);
            for(auto& d:scene){fill(d.mat);d.mat.MaterialSlots.resize(rng()%6);for(auto& h:d.mat.MaterialSlots)h=rng()%runtimes.size();}
            ray=rng()%2;resources=rng()%4!=0;
        }
        if(f<2||f%3!=0)indexScene(rng);
        reset();reference();const auto seen=loads;const auto oldV=visits,oldR=resolves;
        const auto flags=array<unsigned,4>{g_HasCasters,g_HasMaskedCasters,creates,logs};
        reset();TransmittanceShadows::PrepareFrame();
        if(flags!=array<unsigned,4>{g_HasCasters,g_HasMaskedCasters,creates,logs}||loads!=seen){fprintf(stderr,"classification/resource/asset order mismatch frame %u\n",f);return 1;}
        ++coverage[unsigned(g_HasCasters)+2*unsigned(g_HasMaskedCasters)];rejectedResources+=logs;
        if(f<2){printf("%s: visits %u -> %u, slot resolutions %u -> %u\n",ray?"material DXR":"raster",oldV,visits,oldR,resolves);
            if(visits!=(ray?4u:4096u)||resolves!=visits)++failures;}
    }
    if(failures){fprintf(stderr,"redundant candidate/slot work in %u workload(s)\n",failures);return 2;}
    if(find(coverage.begin(),coverage.end(),0u)!=coverage.end()||!rejectedResources)return 3;
    printf("classification counts (neither/transmission/masked/both): %u/%u/%u/%u, resource failures: %u\n",
           coverage[0],coverage[1],coverage[2],coverage[3],rejectedResources);
    puts("2048 frames: identical transmission/masked flags, resource creation, failure handling and first asset access order");
}
"""
for token, code in dict(QUERY=query, ENTITYVIEW=block(ecs,'class EntityView\n','struct EntityData'),VIEW=view,
                        ACTUAL=actual, SLOTS=slots, RESOLVE_DECL=resolve_decl, MODES=modes).items():
    fixture = fixture.replace('@'+token+'@',code)
with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp)/'fixture.cpp'
    cpp.write_text(fixture,encoding='utf-8')
    exe = cpp.with_suffix('')
    subprocess.run([*shlex.split(os.environ.get('CXX','c++')),'-std=c++20','-O2',*shlex.split(os.environ.get('CXXFLAGS','')),str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)

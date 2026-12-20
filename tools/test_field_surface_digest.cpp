// Print geometry signatures to compare this build against a known regular-mesh baseline.
// From repo root: c++ -std=c++17 -O2 -Isource tools/test_field_surface_digest.cpp -o /tmp/field_surface_digest
#include "rendering/field/fieldpresets.h"
#include "rendering/field/planetpatch.h"
#include "rendering/field/planetpatchpreview.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

static std::uint64_t Signature(const FieldSurface::Mesh& mesh)
{
    std::uint64_t h = 14695981039346656037ull;
    const auto add = [&](std::uint64_t value) {
        for(unsigned i=0;i<8;++i) {h ^= (value >> (8*i)) & 255u; h *= 1099511628211ull;}
    };
    const auto dbl = [&](double value) {
        std::uint64_t bits = 0;
        std::memcpy(&bits,&value,sizeof(bits));
        add(bits);
    };
    add(mesh.vertices.size()); add(mesh.indices.size());
    for(const auto& v: mesh.vertices){
        dbl(v.position.x); dbl(v.position.y); dbl(v.position.z);
        dbl(v.normal.x); dbl(v.normal.y); dbl(v.normal.z);
    }
    for(const auto i: mesh.indices) add(i);
    return h;
}
int main()
{
    for(unsigned i=0;i<3;++i)for(const auto res:{16u,24u,48u}){
        FieldSurface::Mesh m;
        const auto p=static_cast<FieldPresets::Preset>(i);
        if(FieldPresets::Build(p,res,m)!=FieldSurface::Status::Ok) return 1;
        std::printf("%s %u: %zu %zu %016llx\n",FieldPresets::Name(p),res,m.vertices.size(),m.indices.size(),
                    static_cast<unsigned long long>(Signature(m)));
    }
    using namespace UnifiedField;
    for(const int y:{-1,0}) {
        PlanetPatch::Result m;
        const auto h=[](Vec3 d,std::uint32_t){return PlanetField::Elevation{PlanetRelief::EarthLike(d,23),0};};
        const auto req=PlanetPatch::Request{{388,y,0},32,0,512.0,{14,0,-16}};
        if(PlanetPatch::Build({6371000,8200,23,0},req,h,m)!=PlanetPatch::Status::Ok) return 2;
        std::printf("Planet tile %d: %zu %zu %016llx\n",y,m.mesh.vertices.size(),m.mesh.indices.size(),
                    static_cast<unsigned long long>(Signature(m.mesh)));
    }
    FieldSurface::Mesh m;
    if(PlanetPatchPreview::Build(m)!=FieldSurface::Status::Ok) return 3;
    std::printf("Planet bake: %zu %zu %016llx\n",m.vertices.size(),m.indices.size(),
                static_cast<unsigned long long>(Signature(m)));
}

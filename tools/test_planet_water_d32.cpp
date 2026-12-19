/*
Fixed-function D32 raster -> GPU unfiltered depth/HDR pack -> host reads packed
pixels and independently traces analytic reflected/refracted rays -> real water
compute on software Vulkan. Two submissions with a host step, NOT a connected
GPU-only runtime path. The plane dimensions and distances below are in metres.
The existing aerial fixture is reused only for rasterization/packing; its
already-fogged aerial result is intentionally never passed to water.

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > sky_vulkan_fixture.inc
sed -n '/^int main(int argc/q; p' "$root/tools/test_planet_sky_scattering.cpp" > sky_oracle.inc
sed -n '/^int main()$/q; p' "$root/tools/test_planet_aerial_surface.cpp" > aerial_fixture.inc
sed -n '/^int main()$/q; p' "$root/tools/test_planet_aerial_d32.cpp" > water_d32_raster.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_water_d32.cpp" -l:libvulkan.so.1 -o test
args=(-O3 -WX -Ges -Gis -I "$root/shader/hlsl")
spv=(-spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-u-shift 4 0)
for entry in TerrainVS TerrainPS PackRasterDepth BuildPlanetSunLut PublishPlanetSunLut DispatchPlanetAerialSurface; do
  target=cs_6_0
  defines=()
  case "$entry" in
    TerrainVS) target=vs_6_0; file="$root/tools/planet_aerial_depth_fixture.hlsl";;
    TerrainPS) target=ps_6_0; file="$root/tools/planet_aerial_depth_fixture.hlsl";;
    PackRasterDepth) file="$root/tools/planet_aerial_depth_fixture.hlsl"; defines=(-D PLANET_D32_PACK=1);;
    DispatchPlanetAerialSurface) file="$root/shader/hlsl/UnifiedPlanetAerialSurfacePreviewCS.hlsl";;
    *) file="$root/shader/hlsl/UnifiedPlanetSunLutCS.hlsl";;
  esac
  if [[ "$entry" == PackRasterDepth && ${PLANET_D32_NO_PACK:-0} == 1 ]]; then
    printf '%s\n' '[numthreads(8,8,1)] void PackRasterDepth(uint3 id : SV_DispatchThreadID) {}' > no_pack.hlsl
    file=no_pack.hlsl
  fi
  "$compiler" "${args[@]}" "${defines[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.dxil"
  "$compiler" "${args[@]}" "${defines[@]}" "${spv[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.spv"
done
water="$root/shader/hlsl/PlanetWaterCompositeCS.hlsl"
"$compiler" "${args[@]}" -T cs_6_0 -E DispatchPlanetWaterComposite "$water" -Fo water.dxil
"$compiler" "${args[@]}" "${spv[@]}" -T cs_6_0 -E DispatchPlanetWaterComposite "$water" -Fo water.spv
./test
*/

#include "water_d32_raster.inc"
#include "rendering/field/planetwatercompose.h"

namespace WaterD32
{
    namespace C=UnifiedField::PlanetWaterCompose;
    namespace R=D32Aerial;
    using V=UnifiedField::Vec3;
    using R::Width;
    using R::Height;
    using R::Pixels;
    using R::D3;

    // Independent copy of the documented public shader ABI, not of its math.
    struct Query { F4 depth; U4 meta; F4 incident,normal,rDir,rRgb,tDir,tRgb,sigma,scatter,trans; };
    struct Output { F4 surface,scene; };
    static_assert(sizeof(Query)==176 && sizeof(Output)==32);
    F4 Float(V v,float w=0) {return {float(v.x),float(v.y),float(v.z),w};}
    V Vec(const F4& a) {return {a[0],a[1],a[2]};}
    constexpr F4 Red={3.25f,.125f,.45f,1},Blue={.35f,.5f,4.75f,1};

    std::vector<R::Vertex> Geometry(const R::A::Constants& c)
    {
        // Bottom with two materials and a real hole; near, tied and uncertain
        // opaque foreground cards. The x/z boundary is .6875 => x=5.5m.
        auto v=R::Rect(c,8,Red,{-.9f,-.8f,.28125f,.8f});
        auto add=[&](float z,F4 color,F4 b) {
            auto more=R::Rect(c,z,color,b); v.insert(v.end(),more.begin(),more.end());
        };
        add(8,Red,{.328125f,-.8f,.6875f,.8f});
        add(8,Blue,{.6875f,-.8f,.9f,.8f});
        add(2,{1,0,0,1},{-.80f,-.6f,-.55f,.6f});
        add(4,{0,1,0,1},{-.5f,-.6f,-.25f,.6f});
        add(5,{0,0,1,1},{-.2f,-.6f,.0f,.6f});
        return v;
    }

    struct Counts {
        unsigned composed=0,foreground=0,exactTie=0,ambiguous=0,missing=0;
        unsigned clearHit=0,opaqueMiss=0,wrongMaterial=0;
        double maxNaiveColorError=0,maxNaivePathError=0,maxShaderError=0;
    };
    bool Same(V a,V b) {return a.x==b.x && a.y==b.y && a.z==b.z;}

    struct Sample { Query input{}; Output original{}; C::Result expected{}; C::Status status{}; };
    Sample Resolve(const F4& packed,D3 incident,Counts& n)
    {
        const auto raw=Vec(packed);
        Sample s;
        s.original={{-17,-15,-13,-11},{packed[0],packed[1],packed[2],1}};
        s.expected={Vec(s.original.surface),raw}; // The opaque pixel must survive failures.

        // This is a deliberately loose certified interval for the z=4 plane.
        // A finite width exercises both exact equality rules: registered near
        // at 1/4 and far at binary32(1/5) in this jittered reverse-Z frame.
        C::Query q;
        q.depth={packed[3],float(1.f/5.f),.25};
        q.boundary.incident={incident[0],incident[1],incident[2]};
        q.boundary.airwardNormal={0,0,-1}; q.boundary.indices.water=4./3.;
        q.camera.scattered={.1,.2,.3}; q.camera.transmittance={.97,.82,.65};
        auto& b=s.input;
        b.depth={packed[3],.2f,.25f,0};
        b.incident=Float(q.boundary.incident,1); b.normal=Float(q.boundary.airwardNormal,4.f/3.f);
        b.scatter=Float(q.camera.scattered); b.trans=Float(q.camera.transmittance);
        C::Status intended;
        if(packed[3]>=.25f) {
            intended=C::Status::Occluded;
            ++n.foreground; n.exactTie+=packed[3]==.25f;
        } else if(packed[3]>=.2f) {
            intended=C::Status::AmbiguousDepth; ++n.ambiguous;
        } else {
            // Mirror and Snell directions for this plane derived geometrically,
            // NOT via either water implementation. The camera-ray opaque RGB
            // and its endpoint are not used to resolve the transmitted ray.
            const D3 hit=R::Mul(incident,4./incident[2]);
            const double eta=.75;
            const D3 t={incident[0]*eta,incident[1]*eta,
                        std::sqrt(1.-eta*eta*(incident[0]*incident[0]+incident[1]*incident[1]))};
            const double length=4./t[2];
            const D3 bottom=R::Add(hit,R::Mul(t,length));
            q.reflected=C::ReflectedRay{{incident[0],incident[1],-incident[2]},
                                       {{.1+.5*std::abs(incident[0]),.75,1.125}}};
            b.rDir=Float(q.reflected->lookupDirection); b.rRgb=Float(q.reflected->incidentAtInterface.value);
            b.meta[1]=1;
            const bool received=std::abs(bottom[0])<=7.2 && std::abs(bottom[1])<=3.84 &&
                                !(bottom[0]>2.25 && bottom[0]<2.625);
            if(!received) {
                intended=C::Status::MissingSample;
                ++n.missing; n.opaqueMiss+=(packed[3]==.125f);
            } else {
                const F4 rgb=bottom[0]<5.5?Red:Blue;
                q.transmitted=C::SubmergedRay{{t[0],t[1],t[2]},{Vec(rgb)},{length,{.1,.05,.01}}};
                b.tDir={float(t[0]),float(t[1]),float(t[2]),0}; b.tRgb=rgb; b.tRgb[3]=0;
                b.sigma={.1f,.05f,.01f,float(length)}; b.meta[2]=1;
                intended=C::Status::Composed; ++n.composed; n.clearHit+=(packed[3]==0);
                if(packed[3]==.125f && packed[0]!=rgb[0]) {
                    // Negative control: correct ray TAG, but naively copying
                    // screen HDR and camera distance still picks the wrong floor.
                    C::Result right,wrong;
                    Require(C::Compose(q,right)==intended,"Correct physical sample rejected");
                    auto bad=q;
                    auto& tx=std::get<C::SubmergedRay>(bad.transmitted);
                    tx.receiver.value=raw; tx.path.lengthMetres=4./incident[2];
                    Require(C::Compose(bad,wrong)==intended,"Negative-control ray tag rejected");
                    n.maxNaiveColorError=std::max(n.maxNaiveColorError,std::abs(wrong.sceneRadiance.z-right.sceneRadiance.z));
                    n.maxNaivePathError=std::max(n.maxNaivePathError,std::abs(tx.path.lengthMetres-length));
                    ++n.wrongMaterial;
                }
            }
        }
        s.status=C::Compose(q,s.expected);
        Require(s.status==intended,"Unexpected CPU optical status for real packed depth");
        if(intended!=C::Status::Composed)
            Require(Same(s.expected.surfaceRadiance,Vec(s.original.surface)) && Same(s.expected.sceneRadiance,raw),
                    "CPU overwrote existing opaque color before validating its receiver");
        return s;
    }

    void Run()
    {
        auto c=R::A::Camera(1000,{0,0,1},{0,1,0},Width,Height);
        c.depth[0]=1.f; c.rightTanX[3]=1.f; c.upTanY[3]=.6f; // Retain nonzero jitter.
        Counts n;
        std::vector<Sample> samples;
        samples.reserve(Pixels);
        {
            R::Raster r; r.Init(); r.Build(c.key); r.Render(c,Geometry(c)); R::CheckGpuPack(r);
            for(uint32_t y=0;y<Height;++y) for(uint32_t x=0;x<Width;++x)
                samples.push_back(Resolve(r.Packed()[y*Width+x],R::A::Direction(c,x,y),n));
        }
        Require(n.foreground>200 && n.exactTie>150 && n.ambiguous>150 && n.composed>1200 &&
                n.missing>100 && n.clearHit>20 && n.opaqueMiss>20 && n.wrongMaterial>100 &&
                n.maxNaiveColorError>1 && n.maxNaivePathError>.1,"Insufficient optical negative controls");

        Harness h; h.Init(); Buffer inputs,pixels,codes;
        h.Alloc(inputs,Pixels*sizeof(Query)); h.Alloc(pixels,Pixels*sizeof(Output)); h.Alloc(codes,Pixels*sizeof(uint32_t));
        for(size_t i=0;i<Pixels;++i) {
            inputs.As<Query>()[i]=samples[i].input; pixels.As<Output>()[i]=samples[i].original;
        }
        Harness::Fill(codes,0xab);
        h.Bind(1,inputs); h.Bind(4,pixels); h.Bind(5,codes);
        auto p=h.Compile("water.spv","DispatchPlanetWaterComposite");
        h.Dispatch({{p,(Pixels+63)/64+1}});
        for(size_t i=0;i<Pixels;++i) {
            const auto& s=samples[i]; const auto& got=pixels.As<Output>()[i];
            Require(codes.As<uint32_t>()[i]==uint32_t(s.status),"Water GPU and CPU disagreed on D32 pixel ownership");
            if(s.status!=C::Status::Composed) {
                Require(std::memcmp(&got,&s.original,sizeof(Output))==0,"Water compute overwrote preserved opaque HDR");
                continue;
            }
            const auto compare=[&](const F4& v,V expected) {
                const auto wanted=Float(expected);
                for(unsigned ch=0;ch<3;++ch) {
                    const double error=std::abs(double(v[ch])-wanted[ch]);
                    Require(std::isfinite(v[ch]) && error<5e-5,"Water shader diverged from CPU transport");
                    n.maxShaderError=std::max(n.maxShaderError,error);
                }
                Require(v[3]==1.f,"Unexpected shader completion tag");
            };
            compare(got.surface,s.expected.surfaceRadiance); compare(got.scene,s.expected.sceneRadiance);
        }
        std::printf("Real D32 -> host ray resolution -> water compute: %u composed (%u camera-clear), "
                    "%u foreground (%u exact ties), %u ambiguous, %u missing (%u camera-opaque); max RGB delta %.6g.\n",
                    n.composed,n.clearHit,n.foreground,n.exactTie,n.ambiguous,n.missing,n.opaqueMiss,n.maxShaderError);
        std::printf("Same-screen negative control: %u wrong materials; max blue HDR delta %.6f, path delta %.6fm.\n",
                    n.wrongMaterial,n.maxNaiveColorError,n.maxNaivePathError);
    }
}
int main() {
    try {WaterD32::Run();}
    catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}

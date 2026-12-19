/*
Physical-scale camera walk across the +X/-Z seam and the +X/+Y/-Z corner.
Reuses the nested-Earth D32 harness; a 97x65 llvmpipe depth attachment is
read back after each draw. At each switch old and new meshes see the same
camera. The analytic-terrain radial residual is separate from agreement
with a double-precision ray/triangle oracle on the actual packed vertices.
Neither this nor a finite coverage test proves that motion is pop-free.
Optional: PLANET_D32_IMAGES=/absolute/path saves metre-valued CSV plus a
P5 image per pair; a white pixel means 0.4 m of ray-depth change or more.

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
sed -n '/^int main()$/q; p' "$root/tools/test_planet_aerial_d32.cpp" > nested_d32_raster.inc
sed -n '/^int main()$/q; p' "$root/tools/test_planet_nested_earth_d32.cpp" > nested_d32_observe.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_multiface_d32.cpp" -l:libvulkan.so.1 -o test
args=(-O3 -WX -Ges -Gis -I "$root/shader/hlsl" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-u-shift 4 0)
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
  "$compiler" "${args[@]}" "${defines[@]}" -T "$target" -E "$entry" "$file" -Fo "$entry.spv"
done
./test
*/
#include "nested_d32_observe.inc"
#include "rendering/field/planetmultifaceearth.h"

namespace CrossD32
{
    namespace D=NestedD32;
    namespace M=UnifiedField::PlanetMultiFaceEarth;
    namespace R=D::R;
    using D::Width;
    using D::Height;
    struct Position { double x,y; };
    // A continuous projective chart. It deliberately extends beyond the -Z
    // face; no face ID or face-local projection chosen by the baker is reused.
    R::D3 Direction(Position p) {return R::Unit({p.x,p.y,-1.});}

    struct Stats
    {
        unsigned frames=0,switches=0,changes=0;
        double raster=0,relief=0,swap=0,swapSquared=0;
    };
    D::Observation Sample(R::Raster& raster,const M::Result& mesh,Position p,double altitude,
                          unsigned requiredFaces,Stats& stats)
    {
        auto hit=D::Draw(raster,mesh,altitude,-p.x,p.y,1.);
        const auto d=Direction(p); const auto g=D::G::EarthSurfaceWindow;
        const double r=g.radius+PlanetRelief::EarthLike({d[0],d[1],d[2]},g.seed);
        const auto eye=R::Mul(d,r+altitude);
        auto c=R::A::Camera(0,R::Mul(d,-1),{0,1,0},Width,Height);
        c.rightTanX[3]=.76f; c.upTanY[3]=.51f;
        unsigned faces=0;
        // Check all pixels as well as the sparse O(pixels*triangles) CPU
        // oracle in D::Draw: a back-side triangle could otherwise mask a gap.
        double maxRadial=0;
        for(unsigned y=0;y<Height;++y)
            for(unsigned x=0;x<Width;++x)
            {
                const auto q=R::Add(eye,R::Mul(R::A::Direction(c,x,y),hit.rayMetres[y*Width+x]));
                const double actual=std::hypot(q[0],q[1],q[2]);
                const double want=g.radius+PlanetRelief::EarthLike({q[0],q[1],q[2]},g.seed);
                Require(std::isfinite(actual)&&std::isfinite(want),"Non-finite radial reference");
                maxRadial=std::max(maxRadial,std::abs(actual-want));
                // Unique interiors only: a sample exactly on a boundary is not
                // evidence that both sides of the boundary were actually seen.
                if(q[0]>q[1]&&q[0]>-q[2])faces|=1;
                if(q[1]>q[0]&&q[1]>-q[2])faces|=2;
                if(-q[2]>q[0]&&-q[2]>q[1])faces|=4;
            }
        Require((faces&requiredFaces)==requiredFaces&&maxRadial<1.,
                "Did not see expected face interiors, or unmasked relief error "+std::to_string(maxRadial));
        ++stats.frames;
        stats.relief=std::max(stats.relief,maxRadial);
        stats.raster=std::max(stats.raster,hit.rasterError);
        return hit;
    }
    void Save(bool corner,unsigned index,const D::Observation& a,const D::Observation& b)
    {
        const char* path=std::getenv("PLANET_D32_IMAGES");
        if(!path||!*path)return;
        const std::filesystem::path dir(path);
        std::filesystem::create_directories(dir);
        const std::string tag=std::string(corner?"corner":"seam")+"_"+std::to_string(index);
        std::ofstream csv(dir/(tag+".csv")),pgm(dir/(tag+".pgm"),std::ios::binary);
        Require(csv.good()&&pgm.good(),"Cannot create cross-face D32 readbacks");
        csv<<std::setprecision(17)<<"x,y,old_ray_m,new_ray_m,abs_delta_m\n";
        pgm<<"P5\n# abs(new-old) ray distance metres; white = 0.4 m\n"<<Width<<' '<<Height<<"\n255\n";
        for(unsigned y=0;y<Height;++y)
            for(unsigned x=0;x<Width;++x)
            {
                const auto i=y*Width+x;
                const double da=a.rayMetres[i],db=b.rayMetres[i],delta=std::abs(db-da);
                csv<<x<<','<<y<<','<<da<<','<<db<<','<<delta<<'\n';
                pgm.put(static_cast<char>(std::lround(std::min(1.,delta/.4)*255)));
            }
        Require(csv.good()&&pgm.good(),"Cannot finish cross-face D32 readbacks");
    }
    void Trial(R::Raster& raster,bool corner)
    {
        M::Request request{};
        request.coarseCells=16; request.levels=11;
        const auto extent=double(request.coarseCells<<request.levels);
        Stats stats;
        M::Result prior;
        for(const double off:{-6.,0.,6.})
        {
            const double s=off/extent;
            const Position p=corner? Position{1.-s,1.+s}:Position{1.+s,0.03125};
            request.direction={p.x,p.y,-1.};
            M::Result mesh;
            Require(M::Build(mesh,request)==M::Status::Ok,"Cross-face cohort bake failed");
            const unsigned coverage=off==0.?(corner?7u:5u):0u;
            Sample(raster,mesh,p,off==0.?75.:700.,coverage,stats);
            if(!prior.vertexKeys.empty())
            {
                Require(prior.vertexKeys!=mesh.vertexKeys||prior.mesh.indices!=mesh.mesh.indices,
                        "Fixture did not actually switch refinement");
                // Use a larger footprint than the near-plane walk, so this
                // comparison includes rings where refinement really changes.
                const auto before=Sample(raster,prior,p,2500.,coverage,stats);
                const auto after=Sample(raster,mesh,p,2500.,coverage,stats);
                for(std::size_t i=0;i<before.rayMetres.size();++i)
                {
                    const double delta=std::abs(before.rayMetres[i]-after.rayMetres[i]);
                    stats.changes+=delta>0;
                    stats.swap=std::max(stats.swap,delta);
                    stats.swapSquared+=delta*delta;
                }
                Save(corner,stats.switches,before,after);
                ++stats.switches;
            }
            prior=std::move(mesh);
        }
        Require(stats.switches==2&&stats.changes&&stats.swap<(corner?.5:.025)&&
                stats.relief<(corner?.5:.025)&&stats.raster<.002,
                "Path regression (expected a changed depth and bounded errors), swap m: "+std::to_string(stats.swap));
        std::printf("%s: 3 focus positions, %u D32 readbacks of %ux%u, %u identical-camera pairs, "
                    "%u changed depths, 0 uncovered pixels; max raster/oracle %.8g m, max full-frame radial error "
                    "%.8g m, handoff max %.8g m RMS %.8g m\n",corner?"three-face corner":"two-face seam",
                    stats.frames,Width,Height,stats.switches,stats.changes,stats.raster,stats.relief,stats.swap,
                    std::sqrt(stats.swapSquared/(stats.switches*Width*Height)));
    }
}
int main()
{
    try
    {
        namespace T=CrossD32;
        T::R::Raster raster;
        raster.Init();
        raster.Build(T::R::A::Camera(0,{0,0,1},{0,1,0},T::Width,T::Height).key);
        T::Trial(raster,false);
        T::Trial(raster,true);
        return 0;
    }
    catch(const std::exception& e){std::fprintf(stderr,"planet multiface D32: %s\n",e.what());return 1;}
}

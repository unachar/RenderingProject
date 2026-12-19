/*
Check the real nested Earth mesh at physical scale with camera-relative
packing and the existing software Vulkan D32 raster, not the miniature
editor model. Invoke in repository root with the usual DXC/Vulkan env.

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
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I "$headers" -I "$root/source" -I "$scratch" \
  "$root/tools/test_planet_nested_earth_d32.cpp" -l:libvulkan.so.1 -o test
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
#include "nested_d32_raster.inc"
#include "rendering/field/planetnestedearth.h"

namespace NestedD32
{
    namespace R=D32Aerial;
    namespace N=UnifiedField::PlanetNestedEarth;
    namespace F=UnifiedField::PlanetFrame;
    namespace P=UnifiedField::PlanetRelativeMesh;
    using R::D3;
    namespace G=R::G;
    using R::Width;
    using R::Height;
    using R::Dot;
    using R::Add;
    using R::Mul;
    constexpr double Scale=G::MetresPerSceneUnit;

    void Draw(R::Raster& gpu,const N::Result& earth,double metresOverFocus)
    {
        constexpr auto g=G::EarthSurfaceWindow;
        constexpr double radius=g.radius;
        const auto top=PlanetRelief::EarthLike({0,0,-1},g.seed);
        const auto eyeLocal=D3{0,0,-(radius+top+metresOverFocus)/Scale};
        const auto centre=earth.sceneCentre;
        const auto eye=Add(eyeLocal,{centre.x,centre.y,centre.z});
        auto c=R::A::Camera(0,{0,0,1},{0,1,0},Width,Height);
        Require(G::BuildOpticalFrame({eye[0],eye[1],eye[2]},100000,1,c.frame)==R::A::Status::Ok,
                "Could not encode nested terrain camera");
        c.depth[0]=static_cast<float>(1.0/Scale);  // exact 1 m camera near distance
        c.rightTanX[3]=.76f;
        c.upTanY[3]=.51f;

        F::Position camera, origin;
        F::Frame frame;
        Require(G::EncodeScenePosition({eye[0],eye[1],eye[2]},camera) &&
                G::EncodeScenePosition(centre, origin) &&
                frame.Init(G::SceneLattice,camera.key,camera)==F::Status::Ok, "Could not initialise large world frame");
        std::vector<double> steps;
        unsigned precise=0;
        for(const auto& v:earth.mesh.vertices)
        {
            const auto& p=v.position;
            const double distance=std::hypot(p.x-eyeLocal[0],p.y-eyeLocal[1],p.z-eyeLocal[2])*Scale;
            const bool near=distance<6000.0;
            steps.push_back(near?.01:8.);
            precise+=near;
        }
        std::vector<P::Vertex> packed;
        Require(precise>20&&precise<steps.size() &&
                P::PackPreviewVertices(frame,origin,earth.mesh.vertices,steps,P::History::Reset,packed)==P::Status::Ok,
                "A closed globe must retain near and distant vertices in one batch");
        std::vector<R::Vertex> draw;
        R::A::Triangles triangles;
        for(std::size_t i=0;i<earth.mesh.indices.size();i+=3)
        {
            std::array<D3,3> tri{};
            for(unsigned j=0;j<3;++j)
            {
                const auto& p=packed.at(earth.mesh.indices.at(i+j)).current;
                const auto a=R::Pack({p.x/Scale,p.y/Scale,p.z/Scale},0);
                tri[j]=R::AsD3(a);
                draw.push_back({a,{.17f,.075f,.035f,1.f}});
            }
            triangles.push_back({tri[0],tri[1],tri[2]});
        }
        gpu.Render(c,draw);
        unsigned sampled=0;
        double rasterError=0, radialError=0;
        for(unsigned y=1;y<Height;y+=2)
            for(unsigned x=1;x<Width;x+=2)
            {
                const D3 ray=R::A::Direction(c,x,y);
                const auto hit=R::A::Trace({},ray,triangles,1);
                const float raw=gpu.Depth()[y*Width+x];
                Require(hit.style&&raw>0, "A sampled near-terrain pixel fell through the closed mesh");
                Require(gpu.Packed()[y*Width+x][3]==raw, "D32 pack lost the winning terrain depth");
                const double raster=c.depth[0]/double(raw)/Dot(ray,R::AsD3(c.forwardMax));
                rasterError=(std::max)(rasterError,std::abs(raster-hit.nearest)*Scale);
                const auto q=Add(eyeLocal,Mul(ray,raster));
                const double truth=radius+PlanetRelief::EarthLike({q[0],q[1],q[2]},g.seed);
                radialError=(std::max)(radialError,std::abs(std::hypot(q[0],q[1],q[2])*Scale-truth));
                ++sampled;
            }
        Require(sampled==1536&&rasterError<.025&&radialError<.16,
                "Near globe depth error exceeded the fixture threshold: "+std::to_string(rasterError)+
                " m raster, "+std::to_string(radialError)+" m relief");
        std::printf("Nested globe at %.0f m over chosen focus: %u depth samples, %u vertices with .01 m requested step, "
                    "0 holes, max D32/reference %.7g m, sampled relief error %.7g m\n",
                    metresOverFocus,sampled,precise,rasterError,radialError);
    }
}

int main()
{
    try
    {
        NestedD32::N::Request q;
        q.levels=10;
        NestedD32::N::Result mesh;
        Require(NestedD32::N::Build(mesh,q)==NestedD32::N::Status::Ok,"Could not bake nested Earth");
        NestedD32::R::Raster raster;
        raster.Init();
        const auto c=NestedD32::R::A::Camera(0,{0,0,1},{0,1,0},NestedD32::Width,NestedD32::Height);
        raster.Build(c.key);
        NestedD32::Draw(raster,mesh,75.);
        NestedD32::Draw(raster,mesh,700.);
        NestedD32::Draw(raster,mesh,2500.);
    }
    catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}

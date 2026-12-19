/*
Check the real nested Earth mesh at physical scale with camera-relative
packing, including adjacent snapped focus handoffs on -Z. The existing
software Vulkan D32 raster measures full-image coverage, not the miniature
editor model. An optional absolute PLANET_D32_IMAGES directory receives the
old and new ray depths in metres (CSV) for the identical-camera
checks. Invoke in repository root with the usual DXC/Vulkan env.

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
#include <iomanip>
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

    struct Observation
    {
        std::array<double, Width * Height> rayMetres{};
        double rasterError{}, radialError{};
    };

    Observation Draw(R::Raster& gpu,const N::Result& earth,double metresOverFocus,
                     double u=0,double v=0,double reliefLimit=.16)
    {
        constexpr auto g=G::EarthSurfaceWindow;
        constexpr double radius=g.radius;
        const auto outward=R::Unit({-u,v,-1});
        const auto top=PlanetRelief::EarthLike({outward[0],outward[1],outward[2]},g.seed);
        const auto eyeLocal=Mul(outward,(radius+top+metresOverFocus)/Scale);
        const auto centre=earth.sceneCentre;
        const auto eye=Add(eyeLocal,{centre.x,centre.y,centre.z});
        auto c=R::A::Camera(0,Mul(outward,-1),{0,1,0},Width,Height);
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
        Observation obs;
        for(unsigned y=0;y<Height;++y)
            for(unsigned x=0;x<Width;++x)
            {
                const auto i=y*Width+x;
                const auto raw=gpu.Depth()[i];
                Require(std::isfinite(raw) && raw>0 && gpu.Packed()[i][3]==raw,
                        "Full D32 frame contains a hole or a pack mismatch");
                const auto ray=R::A::Direction(c,x,y);
                obs.rayMetres[i]=Scale*c.depth[0]/double(raw)/Dot(ray,R::AsD3(c.forwardMax));
            }
        unsigned sampled=0;
        double& rasterError=obs.rasterError;
        double& radialError=obs.radialError;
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
        Require(sampled==1536&&rasterError<.025&&radialError<reliefLimit,
                "Near globe depth error exceeded the fixture threshold: "+std::to_string(rasterError)+
                " m raster, "+std::to_string(radialError)+" m relief");
        std::printf("Nested globe -Z uv=(%.8g,%.8g) at %.0f m: %u depth samples, %u vertices with .01 m requested step, "
                    "0 holes, max D32/reference %.7g m, sampled relief error %.7g m\n",
                    u,v,metresOverFocus,sampled,precise,rasterError,radialError);
        return obs;
    }
    void SavePair(unsigned index,const Observation& a,const Observation& b)
    {
        const char* folder=std::getenv("PLANET_D32_IMAGES");
        if(!folder||!*folder) return;
        const std::filesystem::path directory(folder);
        std::filesystem::create_directories(directory);
        std::ofstream file(directory/("planet_closed_focus_depth_"+std::to_string(index)+".csv"));
        Require(file.good(),"Cannot open optional moving-focus D32 output");
        file<<std::setprecision(17)<<"x,y,old_ray_metres,new_ray_metres\n";
        for(unsigned y=0;y<Height;++y)
            for(unsigned x=0;x<Width;++x)
            {
                const auto i=y*Width+x;
                file<<x<<','<<y<<','<<a.rayMetres[i]<<','<<b.rayMetres[i]<<'\n';
            }
        Require(file.good(),"Failed to write moving-focus D32 samples");
    }

    void Moving(R::Raster& raster,N::Request q)
    {
        // Keep the centre of the camera in continuous face coordinates, not at
        // the snapped ROI centre. This crosses two independent quantization
        // thresholds, both well away from the old fixed centre and face edges.
        const int extent=static_cast<int>(q.coarseCells<<q.levels);
        const double v=-848./extent;
        N::Result previous;
        N::Focus oldKey{};
        unsigned switches=0,frames=0,changedPixels=0;
        double largestRayJump=0,localError=0,maxDepthOracle=0;
        for(const double shift: { .15, .45, .55, 1.45, 1.55 })
        {
            const double u=(2560.+4.*shift)/extent;
            N::Focus next{};
            Require(N::SnapFocus(q,u,v,next),"Displaced within-face ROI refused");
            const bool changed=frames==0||oldKey.u!=next.u||oldKey.v!=next.v;
            if(changed)
            {
                q.focus=next;
                N::Result candidate;
                Require(N::Build(candidate,q)==N::Status::Ok,"Displaced closed globe failed to generate");
                // Isolate a topology switch from camera motion: identical camera,
                // optical constants and readback lattice for both complete meshes.
                if(frames)
                {
                    // At 700 m the two adjacent fine areas can cover the whole view.
                    // At 4 km the edge of the viewport also sees the shifted coarse ring;
                    // requiring at least one different depth prevents a vacuous comparison.
                    const double switchAltitude=switches==0?700.:4000.;
                    const auto before=Draw(raster,previous,switchAltitude,u,v,1.);
                    const auto after=Draw(raster,candidate,switchAltitude,u,v,1.);
                    for(size_t i=0;i<before.rayMetres.size();++i)
                    {
                        const double delta=std::abs(after.rayMetres[i]-before.rayMetres[i]);
                        if(delta!=0) ++changedPixels;
                        largestRayJump=std::max(largestRayJump,delta);
                    }
                    SavePair(switches,before,after);
                    ++switches;
                }
                previous=std::move(candidate);
                oldKey=next;
            }
            // Vary altitude only between frames (not inside the equal-camera A/B).
            const double altitude=frames==0?75.:(frames==4?2500.:700.);
            const auto sample=Draw(raster,previous,altitude,u,v,1.);
            localError=std::max(localError,sample.radialError);
            maxDepthOracle=std::max(maxDepthOracle,sample.rasterError);
            ++frames;
        }
        Require(frames==5 && switches==2 && changedPixels>0 && largestRayJump<1.,
                "ROI sequence did not cross two bounded same-face focus changes within the sampled local budget");
        std::printf("Displaced ROI: %u camera frames, %u same-camera old/new comparisons (%u depths each), "
                    "0 holes, %u changed depths, max ray-distance switch %.7g m; max path raster / sampled relief error %.7g / %.7g m\n",
                    frames,switches,Width*Height,changedPixels,largestRayJump,maxDepthOracle,localError);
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
        NestedD32::Moving(raster,q);
    }
    catch(const std::exception& e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
}

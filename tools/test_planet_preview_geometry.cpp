// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource tools/test_planet_preview_geometry.cpp -o /tmp/planet_preview_geometry && /tmp/planet_preview_geometry
#include "rendering/field/planetpreviewgeometry.h"
#include "rendering/field/planetpatchcohort.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F=UnifiedField;
namespace G=F::PlanetPreviewGeometry;
namespace P=F::PlanetFrame;
namespace A=F::PlanetAtmosphereFrame;
namespace C=F::PlanetPatchCohort;

static unsigned checks;
static void Check(bool yes,int line)
{
    ++checks;
    if (!yes)
    {
        std::fprintf(stderr,"planet preview geometry line %d\n",line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(...) Check((__VA_ARGS__),__LINE__)

static F::Vec3 ScenePoint(F::Vec3 unit,double altitude)
{
    const auto centre=G::CentreScene();
    const double distance=(G::EarthSurfaceWindow.radius+altitude)/G::MetresPerSceneUnit;
    return {centre.x+unit.x*distance,centre.y+unit.y*distance,centre.z+unit.z*distance};
}

int main()
{
    constexpr double radius=6371000;
    constexpr double scale=4096;
    constexpr double top=100000;
    static_assert(G::EarthSurfaceWindow.radius==radius && G::EarthSurfaceWindow.maxDisplacement==8200);
    static_assert(G::MetresPerSceneUnit==scale && G::SceneLattice.spacing==scale);
    static_assert(G::CentreScene().x==0 && G::CentreScene().y==-radius/scale && G::CentreScene().z==0);
    constexpr auto shell=G::OpticalShell(top);
    static_assert(shell.groundRadiusMetres==radius && shell.thicknessMetres==top && shell.metresPerWorldUnit==scale);
    static_assert(G::EarthSurfaceWindow.maxDisplacement!=shell.thicknessMetres);

    P::Position centre;
    CHECK(G::EncodeScenePosition(G::CentreScene(), centre));
    CHECK(centre.key.y==-1555 && centre.metres.y==-1720 && centre.key.x==0 && centre.key.z==0);
    P::Position exact;
    CHECK(G::EncodeScenePosition({-0.5,std::nextafter(0.5,0.0),0.5},exact));
    CHECK(exact.key.x==0 && exact.metres.x==-2048 && exact.key.y==0 && exact.metres.y<2048 &&
          exact.key.z==1 && exact.metres.z==-2048);
    CHECK(G::EncodeScenePosition({std::nextafter(-0.5,-1.0),-0.5,-1.5},exact));
    CHECK(exact.key.x==-1 && exact.key.y==0 && exact.key.z==-1 && exact.metres.x>0 &&
          exact.metres.y==-2048 && exact.metres.z==-2048);

    const double large=0x1p50;
    P::Position huge,hugeBase;
    CHECK(G::EncodeScenePosition({large+0.25,-large+0.25,large-0.25},huge));
    CHECK(G::EncodeScenePosition({large,-large,large},hugeBase));
    F::Vec3 nearby;
    CHECK(P::Difference(G::SceneLattice,huge,hugeBase,nearby,0.5)==P::Status::Ok);
    CHECK(nearby.x==1024 && nearby.y==1024 && nearby.z==-1024);

    const auto retained=huge;
    const double bad=std::numeric_limits<double>::infinity();
    CHECK(!G::EncodeScenePosition({0,bad,0},huge) && huge.key.x==retained.key.x && huge.metres.y==retained.metres.y);
    CHECK(!G::EncodeScenePosition({0,0x1p52,0},huge) && huge.key.x==retained.key.x && huge.metres.y==retained.metres.y);

    constexpr F::Vec3 axes[]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    for (const auto axis:axes)
    {
        for (double h:{-8.0,0.0,0.125,2048.0,100000.0,1500000.0})
        {
            A::ShaderFrame frame;
            const auto pos=ScenePoint(axis,h);
            CHECK(G::BuildOpticalFrame(pos,top,1.0,frame)==A::Status::Ok);
            CHECK(frame.enabled==1 && frame.groundRadiusMetres==radius &&
                  frame.metresPerWorldUnit==scale && frame.thicknessMetres==top);
            CHECK(frame.up.x==axis.x && frame.up.y==axis.y && frame.up.z==axis.z && frame.altitudeMetres==h);
            A::Mapped mapped;
            CHECK(A::Map(frame,99,{float(axis.x),float(axis.y),float(axis.z)}, {1,0,0},mapped)==A::Status::Ok);
            CHECK(mapped.view.y==1 && !mapped.legacyLutCompatible && mapped.sun.y==axis.x);
            A::Interval clip;
            if (h<0)
                CHECK(A::Clip(frame,{0,1,0},24.0f,clip)==A::Status::BelowGround);
            if (h==0 || h==0.125 || h==2048)
            {
                CHECK(A::Clip(frame,{0,1,0},1.0f,clip)==A::Status::Ok);
                CHECK(clip.startMetres==0 && clip.endMetres==scale && !clip.groundHit);
                CHECK(A::Clip(frame,{0,1,0},32.0f,clip)==A::Status::Ok);
                CHECK(std::abs(clip.endMetres-(top-h))<0.04 && !clip.groundHit);
            }
            if (h==100000 || h==1500000)
                CHECK(A::Clip(frame,{0,1,0},32.0f,clip)==A::Status::Miss);
            if (h==1500000)
            {
                CHECK(A::Clip(frame,{0,-1,0},400.0f,clip)==A::Status::Ok);
                CHECK(std::abs(clip.startMetres-1400000)<.5 && std::abs(clip.endMetres-1500000)<.5 && clip.groundHit);
            }
        }

        // Scene placement is a fixed translation, not a remapping to +Y.
        const F::Vec3 point{axis.x*radius,axis.y*radius,axis.z*radius};
        P::RenderVec3 placement;
        CHECK(G::MeshAnchorScene(point,2.0,placement));
        const auto expected=ScenePoint(axis,0);
        CHECK(placement.x==expected.x && placement.y==expected.y && placement.z==expected.z);
    }

    // Terrain and optics see the same absolute scene origin at the opposite
    // side of the fixed sphere; the legacy Y is negative and must not be used.
    const auto far=ScenePoint({0,0,1},1500000);
    P::Position encoded;
    CHECK(G::EncodeScenePosition(far,encoded));
    C::Selection selection;
    CHECK(C::Select(G::EarthSurfaceWindow,G::SceneLattice,encoded,centre,{}, {},{},selection)==C::Status::Ok);
    CHECK(selection.altitude==1500000 && selection.referenceSurface.z==radius && selection.key.lod==2);
    A::ShaderFrame preserved;
    CHECK(G::BuildOpticalFrame(far,top,1.0,preserved)==A::Status::Ok);
    CHECK(preserved.altitudeMetres==selection.altitude && preserved.up.z==1);
    CHECK(G::BuildOpticalFrame(G::CentreScene(),top,1.0,preserved)==A::Status::InvalidInput);
    CHECK(G::BuildOpticalFrame(far,-1,1.0,preserved)==A::Status::InvalidInput);
    CHECK(G::BuildOpticalFrame(far,top,0.01,preserved)==A::Status::PrecisionLoss);
    CHECK(preserved.altitudeMetres==1500000 && preserved.up.z==1);
    P::RenderVec3 keep{1,2,3};
    CHECK(!G::MeshAnchorScene({bad,0,0},2.0,keep) && keep.x==1 && keep.y==2 && keep.z==3);
    CHECK(!G::MeshAnchorScene({0,0,0},0,keep) && keep.x==1 && keep.y==2 && keep.z==3);

    // A disabled ShaderFrame still follows the old consumer contract; the
    // presence of an Earth geometry configuration does not enable optics.
    A::Mapped legacy;
    CHECK(A::Map({},15,{0,0,3},{0,2,0},legacy)==A::Status::Ok);
    CHECK(legacy.legacyLutCompatible && legacy.legacyOrigin.y==6360015 && legacy.view.z==3 && legacy.sun.y==2);

    std::printf("Planet preview geometry: %u claims checked; shared scale, radial scene mapping and optical clip.\n",checks);
}

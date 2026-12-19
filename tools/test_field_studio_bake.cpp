#include "rendering/field/fieldstudiobake.h"

#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>

namespace S=UnifiedField::FieldStudioBake;
unsigned checks;
void Require(bool b) { ++checks; if(!b) std::exit(1); }
int main()
{
    FieldRecipes::Recipe recipe;
    recipe.Resolution=24;
    std::set<std::string> labels;
    FieldSurface::Mesh mesh;
    for (auto mode : {S::Planet::Off,S::Planet::Baked,S::Planet::Thermal,S::Planet::Hydraulic,S::Planet::AdaptiveAsteroid,
                      S::Planet::AdaptiveEarthWindow,S::Planet::ClosedEarthGlobe,S::Planet::NestedEarthGlobe})
    {
        Require(labels.emplace(S::Label(mode,recipe.Shape)).second);
        Require(S::Build(mode,recipe,mesh)==FieldSurface::Status::Ok);
        Require(!mesh.indices.empty() && mesh.indices.size()%3==0 && !mesh.vertices.empty());
        if (mode==S::Planet::Hydraulic)
            Require(mesh.indices.size()/3 == 18146);
        if (mode==S::Planet::AdaptiveEarthWindow)
        {
            Require(mesh.indices.size()/3 == 2917 && mesh.vertices.size() == 1528);
            namespace Frame = UnifiedField::PlanetPreviewGeometry;
            constexpr double radialDatum = Frame::EarthSurfaceWindow.radius / Frame::MetresPerSceneUnit;
            for (const auto& vertex : mesh.vertices)
            {
                const auto& p = vertex.position;
                // Radius, not tangent-plane height: even exposed land can be
                // below the local origin's tangent plane at the window edge.
                Require(std::hypot(p.x,p.y+radialDatum,p.z) > radialDatum);
            }
        }
        if (mode==S::Planet::ClosedEarthGlobe)
        {
            constexpr unsigned n=16;
            Require(mesh.indices.size()/3==18*n*n+4*n);
            Require(mesh.vertices.size()==9*n*n+2*n+2);
            double minRadius=100, maxRadius=0;
            for (const auto& v: mesh.vertices)
            {
                const double radius=std::hypot(v.position.x,v.position.y,v.position.z);
                minRadius=(std::min)(minRadius,radius);
                maxRadius=(std::max)(maxRadius,radius);
            }
            // Scene-size model, centered on the placement anchor. Real
            // relative radial heights are retained with uniform scaling.
            Require(minRadius>3.98 && minRadius<4 && maxRadius>4 && maxRadius<4.02);
        }
        if (mode==S::Planet::NestedEarthGlobe)
        {
            const auto req=UnifiedField::PlanetNestedEarth::Request{};
            const auto triangles=12*req.coarseCells*req.coarseCells+112*req.levels;
            Require(mesh.indices.size()/3==triangles && mesh.vertices.size()==triangles/2+2);
            Require(S::IsFixedEarth(mode));
            double shortest=100;
            for (std::size_t i=0;i<mesh.indices.size();i+=3)
            {
                using FieldSurface::detail::sub;
                const auto& p=mesh.vertices[mesh.indices[i]].position;
                const auto& q=mesh.vertices[mesh.indices[i+1]].position;
                const auto v=sub(p,q);
                shortest=(std::min)(shortest,std::hypot(v.x,v.y,v.z));
            }
            Require(shortest>0 && shortest<.004);
        }
    }
    // Use the same snapped authoring packet that the editor copies into its worker.
    namespace Nested=UnifiedField::PlanetNestedEarth;
    const Nested::Request q;
    Nested::Focus off{};
    Require(Nested::SnapFocus(q,.25,-.125,off));
    FieldSurface::Mesh centred,displaced;
    Require(S::Build(S::Planet::NestedEarthGlobe,recipe,centred,{})==FieldSurface::Status::Ok);
    Require(mesh.indices==centred.indices && mesh.vertices.size()==centred.vertices.size());
    for (std::size_t i=0;i<mesh.vertices.size();++i)
    {
        const auto& a=mesh.vertices[i];const auto& b=centred.vertices[i];
        Require(a.position.x==b.position.x && a.position.y==b.position.y && a.position.z==b.position.z);
    }
    Require(S::Build(S::Planet::NestedEarthGlobe,recipe,displaced,off)==FieldSurface::Status::Ok);
    Require(displaced.indices.size()==mesh.indices.size() && displaced.vertices.size()==mesh.vertices.size());
    // Low-edge-length triangles must be concentrated where requested. On the -Z
    // face, u=x/z and v=-y/z; direction ratios survive scaling to a placeable radius of four.
    unsigned nearTarget=0,nearOldCentre=0;
    for (std::size_t i=0;i<displaced.indices.size();i+=3)
    {
        const auto a=displaced.vertices[displaced.indices[i]].position;
        const auto b=displaced.vertices[displaced.indices[i+1]].position;
        const auto edge=FieldSurface::detail::sub(a,b);
        if(a.z>=0||std::hypot(edge.x,edge.y,edge.z)>.004) continue;
        const double u=a.x/a.z,v=-a.y/a.z;
        if(std::abs(u-.25)<.02 && std::abs(v+.125)<.02) ++nearTarget;
        if(std::abs(u)<.02 && std::abs(v)<.02) ++nearOldCentre;
    }
    Require(nearTarget>0 && nearOldCentre==0);
    // Invalid/unsnapped packets must never overwrite the last good placement.
    const auto retained=displaced.vertices.front().position;
    const auto retainedIndices=displaced.indices;
    Require(S::Build(S::Planet::NestedEarthGlobe,recipe,displaced,Nested::Focus{1,0})!=FieldSurface::Status::Ok);
    Require(displaced.indices==retainedIndices && displaced.vertices.front().position.x==retained.x);
    const auto saved=mesh.indices.size();
    Require(S::Build(static_cast<S::Planet>(9),recipe,mesh)==FieldSurface::Status::InvalidGrid && mesh.indices.size()==saved);
    std::printf("Field Studio bake routes: %u checks, all 8 modes use real geometry.\n", checks);
}

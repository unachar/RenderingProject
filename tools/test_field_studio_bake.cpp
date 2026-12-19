#include "rendering/field/fieldstudiobake.h"
#include "rendering/field/fieldmeshbridge.h"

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
    const auto crossFace=S::Planet::CrossFaceEarthGlobe;
    Require(labels.emplace(S::Label(crossFace,recipe.Shape)).second && S::IsFixedEarth(crossFace));
    Require(S::SameFocus({180,30},{-180,30}) && S::SameFocus({-80,90},{20,90}) &&
            !S::SameFocus({0,90},{0,89}) && !S::SameFocus({45,0},{-45,0}));
    UnifiedField::Vec3 dir{};
    Require(S::TryDirection({-99,-90},dir) && dir.x==0 && dir.y==-1 && dir.z==0);
    Require(S::TryDirection({},dir) && dir.x==0 && dir.y==0 && dir.z==-1);
    Require(S::TryDirection({90,0},dir) && dir.x>.9999 && std::abs(dir.z)<1.e-12);
    // Bake with the public editor route; finest triangles must straddle both
    // sides of the requested +X/-Z border of the scaled globe.
    Require(S::Build(crossFace,recipe,mesh,{}, {45,0})==FieldSurface::Status::Ok);
    std::vector<Vertex> gpuVertices;
    Require(FieldMeshBridge::Expand(mesh,gpuVertices) && gpuVertices.size()==mesh.indices.size());
    unsigned fineX=0, fineZ=0;
    for(std::size_t i=0;i<mesh.indices.size();i+=3)
    {
        const auto a=mesh.vertices[mesh.indices[i]].position;
        const auto b=mesh.vertices[mesh.indices[i+1]].position;
        const auto c=mesh.vertices[mesh.indices[i+2]].position;
        const auto ab=FieldSurface::detail::sub(a,b);
        const double radius=std::hypot(a.x,a.y,a.z);
        Require(radius>3.98 && radius<4.02);
        if (std::hypot(ab.x,ab.y,ab.z)>.003) continue;
        const double x=a.x+b.x+c.x, y=a.y+b.y+c.y, z=a.z+b.z+c.z;
        Require(x>8.0 && z<-8.0 && std::abs(y)<0.2);
        if(x > -z) ++fineX;
        if(x < -z) ++fineZ;
    }
    Require(fineX>0 && fineZ>0);
    const auto seamTopology=mesh.indices;
    const auto seamPosition=mesh.vertices.front().position;
    Require(S::Build(crossFace,recipe,mesh,{}, {0,91})==FieldSurface::Status::InvalidGrid &&
            S::Build(crossFace,recipe,mesh,{}, {std::numeric_limits<float>::quiet_NaN(),0})==FieldSurface::Status::InvalidGrid);
    Require(mesh.indices==seamTopology && mesh.vertices.front().position.x==seamPosition.x);
    const auto saved=mesh.indices.size();
    Require(S::Build(static_cast<S::Planet>(9),recipe,mesh)==FieldSurface::Status::InvalidGrid && mesh.indices.size()==saved);
    std::printf("Field Studio bake routes: %u checks, all 9 modes use real geometry; seam fine triangles: +X=%u, -Z=%u.\n", checks,fineX,fineZ);
}

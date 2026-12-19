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
                      S::Planet::AdaptiveEarthWindow,S::Planet::ClosedEarthGlobe})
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
    }
    const auto saved=mesh.indices.size();
    Require(S::Build(static_cast<S::Planet>(9),recipe,mesh)==FieldSurface::Status::InvalidGrid && mesh.indices.size()==saved);
    std::printf("Field Studio bake routes: %u checks, all 7 modes use real geometry.\n", checks);
}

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
                      S::Planet::AdaptiveEarthWindow})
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
    }
    const auto saved=mesh.indices.size();
    Require(S::Build(static_cast<S::Planet>(9),recipe,mesh)==FieldSurface::Status::InvalidGrid && mesh.indices.size()==saved);
    std::printf("Field Studio bake routes: %u checks, all 6 modes use real geometry.\n", checks);
}

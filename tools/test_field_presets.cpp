#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

#include "rendering/field/fieldpresets.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>

int main()
{
    using FieldPresets::Preset;
    for (Preset p : {Preset::RoundedArch, Preset::CarvedRock, Preset::OrganicRing})
    {
        assert(FieldPresets::Name(p)[0] != '\0');
        const auto a = FieldPresets::Evaluate(p, {0, 10, 0});
        assert(a.IsValid() && a.value > 0);
        FieldSurface::Mesh mesh;
        assert(FieldPresets::Build(p, 1, mesh) != FieldSurface::Status::Ok);
        assert(FieldPresets::Build(p, 24, mesh) == FieldSurface::Status::Ok);
        assert(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0);
        std::map<std::pair<unsigned, unsigned>, unsigned> valence;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3)
        {
            for (unsigned j = 0; j != 3; ++j)
            {
                const unsigned u = mesh.indices[i + j], v = mesh.indices[i + (j + 1) % 3];
                assert(u < mesh.vertices.size() && v < mesh.vertices.size() && u != v);
                ++valence[std::minmax(u, v)];
            }
        }
        for (const auto& edge : valence)
            assert(edge.second == 2);
        std::printf("%s: %zu vertices, %zu triangles, closed edge valence\n",
                    FieldPresets::Name(p), mesh.vertices.size(), mesh.indices.size() / 3);
    }
    assert(FieldPresets::Evaluate(Preset::RoundedArch, {0, 0.4, 0}).value > 0);
    assert(FieldPresets::Evaluate(Preset::RoundedArch, {1.9, 1.1, 0}).value < 0);
    assert(FieldPresets::Evaluate(Preset::OrganicRing, {0, 1.2, 0}).value > 0);
}

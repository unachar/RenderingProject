// Run from repo root:
// c++ -std=c++20 -O2 -Wall -Wextra -Werror -Itools/field_mesh_bridge_cpu_test/stubs -Isource tools/test_planet_patch_live.cpp -o /tmp/field-live && /tmp/field-live
// Exercises the real camera selector, coordinator, extractor and CPU vertex bridge.
// No calls into ECS, GPU, the editor, or the virtual geometry runtime.
#include "rendering/field/planetpatchlive.h"

#include <cstdlib>
#include <cstdio>
#include <limits>

namespace Live = UnifiedField::PlanetLiveDemo;
namespace Stream = UnifiedField::PlanetPatchStream;

static void Check(bool condition, const char* text)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s\n", text);
        std::exit(EXIT_FAILURE);
    }
}

int main()
{
    auto window = Live::Select(0, 0, {});
    Check(window == Live::Window{0, 0}, "Center window");
    Check(Live::Select(4.1, 0, window) == window, "Early X shift without crossing hysteresis");
    window = Live::Select(4.5, 0, window);
    Check(window == Live::Window{1, 0}, "No +X shift after crossing hysteresis");
    Check(Live::Select(4.1, 0, window) == window, "Oscillation near +X edge");
    window = Live::Select(4.5, 4.5, window);
    Check(window == Live::Window{1, -1}, "No camera +Z shift (planet axis sign)");
    Check(!Live::Select(0, 1000, window), "View must be bounded");
    Check(!Live::Select(std::numeric_limits<double>::infinity(), 0, window), "Nonfinite camera");

    unsigned passed = 0;
    std::size_t maxBytes = 0;
    for (int y = -Live::WindowLimit; y <= Live::WindowLimit; ++y)
    {
        for (int z = -Live::WindowLimit; z <= Live::WindowLimit; ++z)
        {
            const Live::Window coordinate{y, z};
            Check(Live::Select(y * Live::TileWidth, -z * Live::TileWidth, {}) == coordinate, "Invalid window selection");

            Stream::Coordinator coordinator;
            const auto owner = coordinator.OpenOwner();
            const auto request = Live::Request(coordinate);
            Check(request.chunks.size() == 4 && request.patch.lod == 0, "Expected 2x2 equal-resolution chunks");
            Check(coordinator.Submit(owner, 1, request) == Stream::SubmitStatus::Queued, "Coordinator rejected the window");
            auto work = coordinator.TakeWork();
            Check(work.has_value(), "Missing work");
            auto complete = Stream::Bake(std::move(*work), Live::Height);
            const auto* batch = complete.Result();
            std::vector<Vertex> vertices;
            if (!batch || !Live::Expand(*batch, vertices))
            {
                std::fprintf(stderr, "Failed window [%d, %d]\n", y, z);
                return EXIT_FAILURE;
            }
            Check(batch->patches.size() == 4 && vertices.size() % 3 == 0 && !vertices.empty(), "Malformed upload");
            for (const auto& patch : batch->patches)
                Check(!patch.result.mesh.indices.empty(), "Radial slab clipped tiles out of the window");
            maxBytes = (std::max)(maxBytes, vertices.size() * sizeof(Vertex));
            ++passed;
        }
    }
    std::printf("Planet live preview: %u windows passed; largest expanded VB %zu bytes (CPU only).\n",
                passed, maxBytes);
}

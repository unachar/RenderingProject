// A real preset + CPU extractor + mesh bridge; only the ECS/device upload is substituted.
// See README.md for the standalone test command and what this does not validate.
#include "../../source/rendering/field/fieldmeshbridge.h"
#include "../../source/rendering/field/fieldpresets.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace
{
    void Check(bool ok, int line)
    {
        if (!ok)
        {
            std::cerr << "Bridge CPU regression, line " << line << '\n';
            std::exit(1);
        }
    }
#define CHECK(expression) Check(static_cast<bool>(expression), __LINE__)

    void Inputs()
    {
        using Bridge = PrimitiveGeometry;
        FieldSurface::Mesh original;
        original.vertices = {{{0, 0, 0}, {0, 0, 1}}, {{1, 0, 0}, {0, 0, 1}}, {{0, 1, 0}, {0, 0, 1}}};
        original.indices = {0, 1, 2};
        CHECK(!FieldMeshBridge::Upload(0, original)); // dead
        CHECK(!FieldMeshBridge::Upload(2, original)); // no mesh component
        CHECK(Bridge::calls == 0);
        CHECK(FieldMeshBridge::Upload(1, original));
        CHECK(Bridge::requestedMeshlets);
        const auto& v = Bridge::captured;
        CHECK(v.size() == 3 && v[1].Pos.x == 1 && v[2].Pos.y == 1 && v[0].Normal.z == 1);
        CHECK(v[0].Color.w == 1 && v[0].Color.x == 1 && v[0].Color.y == 1 && v[0].Color.z == 1);
        CHECK(v[1].Tex.x != v[0].Tex.x || v[1].Tex.y != v[0].Tex.y);

        const auto ok = Bridge::calls;
        ComponentManager::mesh.VertexBuffer = true;
        CHECK(!FieldMeshBridge::Upload(1, original));
        ComponentManager::mesh.VertexBuffer = false;
        ComponentManager::mesh.PrimitiveType = 1;
        CHECK(!FieldMeshBridge::Upload(1, original));
        ComponentManager::mesh.PrimitiveType = 0;

        auto invalid = [&](auto corrupt) {
            auto m = original;
            corrupt(m);
            CHECK(!FieldMeshBridge::Upload(1, m));
        };
        invalid([](auto& m){ m.indices.clear(); });
        invalid([](auto& m){ m.indices = {0, 1}; });
        invalid([](auto& m){ m.indices[2] = 3; });
        invalid([](auto& m){ m.indices[1] = m.indices[0]; });
        invalid([](auto& m){ m.vertices[0].position.x = std::numeric_limits<double>::quiet_NaN(); });
        invalid([](auto& m){ m.vertices[0].position.x = (std::numeric_limits<double>::max)(); });
        invalid([](auto& m){ m.vertices[0].normal.z = 0; });
        invalid([](auto& m){ m.vertices[0].normal.z = std::numeric_limits<double>::infinity(); });
        // All area is lost when absolute-world coordinates round to identical floats.
        invalid([](auto& m){ m.vertices[0].position.x = 1.e9; m.vertices[1].position.x = 1.e9 + 1.; });
        invalid([](auto& m){ m.indices.resize((FieldMeshBridge::TriangleListByteBudget / sizeof(Vertex) / 3 + 1) * 3); });
        CHECK(Bridge::calls == ok);

        Bridge::succeeds = false;
        CHECK(!FieldMeshBridge::Upload(1, original));
        CHECK(Bridge::calls == ok + 1);
        Bridge::succeeds = true;
    }
}

int main()
{
    Inputs();
    unsigned cases = 0;
    std::size_t maxBytes = 0;
    for (int p = 0; p < static_cast<int>(FieldPresets::Preset::Count); ++p)
    {
        const auto preset = static_cast<FieldPresets::Preset>(p);
        for (unsigned resolution = 16; resolution <= 48; ++resolution)
        {
            FieldSurface::Mesh mesh;
            CHECK(FieldPresets::Build(preset, resolution, mesh) == FieldSurface::Status::Ok);
            if (!FieldMeshBridge::Upload(1, mesh))
            {
                std::cerr << FieldPresets::Name(preset) << ", resolution " << resolution << '\n';
                return 1;
            }
            const auto& vertices = PrimitiveGeometry::captured;
            CHECK(!vertices.empty() && vertices.size() % 3 == 0 && vertices.size() <= mesh.indices.size());
            for (const auto& v : vertices)
            {
                CHECK(std::isfinite(v.Pos.x) && std::isfinite(v.Pos.y) && std::isfinite(v.Pos.z));
                CHECK(std::abs(std::hypot(v.Normal.x, v.Normal.y, v.Normal.z) - 1.0) < 1.e-5);
                CHECK(std::isfinite(v.Tex.x) && std::isfinite(v.Tex.y) && v.Color.w == 1.0f);
            }
            maxBytes = (std::max)(maxBytes, vertices.size() * sizeof(Vertex));
            ++cases;
        }
    }
    std::cout << "CPU bridge: " << cases << " preset/resolution cases; largest expanded VB "
              << maxBytes << " bytes (no graphics device)." << '\n';
}

"""MSVC x64 developer prompt: python tools/editor_gizmo_projection_test.py.
On Linux, set CPATH to the directories containing DirectXMath.h and sal.h.
"""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
scene = (root / "source/editor/editorscene.cpp").read_text(encoding="utf-8-sig")
system = (root / "source/systems/camerasystem.cpp").read_text(encoding="utf-8-sig")


def section(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


# Compile the production overlay path, replacing the ECS camera and capturing AddLine
# arguments before the ImGui renderer expands them into triangles.
code = r"""
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include <numeric>
#include "../physics/colliderwire.h"
#include "../ecs/transformmath.h"
#include "scenedepth.h"
using namespace DirectX;
using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = ~0u;
namespace Registry { bool IsAlive(EntityID e) { return e == 1; } }
using ImU32 = unsigned;
constexpr ImU32 IM_COL32(ImU32 r, ImU32 g, ImU32 b, ImU32 a) { return r | (g << 8) | (b << 16) | (a << 24); }
struct TransformComponent { XMFLOAT3 Position{}, Rotation{}, Scale{1, 1, 1}; };
struct StaticMeshData {
    struct Vertex { XMFLOAT3 Position; };
    std::vector<Vertex> CpuVertices;
    std::vector<uint32_t> CpuIndices;
};
struct PhysicsMeshSource { std::span<const StaticMeshData> Meshes; uint64_t Id; };
PhysicsMeshSource sourceMesh{};
PhysicsMeshSource GetColliderMeshSource(EntityID) { return sourceMesh; }
using ImVec2 = XMFLOAT2;
struct ImDrawList {
    ImVec2 a{}, b{};
    int count = 0;
    ImU32 color = 0;
    float width = 0;
    std::vector<ImVec2> ends;
    void AddLine(ImVec2 start, ImVec2 end, ImU32 col, float thickness) {
        a = start; b = end; ++count; ends.push_back(end); color = col; width = thickness;
    }
};
namespace Camera {
    XMMATRIX View, Projection;
    EntityID GetCameraEntity() { return 1; }
    void GetCameraMatrices(EntityID, XMMATRIX& v, XMMATRIX& p) { v = View; p = Projection; }
}
""" + section(system, "static float Halton(", "void CameraSystem::Update()") + \
    section(scene, "namespace\n{", "    void DrawWorldBox(") + "\n}\n" + \
    section(scene, "    struct GizmoViewport", "    void DrawGizmoCapsule(") + \
    section(scene, "    struct ColliderSourceWire", "    void DrawMeshColliderGizmo(") + r"""
void Physics(ImDrawList* draw, ImVec2 origin, ImVec2 size, GizmoViewport& output) {
""" + section(scene.split("void DrawPhysicsGizmos(", 1)[1], "GizmoViewport viewport", "const float thickness") + r"""
    output = viewport;
}
void Axes(XMMATRIX& result) {
""" + section(scene.split("void ImGuiManager::DrawTransformGizmo()", 1)[1],
              "XMMATRIX view;", "auto& transform =") + r"""
    result = XMLoadFloat4x4(&viewMatrix) * XMLoadFloat4x4(&projectionMatrix);
}
const ImVec2 m_SceneViewSize{1920, 1080};
bool Pick(const ImVec2& sceneMouse, XMVECTOR& outOrigin, XMVECTOR& outDirection)
""" + section(scene.split("bool ImGuiManager::GetSceneViewRay(", 1)[1], "\n{", "void ImGuiManager::PickEntityFromMouse()") + r"""
int main() {
    int frames = 0, wrong = 0;
    float maxError = 0;
    const ImVec2 origin{13.5f, 7.75f}, size{1920, 1080};
    for (bool ortho : {false, true}) {
        const XMMATRIX base = ortho ? SceneDepth::ReverseZOrthographicLH(8, 16.f/9, .1f, 100)
                                    : SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, 16.f/9, .1f);
        for (float pan : {0.f, .25f}) {
            Camera::View = XMMatrixTranslation(-pan, 0, 0);
            const auto expected = Camera::View * base;
            const auto start = XMVectorSet(.1f, .2f, 3, 1);
            const auto end = XMVectorSet(.5f, .8f, 4, 1);
            ImDrawList reference{};
            DrawWorldLine(&reference, start, end, expected, origin, size, 0, 1);
            if (reference.count != 1) return 2;
            for (int scale : {1, 2, 4}) {
                for (int phase = 0; phase <= 8*scale*scale; ++phase) {
                    auto& projection = Camera::Projection;
                    projection = base;
                    if (phase) {
                        auto& row = projection.r[ortho ? 3 : 2];
                        row = XMVectorAdd(row, XMVectorSet((Halton(phase, 2)-.5f)*2*scale/size.x,
                                                         - (Halton(phase, 3)-.5f)*2*scale/size.y, 0, 0));
                    }
                    const XMMATRIX original = projection;
                    ImDrawList lines{};
                    GizmoViewport vp{};
                    Physics(&lines, origin, size, vp);
                    if (!vp.Draw) return 7;
                    XMMATRIX axes{};
                    Axes(axes);
                    if (memcmp(&original, &projection, sizeof(original))) return 3;
                    DrawGizmoLine(vp, start, end, 0, 1);
                    if (lines.count != 1) return 4;
                    const float error = std::max({fabsf(lines.a.x - reference.a.x), fabsf(lines.a.y - reference.a.y),
                                                 fabsf(lines.b.x - reference.b.x), fabsf(lines.b.y - reference.b.y)});
                    maxError = std::max(maxError, error);
                    if (error != 0 || memcmp(&axes, &vp.ViewProjection, sizeof(axes))) ++wrong;
                    DrawGizmoLine(vp, start, XMVectorSet(100, 0, 3, 1), 0, 1);
                    if (lines.count != 2 || fabsf(lines.b.x - origin.x - size.x) > .001f) return 5;
                    DrawGizmoLine(vp, XMVectorSet(0,0,-1,1), XMVectorSet(1,1,-1,1), 0, 1);
                    if (lines.count != 2) return 6;
                    XMVECTOR rayOrigin, direction;
                    if (!Pick({size.x*.5f, size.y*.5f}, rayOrigin, direction) ||
                        fabsf(XMVectorGetX(rayOrigin) - pan) > .00001f ||
                        fabsf(XMVectorGetZ(direction) - 1) > .00001f) return 8;
                    ++frames;
                }
            }
        }
    }
    printf("%d phases/poses, %d mismatches, max overlay error %.6f px\n", frames, wrong, maxError);

    // The fourth circle is the silhouette. Its orthographic radius must not depend on
    // distance, lateral camera motion or object rotation. Check a nearly vertical view too.
    int spheres = 0;
    float maxRadiusError = 0;
    for (bool ortho : {false, true}) {
        const XMMATRIX base = ortho ? SceneDepth::ReverseZOrthographicLH(8, 16.f/9, .1f, 100)
                                    : SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, 16.f/9, .1f);
        Camera::Projection = base * XMMatrixTranslation(.5f/size.x, -.75f/size.y, 0);
        for (float pitch : {0.f, .8f, XM_PIDIV2 - .001f}) {
            const auto camera = XMMatrixRotationRollPitchYaw(pitch, .4f, -.18f);
            for (float pan : {0.f, 2.f, 4.f}) {
                const auto eye = XMVectorScale(camera.r[0], pan);
                Camera::View = XMMatrixLookToLH(eye, camera.r[2], camera.r[1]);
                for (float depth : {1.25f, 3.f, 24.f}) {
                    if (!ortho && (pan != 0 || depth < 3)) continue; // Fully visible, on-axis perspective.
                    ImDrawList sphere{};
                    GizmoViewport vp{};
                    Physics(&sphere, origin, size, vp);
                    if (!vp.Draw) return 10;
                    const auto center = XMVectorScale(camera.r[2], depth);
                    DrawGizmoSphere(vp, center, XMMatrixRotationRollPitchYaw(.5f, .7f, -.25f), 1, 0, 1);
                    if (sphere.count != 4 * 48) return 11;
                    const float x = origin.x + size.x*.5f - pan*size.y/8;
                    const float y = origin.y + size.y*.5f;
                    const float radius = ortho ? size.y/8
                        : size.y*.5f / (tanf(XM_PIDIV4*.5f) * sqrtf(depth*depth-1));
                    for (int i = 3 * 48; i < sphere.count; ++i) {
                        const auto& end = sphere.ends[i];
                        const float error = fabsf(hypotf(end.x-x, end.y-y) - radius);
                        if (!std::isfinite(error)) return 12;
                        maxRadiusError = std::max(maxRadiusError, error);
                    }
                    ++spheres;
                }
            }
        }
    }
    printf("%d sphere silhouettes, max radius error %.6f px\n", spheres, maxRadiusError);
    if (maxRadiusError > .002f) return 13;

    // An offscreen material used to use up every source edge before the visible part.
    Camera::View = XMMatrixIdentity();
    Camera::Projection = SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, 16.f/9, .1f);
    std::vector<StaticMeshData> parts(4);
    auto& dense = parts.front();
    dense.CpuVertices.resize(24000, {{50, 0, 3}});
    dense.CpuIndices.resize(dense.CpuVertices.size());
    std::iota(dense.CpuIndices.begin(), dense.CpuIndices.end(), 0u);
    parts[2].CpuVertices.resize(3);
    parts[2].CpuIndices = {0, 1, 9, 2, 2, 0, 1}; // invalid, degenerate, incomplete
    auto& visible = parts.back();
    visible.CpuVertices = {{{-.5f, 0, 3}}, {{.5f, 0, 3}}, {{0, 1, 3}}};
    visible.CpuIndices = {0, 99, 1, 0, 1, 2, 2};
    auto drawSource = [&](std::span<const StaticMeshData> meshes, uint64_t id) {
        sourceMesh = {meshes, id};
        ImDrawList lines{};
        GizmoViewport vp{};
        Physics(&lines, origin, size, vp);
        DrawSelectedColliderSource(vp, 1, TransformComponent{}, 1.f);
        return lines;
    };
    auto mixed = drawSource(parts, 1);
    const auto& wire = selectedColliderSourceWire.Edges;
    if (mixed.count != 3 || mixed.color != IM_COL32(80,205,255,160) || mixed.width != 1.6f ||
        wire.size() != 4 || !wire[1].empty() || !wire[2].empty() || wire[3].size() != 3 ||
        wire[0].size() + wire[3].size() != 12000) return 14;
    // Alternating triangles in a single stream must not always lose the same side.
    for (size_t i = 1; i < 8000; i += 2)
        std::copy_n(visible.CpuVertices.begin(), 3, dense.CpuVertices.begin() + 3 * i);
    const auto half = drawSource({&dense, 1}, 2);
    if (half.count < 5000 || half.count > 7000 || wire[0].size() != 12000) return 15;
    const auto snapshot = wire;
    drawSource({&dense, 1}, 3);
    if (wire != snapshot) return 16;
    // Even if raw triangle count exceeds the limit, retain all unique shared edges when they fit.
    auto repeated = visible;
    repeated.CpuIndices.clear();
    for (int i = 0; i < 5000; ++i)
        repeated.CpuIndices.insert(repeated.CpuIndices.end(), {0, 1, 2});
    repeated.CpuVertices.push_back({{.7f, .3f, 3}});
    repeated.CpuIndices.insert(repeated.CpuIndices.end(), {1, 3, 2});
    if (drawSource({&repeated, 1}, 4).count != 5) return 17;
    printf("Source wire: late part %d, alternating %d/12000, shared edges 5\n", mixed.count, half.count);

    // A newly created camera can have all-zero matrices until its first system update.
    Camera::Projection = XMMATRIX{};
    ImDrawList lines{};
    GizmoViewport vp{};
    Physics(&lines, origin, size, vp);
    XMVECTOR rayOrigin, direction;
    if (vp.Draw || Pick({0, 0}, rayOrigin, direction)) {
        printf("Singular camera still drew overlays or returned a picking ray.\n");
        return 9;
    }
    return wrong != 0;
}
"""

with tempfile.TemporaryDirectory(prefix="gizmo-projection-") as work:
    Path(work, "projection.cpp").write_text(code, encoding="utf-8")
    if os.name == "nt":
        command = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2",
                   f"/I{root / 'source/rendering'}", "projection.cpp"]
    else:
        command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", f"-I{root / 'source/rendering'}",
                   "projection.cpp", "-o", "projection.exe"]
    subprocess.run(command, cwd=work, check=True)
    raise SystemExit(subprocess.run([Path(work, "projection.exe")], cwd=work).returncode)


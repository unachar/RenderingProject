"""MSVC x64 developer prompt: python tools/editor_gizmo_projection_test.py."""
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
#include "scenedepth.h"
using namespace DirectX;
using EntityID = unsigned;
constexpr EntityID g_kINVALID_ENTITY = ~0u;
namespace Registry { bool IsAlive(EntityID e) { return e == 1; } }
using ImU32 = unsigned;
using ImVec2 = XMFLOAT2;
struct ImDrawList {
    ImVec2 a{}, b{};
    int count = 0;
    void AddLine(ImVec2 start, ImVec2 end, ImU32, float) { a = start; b = end; ++count; }
};
namespace Camera {
    XMMATRIX View, Projection;
    EntityID GetCameraEntity() { return 1; }
    void GetCameraMatrices(EntityID, XMMATRIX& v, XMMATRIX& p) { v = View; p = Projection; }
}
""" + section(system, "static float Halton(", "void CameraSystem::Update()") + \
    section(scene, "namespace\n{", "    void DrawWorldBox(") + "\n}\n" + \
    section(scene, "    struct GizmoViewport", "    void DrawGizmoArc(") + r"""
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
                        row.m128_f32[0] += (Halton(phase, 2)-.5f)*2*scale/size.x;
                        row.m128_f32[1] -= (Halton(phase, 3)-.5f)*2*scale/size.y;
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
    subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2",
                    f"/I{root / 'source/rendering'}", "projection.cpp"], cwd=work, check=True)
    raise SystemExit(subprocess.run([Path(work, "projection.exe")], cwd=work).returncode)


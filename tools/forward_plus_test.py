"""Record the real Forward+ C++ pass against in-memory command/resource doubles.
Run from a VS x64 developer terminal: python tools/forward_plus_test.py
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1] / 'source' / 'rendering'


def block(file, signature):
    source = (ROOT / file).read_text(encoding='utf-8')
    # Strip line comments before matching braces in the pass bodies.
    source = '\n'.join(line.split('//', 1)[0] for line in source.splitlines())
    start = source.index(signature)
    depth = 0
    for index in range(source.index('{', start), len(source)):
        depth += (source[index] == '{') - (source[index] == '}')
        if not depth:
            return source[start:index + 1]
    raise AssertionError(signature)


def test_forward_plus():
    source = FIXTURE.replace('@BEGIN@', block('transparencyeffects.h', 'static bool BeginTransparentPass('))
    source = source.replace('@PASSES@', '\n'.join(
        block('scenepasses.cpp', 'void ScenePasses::' + name + '(')
        for name in ['DrawForwardPlusTransparency', 'BeginHdrTransparentPass', 'EndHdrTransparentPass']))
    source = source.replace('@FORWARD@', block('postprocesspass.cpp', 'if (m_RenderMode != RenderMode::DEFERRED)'))
    with tempfile.TemporaryDirectory(prefix='forward_plus_') as directory:
        Path(directory, 'test.cpp').write_text(source, encoding='utf-8')
        subprocess.run(['cl', '/nologo', '/std:c++20', '/EHsc', '/utf-8', 'test.cpp'], cwd=directory, check=True)
        subprocess.run([Path(directory, 'test.exe')], cwd=directory, check=True)


FIXTURE = r"""
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#include <vector>
using namespace std;
#define CHECK(expr)                                                                                               \
    do {                                                                                                          \
        if (!(expr)) {                                                                                            \
            fprintf(stderr, "%d: %s\n", __LINE__, #expr);                                                         \
            exit(1);                                                                                              \
        }                                                                                                         \
    } while (0)

// Scene and asset lookup doubles.
using EntityID = unsigned;
using AssetHandle = uint64_t;
using UINT = unsigned;
enum class RenderMode { FORWARD, DEFERRED };
RenderMode m_RenderMode;
enum class RenderTargetType { Scene };
enum class RenderPass { TransparentScene };
struct MaterialComponent {
    vector<AssetHandle> MaterialSlots;
    bool alpha = false;
    float Transmission = 0;
    int GraphProgramID = -1;
};
struct StaticModelComponent {};
struct AnimationModelComponent {};
struct MeshComponent {};
struct SpriteComponent {
    bool Is3D = false;
};
struct Entity {
    MaterialComponent mat;
    bool hidden = false, model = false, anim = false, mesh = true, sprite = false;
    SpriteComponent spr;
    size_t slots = 1;
};
Entity objects[64];
MaterialComponent assets[128];
vector<EntityID> entities;
int resolves, copies, draws, glass, marks, clears, composites, barriers, batches, descriptors, activations;
bool mekakure, reflections, shadows, rt, oit, targets;
namespace World {
template <class T> const auto &GetView() { return entities; }
} // namespace World
namespace EditorVisibility {
bool IsHidden(EntityID i) { return objects[i].hidden; }
} // namespace EditorVisibility
namespace ComponentManager {
template <class T> bool HasComponent(EntityID i) {
    const auto &e = objects[i];
    if constexpr (is_same_v<T, StaticModelComponent>)
        return e.model;
    if constexpr (is_same_v<T, AnimationModelComponent>)
        return e.anim;
    if constexpr (is_same_v<T, SpriteComponent>)
        return e.sprite;
    return e.mesh;
}
template <class T> auto &GetComponentUnchecked(EntityID i) {
    if constexpr (is_same_v<T, SpriteComponent>)
        return objects[i].spr;
    else
        return objects[i].mat;
}
} // namespace ComponentManager
namespace MaterialManager {
size_t SlotCount(EntityID i) { return objects[i].slots; }
const MaterialComponent &Resolve(const MaterialComponent &m, size_t i) {
    ++resolves;
    return i < m.MaterialSlots.size() && m.MaterialSlots[i] ? assets[m.MaterialSlots[i]] : m;
}
} // namespace MaterialManager
namespace MaterialSystem {
bool IsTransparentMaterial(const MaterialComponent &m) { return m.alpha; }
} // namespace MaterialSystem

// Track every resource state without constructing a GPU device.
using D3D12_RESOURCE_STATES = int;
constexpr int D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 1, D3D12_RESOURCE_STATE_RENDER_TARGET = 2,
              D3D12_RESOURCE_STATE_DEPTH_READ = 4, D3D12_RESOURCE_STATE_COPY_SOURCE = 8,
              D3D12_RESOURCE_STATE_COPY_DEST = 16;
constexpr int SRV = 1, RT = 2, D3D12_DESCRIPTOR_HEAP_TYPE_DSV = 0, FALSE = 0, g_kFULL_DEPTH_READ_DSV_INDEX = 0,
              g_kLOW_DEPTH_READ_DSV_INDEX = 1;
struct D3D12_RESOURCE_DESC {
    UINT Width = 100, Height = 100, Format = 1;
};
struct ID3D12Resource {
    int state = SRV;
    D3D12_RESOURCE_DESC desc;
    int sceneTransitions = 0;
    D3D12_RESOURCE_DESC GetDesc() {
        ++descriptors;
        return desc;
    }
};
template <class T> struct Ref {
    T value;
    T *Get() { return &value; }
    T *operator->() { return Get(); }
    bool operator!=(nullptr_t) { return true; }
};
Ref<ID3D12Resource> sceneTarget, m_TransparentSceneCopy, m_DepthStencilBuffer, m_LowResDepthBuffer, s_Accum,
    s_Reveal;
struct D3D12_RESOURCE_BARRIER {
    ID3D12Resource *resource;
    int before, after;
    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource *r, int a, int b) { return {r, a, b}; }
};
using CD3DX12_RESOURCE_BARRIER = D3D12_RESOURCE_BARRIER;
struct CD3DX12_CPU_DESCRIPTOR_HANDLE {
    CD3DX12_CPU_DESCRIPTOR_HANDLE(int, int = 0, int = 0) {}
};
using D3D12_CPU_DESCRIPTOR_HANDLE = CD3DX12_CPU_DESCRIPTOR_HANDLE;
struct Device {
    int GetCPUDescriptorHandleForHeapStart() { return 0; }
    int GetDescriptorHandleIncrementSize(int) { return 1; }
};
Ref<Device> m_DsvHeap, m_Device;
struct ID3D12GraphicsCommandList {
    void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER *list) {
        CHECK(n > 0);
        ++batches;
        for (UINT i = 0; i < n; ++i) {
            auto [r, a, b] = list[i];
            CHECK(r->state == a && a != b);
            r->state = b;
            ++r->sceneTransitions;
            ++barriers;
        }
    }
    void CopyResource(ID3D12Resource *dst, ID3D12Resource *src) {
        CHECK(dst->state == D3D12_RESOURCE_STATE_COPY_DEST && src->state == D3D12_RESOURCE_STATE_COPY_SOURCE);
        ++copies;
    }
    void ClearRenderTargetView(auto...) { ++clears; }
    void OMSetRenderTargets(auto...) { CHECK(sceneTarget->state == RT); }
    void RSSetViewports(auto...) {}
    void RSSetScissorRects(auto...) {}
};
Ref<ID3D12GraphicsCommandList> m_CommandList;
bool m_IsDeferredGeometryPass, m_IsSceneColorForwardPass, m_UseLowResDepth;
int m_DepthStencilState = SRV, m_Viewport, m_ScissorRect;
auto &GetRenderTarget(RenderTargetType) { return sceneTarget; }
auto &GetRenderTargetRtvHandle(RenderTargetType) {
    static CD3DX12_CPU_DESCRIPTOR_HANDLE h(1);
    return h;
}

// Surrounding render systems and OIT lifecycle.
namespace RenderProfiler {
struct ScopedEvent {
    ScopedEvent(auto...) {}
};
} // namespace RenderProfiler
namespace RenderTargets {
void ActivateTransparentCopy(auto...) { ++activations; }
} // namespace RenderTargets
namespace RenderFrame {
void SetDescriptorHeap() {}
} // namespace RenderFrame
namespace Mekakure {
bool HasActiveTargets() { return mekakure; }
void Render(auto...) {
    CHECK(glass == 1);
    ++marks;
}
} // namespace Mekakure
namespace Raytracing {
bool ReflectionsRequested() { return reflections; }
bool UsesMaterialRayShadows() { return shadows; }
void BeginGlassRead(auto...) { ++glass; }
void EndGlassRead(auto...) {
    CHECK(glass == 1);
    --glass;
}
} // namespace Raytracing
namespace SystemManager {
void DrawSystem(auto...) {
    CHECK(sceneTarget->state == RT);
    CHECK(glass == int(activations || reflections || shadows || mekakure));
    ++draws;
}
} // namespace SystemManager
namespace TransparencyEffects {
bool s_OitPass, s_HasRevealageThisFrame;
void MarkSkippedFrame() { s_OitPass = s_HasRevealageThisFrame = false; }
bool IsOitPassActive() { return s_OitPass; }
bool IsRefractionActive() { return rt; }
bool IsOitActive() { return oit; }
bool EnsureTargets(UINT, UINT) { return targets; }
int Rtv(int i) { return i; }
@BEGIN@
void EndTransparentPass(auto...) {
    CHECK(s_Accum->state == RT && s_Reveal->state == RT);
    s_Accum->state = s_Reveal->state = SRV;
    s_OitPass = false;
    ++composites;
}
} // namespace TransparencyEffects
struct ScenePasses {
    static void DrawForwardPlusTransparency();
    static void BeginHdrTransparentPass(bool, bool, bool);
    static void EndHdrTransparentPass(bool, bool);
};
@PASSES@

// Run the same public call sites as the engine; do not count mocked OIT composite internals.
void run() {
    resolves = copies = draws = glass = marks = clears = composites = barriers = batches = descriptors =
        activations = 0;
    bool deferred = m_RenderMode == RenderMode::DEFERRED;
    sceneTarget->state = deferred ? RT : SRV;
    sceneTarget->sceneTransitions = 0;
    TransparencyEffects::s_HasRevealageThisFrame = true;
    if (deferred)
        ScenePasses::DrawForwardPlusTransparency();
    @FORWARD@
    CHECK(sceneTarget->state == (deferred ? RT : SRV) && m_TransparentSceneCopy->state == SRV);
    CHECK(glass == 0 && m_DepthStencilBuffer->state == SRV && m_LowResDepthBuffer->state == SRV);
    CHECK(marks == int(mekakure) && composites == int(draws && oit && targets) && clears == 2 * composites);
    CHECK(TransparencyEffects::s_HasRevealageThisFrame == bool(composites));
    CHECK(activations <= 1 && descriptors == (activations ? 2 : int(draws && oit)));
}

int main() {
    for (int bits = 0; bits < 128; ++bits) {
        m_RenderMode = (bits & 1) ? RenderMode::DEFERRED : RenderMode::FORWARD;
        rt = bits & 2;
        oit = bits & 4;
        targets = bits & 8;
        reflections = bits & 16;
        shadows = bits & 32;
        mekakure = bits & 64;

        // Hidden transparent geometry and 2D overlays cannot activate the HDR pass.
        objects[0] = {};
        objects[1] = {};
        entities = {0, 1};
        objects[0].hidden = true;
        objects[0].mat = {{}, true, 1};
        auto &e = objects[1];
        e.mesh = false;
        e.sprite = true;
        e.mat = {{}, true, 1};
        run();
        CHECK(!draws && !activations && !copies && (mekakure || !barriers));

        // Both DXR and screen-space refraction consume the current opaque background.
        e.spr.Is3D = true;
        run();
        CHECK(draws == 1 && copies == 1);
        CHECK(sceneTarget->sceneTransitions == ((bits & 1) ? 2 : 3));
        CHECK(batches == 4); // depth, copy prep, draw prep (includes OIT), depth + scene restore
        m_TransparentSceneCopy->desc.Width = 50;
        run();
        CHECK(draws == 1 && !copies); // incompatible texture must not receive CopyResource
        m_TransparentSceneCopy->desc.Width = 100;
        e.mat.Transmission = 0.001f;
        run();
        CHECK(draws == 1 && !activations && !copies);
        e.mat.GraphProgramID = 0;
        run();
        CHECK(draws == 1 && copies == 1);

        // Primitive slots, partial model assignments, and exact-key deduplication.
        e.sprite = false;
        e.mesh = true;
        e.mat = {{1, 65}, false};
        assets[1] = {};
        assets[65] = {{}, true, 1};
        run();
        CHECK(!draws && !copies); // spare slots are not used by a primitive
        e.mesh = false;
        e.anim = true;
        e.slots = 2;
        e.mat = {{1}, true, 1};
        run();
        CHECK(draws == 1 && copies == 1);
        e.mat = {{0, 0}, true, 0};
        run();
        CHECK(draws == 1 && !copies);
        e.mat = {{1, 65}, false}; // distinct 64-bit handles with colliding cache indices
        run();
        CHECK(draws == 1 && copies == 1);
    }

    // Three assets, 384 bindings. Reclassify when a material changes next frame.
    entities.clear();
    for (unsigned i = 0; i < 64; ++i) {
        objects[i] = {};
        objects[i].model = true;
        objects[i].mesh = false;
        objects[i].slots = 6;
        objects[i].mat.MaterialSlots = {1, 2, 3, 1, 2, 3};
        entities.push_back(i);
    }
    mekakure = false;
    run();
    CHECK(!draws && resolves == 3);
    assets[3] = {{}, true, 0};
    run();
    CHECK(draws == 1 && !copies); // changed since previous frame
    puts("128 mode/RT/OIT/allocation/reflection/shadow/Mekakure combinations + shared slot checks OK");
}
"""


if __name__ == '__main__':
    test_forward_plus()

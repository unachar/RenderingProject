"""Run with python tools/test_reflection_light_signature.py (VS developer prompt or c++)."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

RENDER = Path(__file__).resolve().parents[1] / 'source/rendering'


def test_light_signature():
    source = (RENDER / 'rayreflections.cpp').read_text(encoding='utf-8')
    limits = (RENDER / 'rendererstate.h').read_text(encoding='utf-8')
    capacity = re.search(r'g_kMAX_SHADER_LIGHTS = (\d+);', limits)[1]

    def block(first, last):
        start = source.index(first)
        return source[start:source.index(last, start)]

    # Exercise the production CPU hash with arbitrary legal nth_element prefixes.
    # Do not depend on one standard library choosing a particular element order.
    fixture = r'''
#include "lumenscheduler.h"
#include <array>
#include <cassert>
#include <cstring>
#include <numeric>
#include <utility>
using namespace std;
using UINT = uint32_t;
using EntityID = uint32_t;
struct XMFLOAT4 { float x, y, z, w; };
struct XMUINT4 { UINT x, y, z, w; };
namespace RendererState { constexpr UINT g_kMAX_SHADER_LIGHTS = CAPACITY; }
''' + block('    struct ReflectionLight', '    static_assert(sizeof(MeshConstants)') + block(
        '    void HashEmission(', '    void TextureSrv(') + r'''
uint64_t History(const vector<EntityID>& ids, float camera, float intensity = 1, UINT sun = 1, bool swapPayload = false)
{
    static vector<pair<float, EntityID>> reflectionCandidates;
    reflectionCandidates.clear();
    vector<ReflectionLight> lights;
    for (EntityID id : ids) {
        // IDs 2 and 3 deliberately have identical payloads.
        reflectionCandidates.emplace_back(id == sun ? -1.f : camera, id);
        ReflectionLight light;
        light.Flags.y = id == sun;
        light.Color.w = id == 1 ? intensity : 1.f;
        light.PositionType.x = float(id == 3 ? 2 : id);
        lights.push_back(light);
    }
    if (swapPayload)
        swap(lights[1], lights[3]);
    const auto original = lights;
    const auto candidates = reflectionCandidates;
    uint64_t signature = 1469598103934665603ull;
''' + block('    if (!lights.empty())', '    HashEmission(signature, &nrdFrame.LightDirection') + r'''
    // Lumen and neural visibility address lights by upload slot.
    assert(candidates == reflectionCandidates);
    assert(lights.empty() || memcmp(lights.data(), original.data(), lights.size() * sizeof(ReflectionLight)) == 0);
    return signature;
}
int main()
{
    assert(History({}, 0) == History({}, 1));
    for (UINT n : {1u, 4u, 32u, RendererState::g_kMAX_SHADER_LIGHTS}) {
        vector<EntityID> ids(n);
        iota(ids.begin(), ids.end(), 1u);
        const auto initial = History(ids, 0);
        for (UINT p = 0; p < n; ++p) {
            rotate(ids.begin(), ids.begin() + 1, ids.end());
            assert(History(ids, float(p)) == initial);
        }
        const bool changed = History(ids, 0, 2) != initial;
        assert(!Lumen::LightingChangeRequiresReset(changed, 7));
        assert(Lumen::LightingChangeRequiresReset(changed, 8));
        assert(History(ids, 0, 1, 0) != initial);
        ids.back() += n + 1;
        assert(History(ids, 0) != initial);
    }
    const vector<EntityID> four{1, 2, 3, 4};
    assert(History(four, 0) != History(four, 0, 1, 1, true));
    assert(History({1, 2}, 0) != History({1, 3}, 0));
    assert(History({1, 2}, 0) != History({1}, 0));
    assert(History({}, 0) != History({1}, 0));
}
'''
    with tempfile.TemporaryDirectory(prefix='light_signature_') as tmp:
        path = Path(tmp) / 'check.cpp'
        path.write_text(fixture.replace('CAPACITY', capacity), encoding='utf-8')
        exe = path.with_suffix('.exe')
        build = (['cl', '/nologo', '/EHsc', '/std:c++20', '/utf-8', f'/I{RENDER}', path, f'/Fe:{exe}']
                 if os.name == 'nt' else ['c++', '-std=c++20', '-I', RENDER, path, '-o', exe])
        subprocess.run(build, cwd=tmp, check=True)
        subprocess.run([exe], cwd=tmp, check=True)
    print('PASS: camera permutations preserve history, membership/lighting changes invalidate, slots untouched')


if __name__ == '__main__':
    test_light_signature()

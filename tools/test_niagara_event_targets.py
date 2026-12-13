"""Check the editor's emitter deletion against destination IDs without ImGui or DirectX.
Run: python tools/test_niagara_event_targets.py (C++20 compiler or VS developer prompt).
"""
import os
from pathlib import Path
import subprocess
import tempfile


def fixture():
    source = Path(__file__).resolve().parents[1] / "source"
    model = (source / "effects/niagara.h").read_text(encoding="utf-8-sig")
    editor = (source / "editor/niagarawindow.cpp").read_text(encoding="utf-8-sig")
    start = editor.index("    void DeleteEmitter(")
    end = editor.index("\n    }\n", start) + len("\n    }")
    return r"""
#undef NDEBUG
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
using std::size_t;
using AssetHandle = uint64_t;
struct MaterialGraph {};
""" + model[model.index("    enum class ParameterType"):model.index("    struct Particle")] + r"""
struct { System Data; } document;
void SelectFirst() {}
""" + editor[start:end] + r"""
int main()
{
    using K = ModuleKind;
    for (auto kind : {K::ImpactSplitBurst, K::DeathEventSpawn, K::Initialize})
    for (bool enabled : {true, false})
    for (unsigned a = 0; a < 4; ++a)
    for (unsigned b = 0; b < 4; ++b)
    for (unsigned removed = 0; removed < 4; ++removed)
    {
        Module m;
        m.Kind = kind;
        m.Enabled = enabled;
        m.Secondary = {float(a), float(b), 2, 3};
        m.Value = {0, 12, 1, 1};
        m.ParameterName = "EventConfig";
        auto& emitters = document.Data.Emitters;
        emitters.clear();
        for (uint64_t id : {90, 73, 108, 31})
        {
            auto& e = emitters.emplace_back();
            e.Id = id;
            e.Modules.push_back(m);
        }
        auto before = emitters;
        DeleteEmitter(before[removed].Id);
        assert(emitters.size() == 3);
        for (const auto& e : emitters)
        {
            assert(e.Id != before[removed].Id);
            const auto& edited = e.Modules.at(0);
            assert(edited.Value == m.Value && edited.ParameterName == m.ParameterName);
            const unsigned count = kind == K::ImpactSplitBurst ? 2 : kind == K::DeathEventSpawn ? 1 : 0;
            bool lost = false;
            for (unsigned i = 0; i < m.Secondary.size(); ++i)
            {
                const auto slot = size_t(m.Secondary[i]);
                if (i >= count)
                    assert(edited.Secondary[i] == m.Secondary[i]);
                else if (slot == removed)
                {
                    lost = true;
                    assert(edited.Secondary[i] == 0);
                }
                else
                    assert(emitters.at(size_t(edited.Secondary[i])).Id == before[slot].Id);
            }
            assert(edited.Enabled == (enabled && !lost));
        }
    }
}
"""


def test_niagara_event_targets():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "test.cpp").write_text(fixture(), encoding="utf-8")
        if os.name == "nt":
            cmd = ["cl", "/nologo", "/std:c++20", "/EHsc", "/utf-8", "test.cpp"]
        else:
            cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "test.cpp", "-o", "test.exe"]
        subprocess.run(cmd, cwd=root, check=True, timeout=60)
        subprocess.run([root / "test.exe"], cwd=root, check=True, timeout=10)


if __name__ == "__main__":
    test_niagara_event_targets()

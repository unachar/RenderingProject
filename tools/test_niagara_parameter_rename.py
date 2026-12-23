"""Exercise Niagara parameter rebinding without ImGui or DirectX (C++20 compiler required)."""
import os
from pathlib import Path
import subprocess
import tempfile


def fixture():
    effects = Path(__file__).resolve().parents[1] / "source/effects"
    model = (effects / "niagara.h").read_text(encoding="utf-8-sig")
    source = (effects / "niagara.cpp").read_text(encoding="utf-8-sig")

    def function(signature, indent="        "):
        start = source.index(indent + signature)
        end = source.index("\n" + indent + "}\n", start)
        return source[start:end] + "\n}\n"

    return r"""
#undef NDEBUG
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
using std::size_t;
using AssetHandle = uint64_t;
enum class MaterialNodeKind { ScalarParameter, Vector2Parameter, VectorParameter, ColorParameter, Constant };
using Kind = MaterialNodeKind;
struct Node { MaterialNodeKind Kind; std::string Name; };
struct MaterialGraph { std::vector<Node> Nodes; };
""" + model[model.index("    enum class ParameterType"):model.index("    struct Particle")] + (
        # The names that parameters may not take.
        model[model.index("    struct BuiltinInput"):model.index("    std::span<const BuiltinInput>")]
        + source[source.index("        constexpr BuiltinInput Builtins[]"):source.index("        int ParticleInputComponents(")]
        + function("const Parameter* FindParameter(") + function("int ParticleInputComponents(")
        + function("bool ParameterNode(") + function("bool RenameParameter(", "    ")
    ) + r"""
int main()
{
    System system;
    system.Parameters = {{"Rate"}, {"Count"}};
    system.Emitters.resize(2);
    Module m;
    m.Kind = ModuleKind::CustomGraph;
    m.ExecutionStage = Stage::SystemUpdate;
    m.WriteParameter = "Rate";
    m.Graph.Nodes = {{Kind::ScalarParameter, "Rate"}, {Kind::Constant, "Rate"},
                     {Kind::ScalarParameter, "System.Time"}, {Kind::ScalarParameter, "Count"}};
    system.Modules.push_back(m);
    m.ExecutionStage = Stage::ParticleSpawn;
    m.WriteParameter.clear();
    m.ParameterName = "Rate";
    system.Emitters[0].Modules = {m, Module{}};
    m.ParameterName = "Count";
    system.Emitters[1].Modules = {m};
    const auto check = [&](const std::string& name) {
        assert(system.Parameters[0].Name == name && system.Parameters[1].Name == "Count");
        assert(system.Modules[0].WriteParameter == name && system.Modules[0].ParameterName.empty());
        assert(system.Emitters[0].Modules[0].ParameterName == name);
        assert(system.Emitters[0].Modules[0].WriteParameter.empty());
        assert(system.Emitters[0].Modules[1].ParameterName.empty());
        assert(system.Emitters[1].Modules[0].ParameterName == "Count");
        for (auto* module : {&system.Modules[0], &system.Emitters[0].Modules[0], &system.Emitters[1].Modules[0]})
        {
            auto& nodes = module->Graph.Nodes;
            assert(nodes[0].Name == name && nodes[1].Name == "Rate");
            assert(nodes[2].Name == "System.Time" && nodes[3].Name == "Count");
        }
    };
    for (const auto* draft : {"", "Count", "System.Time", "Particles.Age", "Particles.UserRate"})
    {
        assert(!RenameParameter(system, 0, draft));
        check("Rate");
    }
    assert(!RenameParameter(system, 2, "Missing"));
    assert(!RenameParameter(system, 0, std::string(257, 'x')));
    assert(RenameParameter(system, 0, "Count2"));
    check("Count2");
    assert(RenameParameter(system, 0, std::string(256, 'x')));
    check(std::string(256, 'x'));
}
"""


def test_niagara_parameter_rename():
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
    test_niagara_parameter_rename()

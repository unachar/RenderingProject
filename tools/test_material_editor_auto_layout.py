"""Compile the actual material editor's arrange operation with a headless node UI."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
editor = (root / "source/editor/materialgrapheditor.cpp").read_text(encoding="utf-8-sig")
graph = (root / "source/assets/materialgraph.cpp").read_text(encoding="utf-8-sig")
find = graph[graph.index("const MaterialGraphNode* MaterialGraph::FindPinNode("):
             graph.index("const MaterialGraphLink* MaterialGraph::RawInputLink(")]
begin = editor.index("    void MoveNode(MaterialGraphNode&")
end = editor.index("    void ApplyArrange(", begin)
template = Path(__file__).with_name("material_editor_auto_layout_fixture.cpp.in").read_text()
source = template.replace("// PRODUCTION_FIND_PIN", find.replace("if (pin == 0)", "++ownerQueries; if (pin == 0)", 1))
source = source.replace("// PRODUCTION_LAYOUT", editor[begin:end])
with tempfile.TemporaryDirectory() as temp:
    cpp = Path(temp) / "layout.cpp"
    exe = Path(temp) / "layout"
    cpp.write_text(source)
    subprocess.run([os.environ.get("CXX", "g++"), "-std=c++20", "-O2", "-Wall", "-Wextra",
                    "-I", str(root / "source/assets"), "-I", str(root / "External/ImGUI"),
                    str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

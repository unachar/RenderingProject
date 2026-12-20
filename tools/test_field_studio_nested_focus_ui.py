"""Exercise the production Earth focus picker with real Dear ImGui mouse input; no OS window or GPU."""
import os
import shlex
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
IMGUI = ROOT / "External" / "ImGUI"
PRELUDE = r"""
#include "imgui.h"
#include "rendering/field/fieldstudiobake.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
"""
MAIN = r"""
int main()
{
    ImGui::CreateContext();
    auto& io=ImGui::GetIO();
    io.IniFilename=nullptr;
    io.DisplaySize={800,600};
    io.DeltaTime=1.f/60;
    io.Fonts->AddFontDefault();
    unsigned char* pix=nullptr; int w,h;
    io.Fonts->GetTexDataAsRGBA32(&pix,&w,&h);
    assert(pix);
    namespace N=UnifiedField::PlanetNestedEarth;
    N::Focus focus{};
    ImVec2 origin{},reset{};
    float side=0;
    auto frame=[&](ImVec2 mouse,bool pressed,bool locked=false)
    {
        io.AddMousePosEvent(mouse.x,mouse.y);
        io.AddMouseButtonEvent(0,pressed);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({8,8});
        ImGui::SetNextWindowSize({560,480});
        ImGui::Begin("Earth authoring");
        origin=ImGui::GetCursorScreenPos();
        side=ImGui::GetFontSize()*12;
        ImGui::BeginDisabled(locked);
        bool changed=DrawNestedEarthFocus(focus);
        const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
        reset={(a.x+b.x)*.5f,(a.y+b.y)*.5f};
        ImGui::EndDisabled();
        ImGui::End(); ImGui::Render();
        return changed;
    };
    frame({0,0},false); frame({0,0},false);
    auto point=[&](float u,float v){return ImVec2{origin.x+(1+u)*side*.5f,origin.y+(1-v)*side*.5f};};
    auto click=[&](ImVec2 p,bool locked){ frame(p,false,locked); frame(p,true,locked); frame(p,false,locked); };
    click(point(.45f,.30f),true);
    assert(focus.u==0 && focus.v==0);
    const auto p=point(.25f,-.125f);
    frame(p,false);assert(frame(p,true));
    assert(focus.u>0 && focus.v<0 && !(focus.u%4) && !(focus.v%4));
    const auto original=focus;
    frame(point(.125f,.25f),true);
    assert(focus.u<original.u && focus.v>0);
    const auto dragged=focus;
    frame(point(.95f,-.90f),true);
    assert(focus.u==dragged.u && focus.v==dragged.v);
    frame(point(.95f,-.90f),false);
    click(reset,true); assert(focus.u==dragged.u && focus.v==dragged.v);
    click(reset,false); assert(!focus.u && !focus.v);
    assert(ImGui::GetDrawData() && ImGui::GetDrawData()->TotalVtxCount>0);
    namespace S=UnifiedField::FieldStudioBake;
    S::GlobeFocus global{};
    ImVec2 seam{},zero{},west{},north{};
    auto globeFrame=[&](ImVec2 mouse,bool pressed,bool locked=false)
    {
        io.AddMousePosEvent(mouse.x,mouse.y);
        io.AddMouseButtonEvent(0,pressed);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({8,8});
        ImGui::SetNextWindowSize({560,480});
        ImGui::Begin("Global focus");
        const auto top=ImGui::GetCursorScreenPos();
        const float h=ImGui::GetFrameHeight(), width=ImGui::CalcItemWidth();
        west={top.x+.15f*width,top.y+h*.5f};
        north={top.x+.85f*width,top.y+ImGui::GetFrameHeightWithSpacing()+h*.5f};
        ImGui::BeginDisabled(locked);
        const bool changed=DrawCrossFaceEarthFocus(global);
        const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();
        zero={(a.x+b.x)*.5f,(a.y+b.y)*.5f};
        seam={top.x+5,zero.y};
        ImGui::EndDisabled(); ImGui::End(); ImGui::Render();
        return changed;
    };
    globeFrame({0,0},false); globeFrame({0,0},false);
    auto tap=[&](ImVec2 pos,bool locked=false)
    {
        globeFrame(pos,false,locked);
        const bool down=globeFrame(pos,true,locked);
        return globeFrame(pos,false,locked)||down;
    };
    assert(!tap(seam,true) && S::SameFocus(global,{}));
    assert(tap(seam) && S::SameFocus(global,{45,0}));
    assert(tap(west) && global.longitude<0 && global.latitude==0);
    assert(tap(north) && global.longitude<0 && global.latitude>0);
    assert(!tap(zero,true) && global.latitude>0);
    assert(tap(zero) && S::SameFocus(global,{}));
    ImGui::DestroyContext();
    std::puts("Field Studio nested Earth: real ImGui click, drag, rim rejection, disabled state and reset passed; global longitude/latitude, seam preset and reset passed.");
}
"""


def main():
    body = (ROOT / "source/editor/editorprocedural.cpp").read_text(encoding="utf-8-sig")
    body = body[body.index("    bool DrawCrossFaceEarthFocus("):body.index("    const char* FieldBakeError(")]
    with tempfile.TemporaryDirectory(prefix="field-studio-nested-") as folder:
        tmp = Path(folder)
        src, exe = tmp / "test.cpp", tmp / "test"
        src.write_text(PRELUDE + body + MAIN, encoding="utf-8")
        sources = [IMGUI / name for name in ("imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp")]
        subprocess.run([*shlex.split(os.environ.get("CXX", "c++")), "-std=c++20", "-O0", "-g0",
                        "-I", str(ROOT / "tools/field_mesh_bridge_cpu_test/stubs"), "-I", str(IMGUI), "-I", str(ROOT / "source"), str(src), *sources, "-o", str(exe)], check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    main()

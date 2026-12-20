"""Load and evaluate the actual planet material with the production graph tools.

From the repo root:
  JSONCPP_SOURCE=/path/to/jsoncpp python3 -B tools/test_planet_surface_material.py

With a full checkout, the existing JsonCpp dependency is found automatically.
The portable build uses a small PCH substitute for unused Windows entry points
and the supported inline fallback of the graph compiler's stack helper. It
does not exercise a renderer executable, D3D resource, or Windows thread.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
JSONCPP = Path(os.environ.get(
    "JSONCPP_SOURCE", ROOT / "External/RTXNS/external/donut/thirdparty/jsoncpp")).resolve()

PCH = r"""
#pragma once
#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>
using namespace std;
using DWORD=unsigned long;
using LPVOID=void*;
using HANDLE=void*;
using SIZE_T=size_t;
inline constexpr DWORD STACK_SIZE_PARAM_IS_A_RESERVATION=0;
inline constexpr DWORD INFINITE=0;
inline HANDLE CreateThread(void*, SIZE_T, DWORD(*)(LPVOID), LPVOID, DWORD, DWORD*) {return nullptr;}
inline DWORD WaitForSingleObject(HANDLE, DWORD) {return 0;}
inline void CloseHandle(HANDLE) {}
inline constexpr DWORD MOVEFILE_REPLACE_EXISTING=0;
inline bool MoveFileExW(const char*, const char*, DWORD) {std::abort();}
"""

TEST = r"""
#include "assets/assetregistry.h"
#include "assets/materialgraphcompiler.h"
#include "assets/materialgraphevaluator.h"
#include "rendering/field/planetmaterial.h"
#include "rendering/field/planetpatchpreview.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace F=UnifiedField;
namespace PM=F::PlanetMaterial;
namespace Evaluation=MaterialGraphEval;
namespace VM=MaterialGraphVm;
using Kind=MaterialNodeKind;
using Pin=MaterialOutputPin;
static unsigned checks;

static void Check(bool passed, const std::string& why)
{
    ++checks;
    if (!passed) throw std::runtime_error(why);
}

static const MaterialGraphNode& Node(const MaterialGraph& graph,std::string_view name)
{
    const auto found=std::find_if(graph.Nodes.begin(),graph.Nodes.end(),
        [name](const auto& node){return node.Name==name;});
    Check(found!=graph.Nodes.end(),std::string("Missing node: ")+std::string(name));
    return *found;
}

static F::Vec3 Unit(F::Vec3 v)
{
    const double length=std::hypot(v.x,v.y,v.z);
    return {v.x/length,v.y/length,v.z/length};
}

int main(int argc,char** argv)
try
{
    Check(argc==2,"expected repository directory");
    const auto root=std::filesystem::path(argv[1]);
    const auto materialPath=root/"asset/material/FieldStudio/PlanetSurfacePreview.material";
    Check(std::filesystem::is_regular_file(materialPath),"planet surface material asset missing");
    Check(std::filesystem::is_regular_file(materialPath.string()+".meta"),"material GUID sidecar missing");
    constexpr auto guid="guid:cba1f764e598720d";
    const auto handle=ParseAssetHandle(guid);
    Check(handle && FormatAssetHandle(handle)==guid,"invalid preset GUID");
    AssetRegistry registry(root/"asset");
    std::string error;
    const auto registered=registry.Register(materialPath,AssetType::Material,error);
    Check(registered==handle && registry.TypeOf(handle)==AssetType::Material &&
          registry.Resolve(handle)==materialPath,"wrong MaterialManager asset path/identity: "+error);

    MaterialAssetData material;
    Check(MaterialSerializer::Load(materialPath,material,error),error);
    Check(material.Surface==MaterialSurface::Opaque && material.Cull==MaterialCull::Back && material.DepthWrite &&
          material.Metallic==0 && material.Transmission==0 && material.ToonShading==0,"not ordinary opaque PBR");
    Check(std::all_of(material.Textures.begin(),material.Textures.end(),[](auto t){ return !t; }),
          "unexpected texture dependency");
    MaterialGraph graph;
    Check(MaterialGraph::Load(materialPath.string()+".graph.json",graph,error),error);
    Check(graph.Settings.RuntimeEvaluation && graph.Settings.SolidSpace==1 &&
          graph.Settings.Mode==static_cast<int>(MaterialGraphMode::Opaque) && !graph.Settings.IsPostProcess(),
          "does not use world-space built-in PBR runtime graph");
    Check(std::none_of(graph.Nodes.begin(),graph.Nodes.end(),[](const auto& x) {
        return x.Texture || x.Kind==Kind::CustomHLSL || x.Kind==Kind::VertexColor || x.Kind==Kind::HeightGradient ||
               x.Kind==Kind::LocalPosition || x.Kind==Kind::ObjectPosition;
    }),"graph relies on an external, preview-only, or chunk-relative input");
    MaterialGraph roundTrip;
    Check(MaterialGraph::Deserialize(graph.Serialize(),roundTrip,error),error);
    Check(roundTrip.Serialize()==graph.Serialize(),"material graph serialization changed");
    const auto program=VM::Compile(roundTrip,{});
    Check(program.Success && program.WorldSolidSpace && !program.UsesView && !program.UsesTime &&
          program.Instructions<=42 && program.Registers<=12,"runtime graph compile/budget: "+program.Error);
    const auto hlsl=MaterialGraphCompiler::Generate(roundTrip);
    Check(hlsl.Success,hlsl.Error);

    const auto& graphOutput=Node(graph,"Material Output");
    const auto& soil=Node(graph,"Soil color");
    const auto& sand=Node(graph,"Shore color");
    const auto& rock=Node(graph,"Rock color");
    Check(soil.Kind==Kind::ColorParameter && sand.Kind==Kind::ColorParameter && rock.Kind==Kind::ColorParameter,
          "palette isn't editable");
    const auto outputColor=[&](){
        const auto* link=graph.InputLink(graphOutput.InputPins.at(static_cast<size_t>(Pin::BaseColor)));
        Check(link!=nullptr,"missing Base Color binding");
        const auto* source=graph.FindPinNode(link->SourcePin);
        Check(source!=nullptr,"broken Base Color input");
        return source->Id;
    }();

    Evaluation::Topology topology;
    Evaluation::BuildTopology(graph,topology);
    Evaluation::Evaluator evaluator(graph,topology,{});
    const auto eval=[&](std::string_view name){ return evaluator.Node(topology.Index.at(Node(graph,name).Id)).V[0]; };
    constexpr double radius=6371000;
    constexpr double units=F::PlanetPatchPreview::MetresPerWorldUnit;
    constexpr F::Vec3 axes[]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,1,1},{-1,2,-3}};
    constexpr double heights[]={-250,-45,-24,-4,0,4,24,45,1300};
    constexpr double slopes[]={0.30,0.55,0.725,0.90,1.00};
    float loGrain=1,hiGrain=0;
    double maxAltitudeError=0,maxWeightError=0;
    unsigned cases=0;
    for (const auto axis:axes)
        for (const double h:heights)
            for (const double cosine:slopes)
            {
                ++cases;
                const auto up=Unit(axis);
                const auto along=std::abs(up.y)<0.9 ? Unit({-up.z,0,up.x}) : Unit({up.y,-up.x,0});
                const double tilt=std::sqrt(1-cosine*cosine);
                const F::Vec3 n{up.x*cosine+along.x*tilt,up.y*cosine+along.y*tilt,up.z*cosine+along.z*tilt};
                const double d=(radius+h)/units;
                Evaluation::Context context;
                context.Position[0]=static_cast<float>(up.x*d);
                context.Position[1]=static_cast<float>(up.y*d-radius/units);
                context.Position[2]=static_cast<float>(up.z*d);
                context.Normal[0]=static_cast<float>(n.x);
                context.Normal[1]=static_cast<float>(n.y);
                context.Normal[2]=static_cast<float>(n.z);
                evaluator.Reset(context);

                const auto altitude=eval("Radial altitude (m)");
                const auto cover=eval("Cover by radial slope");
                const auto beach=eval("Shore band");
                const auto grain=eval("Planet-locked 3D grain");
                const auto c=evaluator.Node(topology.Index.at(outputColor));
                loGrain=(std::min)(loGrain,grain);
                hiGrain=(std::max)(hiGrain,grain);
                const double altitudeError=std::abs(altitude-h);
                maxAltitudeError=(std::max)(maxAltitudeError,altitudeError);
                Check(std::isfinite(altitude) && altitudeError<=1.5,"wrong local height in float");
                PM::Result reference;
                // Deliberately neither snow nor arid climate: compare the
                // pure radial slope/height terms without fabricating weather.
                Check(PM::Evaluate({altitude,cosine,F::Sample::TemperatureKelvin(283.15),
                      F::Sample::MoistureMassFraction(.020)}, {}, reference)==PM::Status::Ok,"CPU reference refused input");
                const auto& w=reference.weights;
                Check(w.snow==0 && std::abs(w.rock-(1-cover))<1e-5 &&
                       std::abs(w.sand-cover*beach)<1e-5,"rock / shore masks don't match PlanetMaterial");
                maxWeightError=(std::max)(maxWeightError,std::abs(w.sand-cover*beach));
                Check(c.N==4 && c.V[3]==1.0f && std::isfinite(grain),"invalid opaque Base Color");
                const auto expectedGain=0.88f+0.24f*grain;
                for (unsigned channel=0;channel<3;++channel)
                {
                    const double weighted=(w.rock*rock.Value[channel]+w.sand*sand.Value[channel]+
                                           w.soil*soil.Value[channel])*expectedGain;
                    Check(std::abs(c.V[channel]-weighted)<1e-5,"wrong painted blend");
                }
                // FieldMeshBridge assigns different face UVs. Neither the
                // weights nor the grain may respond to those UV changes.
                context.UV[0]=12.25f;
                context.UV[1]=-4.75f;
                evaluator.Reset(context);
                const auto b=evaluator.Node(topology.Index.at(outputColor));
                Check(std::equal(c.V,c.V+4,b.V),"material swims with patch UV");
            }
    Check(hiGrain-loGrain>.2f,"seam/phase probe cannot distinguish grain sampling");
    Evaluation::Context centre;
    centre.Position[1]=-static_cast<float>(radius/units);
    evaluator.Reset(centre);
    const auto centreColor=evaluator.Node(topology.Index.at(outputColor));
    Check(centreColor.N==4 && std::all_of(centreColor.V,centreColor.V+4,[](float x){return std::isfinite(x);}),
          "degenerate radial direction is not finite");
    std::cout<<"Planet surface preview material: "<<checks<<" checks; "<<cases<<" radial evaluations; "
             <<program.Instructions<<" VM instructions/"<<program.Registers<<" registers; max altitude error "
             <<maxAltitudeError<<" m; max mask error "<<maxWeightError<<'\n';
    return EXIT_SUCCESS;
}
catch(const std::exception& e)
{
    std::cerr<<e.what()<<'\n';
    return EXIT_FAILURE;
}
"""


def main():
    if not (ROOT / "asset/material/FieldStudio/PlanetSurfacePreview.material").is_file():
        raise SystemExit("planet surface material asset missing")
    if not (JSONCPP / "include/json/json.h").is_file():
        raise SystemExit("Set JSONCPP_SOURCE to the existing JsonCpp source checkout.")
    with tempfile.TemporaryDirectory(prefix="planet-surface-material-") as name:
        tmp = Path(name)
        test = tmp / "planet_surface_material.cpp"
        (tmp / "pch.h").write_text(PCH, encoding="utf-8")
        test.write_text(TEST, encoding="utf-8")
        sources = [
            test,
            *(ROOT / "source/assets" / name for name in (
                "assetregistry.cpp", "materialasset.cpp", "materialgraph.cpp",
                "materialgraphevaluator.cpp", "materialgraphcompiler.cpp")),
            ROOT / "source/procedural/proceduralstudio.cpp",
            *(JSONCPP / f"src/lib_json/json_{part}.cpp" for part in ("reader", "value", "writer")),
        ]
        exe = tmp / "planet_surface_material"
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run([*compiler, "-std=c++20", "-O0", "-pthread", "-include", "vector", "-I", str(tmp),
                        "-I", str(ROOT / "source"), "-I", str(JSONCPP / "include"),
                        *map(str, sources), "-o", str(exe)], cwd=ROOT, check=True)
        subprocess.run([str(exe), str(ROOT)], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()

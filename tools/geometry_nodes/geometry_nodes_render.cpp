// サンプルグラフ（または .geograph ファイル）を評価し、Vulkan で描いて PNG に保存する
//   geometry_nodes_render --export <dir>            サンプルを JSON で書き出す
//   geometry_nodes_render --reference <out.md>      ノード一覧の文書を、実装から作る
//   geometry_nodes_render <spv> <sample|file> <out.png> [--mode solid|normal|wire] [--time 秒] [--yaw r] [--pitch r] [--margin m]
#include "previewrenderer.h"
#include "samplegraphs.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace GeoTool;

// 名前・説明・ソケットは NodeLibrary が持つ値そのもの。手で書いた一覧と実装がずれることがない
static int WriteReference(const char* path)
{
    std::ofstream out(path, std::ios::binary);
    const auto& library = NodeLibrary::Get();
    size_t shown = 0, gpu = 0;
    for (const auto& d : library.All())
        ++shown, gpu += d.GpuCapable;
    out << "# ノード一覧\n\n`geometry_nodes_render --reference` が実装（NodeLibrary）から作った文書。手で編集しない。\n\n"
        << "全 " << shown << " 種類。「GPU」は、式の部分を GPU 用の命令列にできるノード（" << gpu << " 種類）。\n"
        << "入力の `*` は Field（要素ごとに違う値）を受け取れることを、（）は既定値を表す。\n";
    const auto number = [](float v) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.4g", double(v));
        return std::string(text);
    };
    for (const auto& category : library.Categories())
    {
        out << "\n## " << category << "\n\n| ノード | 説明 | 設定 | 入力 | 出力 |\n|---|---|---|---|---|\n";
        for (const auto& d : library.All())
        {
            if (d.Category != category)
                continue;
            out << "| **" << d.Name << "**" << (d.GpuCapable ? " `GPU`" : "") << " | " << d.Description << " | ";
            for (size_t i = 0; i < d.Properties.size(); ++i)
            {
                const auto& p = d.Properties[i];
                out << (i ? "<br>" : "") << p.Name;
                for (size_t k = 0; k < p.Options.size(); ++k)
                    out << (k ? " / " : ": ") << p.Options[k];
            }
            out << " | ";
            for (size_t i = 0; i < d.Sockets.Inputs.size(); ++i)
            {
                const auto& s = d.Sockets.Inputs[i];
                out << (i ? "<br>" : "") << s.Name << (s.Use == SocketUse::Field ? "*" : "") << " _" << TypeName(s.Type) << "_";
                const auto& v = s.Default.Number;
                if (s.Implicit)
                    out << "（" << s.Implicit << "）";
                else if (s.Type == SocketType::Float || s.Type == SocketType::Int)
                    out << "（" << (s.Angle ? number(v.x * 57.29578f) + "°" : number(v.x)) << "）";
                else if (s.Type == SocketType::Bool)
                    out << "（" << (v.x > 0 ? "オン" : "オフ") << "）";
                else if (s.Type == SocketType::Vector)
                    out << "（" << number(v.x) << ", " << number(v.y) << ", " << number(v.z) << "）";
            }
            out << " | ";
            for (size_t i = 0; i < d.Sockets.Outputs.size(); ++i)
                out << (i ? "<br>" : "") << d.Sockets.Outputs[i].Name << " _" << TypeName(d.Sockets.Outputs[i].Type) << "_";
            out << " |\n";
        }
    }
    return out ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc >= 3 && !std::strcmp(argv[1], "--reference"))
        return WriteReference(argv[2]);
    if (argc >= 3 && !std::strcmp(argv[1], "--export"))
    {
        std::filesystem::create_directories(argv[2]);
        for (const auto& s : Samples())
        {
            Document d = s.Build();
            for (const auto& m : d.Sanitize())
                std::printf("%s: %s\n", s.File, m.c_str());
            std::ofstream(std::filesystem::path(argv[2]) / (std::string(s.File) + ".geograph"), std::ios::binary) << d.ToJson() << '\n';
        }
        return 0;
    }
    if (argc < 4)
        return std::printf("usage: geometry_nodes_render <spv> <sample|file> <out.png>\n"), 1;
    PreviewSettings view;
    Document document;
    float margin = 1;
    const std::string name = argv[2];
    bool found = false;
    for (const auto& s : Samples())
        if (name == s.File)
            document = s.Build(), view.Camera.Yaw = s.Yaw, view.Camera.Pitch = s.Pitch, margin = s.Margin, found = true;
    if (!found)
    {
        std::ifstream in(name, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        std::string error;
        if (!Document::FromJson(text.str(), document, error))
            return std::printf("%s: %s\n", name.c_str(), error.c_str()), 1;
    }
    EvalSettings settings;
    Float3 target;
    bool hasTarget = false;
    for (int i = 4; i + 1 < argc; i += 2)
    {
        const std::string key = argv[i], value = argv[i + 1];
        if (key == "--time") settings.Time = std::stod(value), settings.Frame = int(settings.Time * 60);
        else if (key == "--yaw") view.Camera.Yaw = std::stof(value);
        else if (key == "--pitch") view.Camera.Pitch = std::stof(value);
        else if (key == "--margin") margin = std::stof(value);
        else if (key == "--target") std::sscanf(value.c_str(), "%f,%f,%f", &target.x, &target.y, &target.z), hasTarget = true;
        else if (key == "--mode") view.Mode = value == "solid" ? ShadeMode::Solid : (value == "normal" ? ShadeMode::Normal : (value == "wire" ? ShadeMode::Wire : ShadeMode::Rendered));
        else if (key == "--set") // 名前=値
            settings.Parameters[value.substr(0, value.find('='))].Number = {std::stof(value.substr(value.find('=') + 1)), 0, 0, 1};
    }
    Evaluator evaluator;
    const EvalResult result = evaluator.Run(document, settings);
    for (const auto& g : document.Graphs)
        for (const auto& n : g.Nodes)
            if (const NodeReport* r = result.Report(0, n.Id); r && &g == &document.Root())
                for (const auto& m : r->Messages)
                    std::printf("%s: %s\n", n.Type.c_str(), m.Text.c_str());
    OutputSettings outputSettings;
    const RenderOutput output = BuildRenderOutput(result.Geometry, outputSettings);
    VulkanDevice device(argv[1]);
    PreviewRenderer renderer(device);
    renderer.SetScene(output);
    view.Camera.Frame(renderer.SceneBounds(), margin);
    if (hasTarget)
        view.Camera.Target = target;
    const ImagePtr image = renderer.Render(view);
    SavePng(argv[3], image->Width, image->Height, device.ReadImage(*image).data());
    std::printf("%s: evaluated %d nodes in %.0f ms, %zu unique / %zu drawn triangles, %zu instances (%u visible)%s, validation errors %d\n", name.c_str(), result.Executed, result.Milliseconds, output.Triangles, output.DrawnTriangles,
                output.Instances, renderer.Stats.VisibleInstances, result.HasError ? ", EVALUATION ERROR" : "", device.ValidationErrors());
    return result.HasError || device.ValidationErrors() ? 1 : 0;
}

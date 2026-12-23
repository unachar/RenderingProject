// グラフの評価時間を測る。Markdown の表で出力する
//   geometry_nodes_bench <.geograph ...>
// 初回 = キャッシュ無し / 変更なし = 同じ内容をもう一度 / 値の変更 = 公開パラメーターの Seed を 1 増やす
#include "../../source/geometrynodes/geometryoutput.h"
#include "../../source/geometrynodes/graphevaluator.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

using namespace GeoNodes;

int main(int argc, char** argv)
{
    constexpr int kRuns = 3; // 最も速い回を採る（ほかのプロセスの影響を除くため）
    const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    std::printf("| graph | nodes | first ms | unchanged ms | parameter change ms | conversion ms | triangles drawn | instances | cache MB |\n|---|---|---|---|---|---|---|---|---|\n");
    for (int i = 1; i < argc; ++i)
    {
        std::ifstream in(argv[i], std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        Document d;
        std::string error, name = argv[i];
        if (!Document::FromJson(text.str(), d, error))
            return std::printf("%s: %s\n", argv[i], error.c_str()), 1;
        name = name.substr(name.find_last_of('/') + 1);
        double first = 1e9, same = 1e9, change = 1e9, convert = 1e9;
        size_t nodes = 0, cache = 0;
        for (const auto& g : d.Graphs)
            nodes += g.Nodes.size();
        RenderOutput output;
        for (int run = 0; run < kRuns; ++run)
        {
            Evaluator evaluator;
            EvalSettings settings;
            double t = now();
            const EvalResult result = evaluator.Run(d, settings);
            first = (std::min)(first, now() - t), t = now();
            if (result.HasError)
                return std::printf("%s: evaluation error\n", name.c_str()), 1;
            output = BuildRenderOutput(result.Geometry);
            convert = (std::min)(convert, now() - t), t = now();
            evaluator.Run(d, settings);
            same = (std::min)(same, now() - t);
            for (const auto& input : d.Root().Inputs)
                if (input.Id == "seed" || input.Name == "Seed")
                {
                    SocketValue v = input.Default;
                    v.Number.x += 1, settings.Parameters[input.Id] = v;
                }
            if (!settings.Parameters.empty())
                t = now(), evaluator.Run(d, settings), change = (std::min)(change, now() - t);
            cache = evaluator.CacheBytes();
        }
        std::printf("| %s | %zu | %.0f | %.2f | %s | %.0f | %zu | %zu | %.0f |\n", name.c_str(), nodes, first, same, change < 1e9 ? std::to_string(static_cast<int>(change + 0.5)).c_str() : "—", convert, output.DrawnTriangles, output.Instances, double(cache) / 1048576);
    }
}

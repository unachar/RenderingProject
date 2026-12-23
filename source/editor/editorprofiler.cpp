#include "pch.h"
#include "editorprofiler.h"
#include "editorworkspace.h"
#include "gpumemorybudget.h"
#include "proceduralinstances.h"
#include "profilerview.h"
#include "rendergraphinspector.h"
#include "rendergraphview.h"
#include "renderprofiler.h"
#include <cmath>

namespace
{
    ProfilerSnapshot Collect()
    {
        const auto& frame = RenderProfiler::GetLatest();
        ProfilerSnapshot out;
        out.Serial = frame.Serial;
        out.CpuMs = frame.CpuRenderMs, out.GpuMs = frame.GpuRenderMs, out.GpuValid = frame.GpuTimingValid;
        out.FrameMs = std::isfinite(frame.FrameIntervalMs) ? frame.FrameIntervalMs : 0;
        out.DroppedEvents = frame.DroppedGpuEvents;
        // 区間の時刻は GPU のティック。長さ（ms）が分かっている区間から、1 ティックの長さを求める
        uint64_t origin = UINT64_MAX;
        double millisecondsPerTick = 0;
        for (const auto& e : frame.GpuEvents)
        {
            if (!e.Interval.Valid || e.Interval.End <= e.Interval.Begin)
                continue;
            origin = (std::min)(origin, e.Interval.Begin);
            if (e.InclusiveMs && *e.InclusiveMs > 0)
                millisecondsPerTick = (std::max)(millisecondsPerTick, *e.InclusiveMs / static_cast<double>(e.Interval.End - e.Interval.Begin));
        }
        for (const auto& e : frame.GpuEvents)
            if (e.Interval.Valid && e.Interval.End > e.Interval.Begin)
                out.Events.push_back({e.Name, static_cast<double>(e.Interval.Begin - origin) * millisecondsPerTick,
                                      static_cast<double>(e.Interval.End - e.Interval.Begin) * millisecondsPerTick, e.Depth});
        for (const auto& p : frame.Passes)
            out.Passes.push_back({p.Name, p.CpuMs, p.GpuMs, p.GpuExclusiveMs, p.DrawCalls});
        const auto& c = frame.Calls;
        const auto count = [&](const char* name, uint64_t value) { out.Counters.emplace_back(name, std::to_string(value)); };
        count("描画命令（直接）", c.DrawCalls + c.IndexedDrawCalls), count("描画したインスタンス", c.DrawnInstances);
        count("ExecuteIndirect", c.ExecuteIndirectCalls), count("間接描画の最大命令数", c.IndirectMaxCommands);
        count("Dispatch", c.DispatchCalls), count("スレッドグループ", c.DispatchThreadGroups);
        count("PSO の切り替え", c.PipelineStateBinds), count("ディスクリプターテーブル（描画）", c.GraphicsDescriptorTableBinds);
        count("ディスクリプターテーブル（Compute）", c.ComputeDescriptorTableBinds), count("バリア", c.ResourceBarrierCount), count("バリアの発行回数", c.ResourceBarrierCalls);
        if (frame.PipelineStatisticsValid)
            count("頂点（IA）", frame.Pipeline.IAVertices), count("三角形（IA）", frame.Pipeline.IAPrimitives), count("ピクセルシェーダーの実行", frame.Pipeline.PSInvocations);
        const auto& memory = GpuMemoryBudget::Stats;
        if (memory.Valid)
        {
            out.MemoryUsed = memory.Usage, out.MemoryBudget = memory.Budget;
            UINT64 instances = 0;
            for (const auto& set : ProceduralInstances::Sets())
                instances += set->GpuBytes();
            out.MemoryParts = {{"テクスチャ", memory.TextureBytes},
                               {"Virtual Geometry のページ", frame.Streaming.PoolBytes},
                               {"ジオメトリグラフのインスタンス", instances}};
            std::erase_if(out.MemoryParts, [](const auto& part) { return part.Bytes == 0; });
        }
        return out;
    }
}

void EditorProfiler::Draw()
{
    static ProfilerView view;
    if (RenderProfiler::HasLatest())
        view.Push(Collect());
    ImGui::SetNextWindowSize(ImVec2(900, 560), ImGuiCond_FirstUseEver);
    if (EditorWindowRegistry::BeginEditorWindow("プロファイラー", &s_Visible))
        view.Draw();
    ImGui::End();
}

void EditorProfiler::DrawGraph()
{
    ImGui::SetNextWindowSize(ImVec2(900, 420), ImGuiCond_FirstUseEver);
    const bool open = EditorWindowRegistry::BeginEditorWindow("Render Graph", &s_GraphVisible);
    RenderGraphInspector::SetEnabled(s_GraphVisible && open); // 見えている間だけ記録する
    RenderGraphInspector::EndFrame();
    if (open)
        RenderGraphView::Draw(RenderGraphInspector::Take());
    ImGui::End();
}

#pragma once
// 実行された RenderGraph の中身（パス・リソースの寿命・バリア・一時メモリ）を写し取り、エディターで見る。
// ウィンドウを開いている間だけ記録する
#include "rendergraph.h"
#include "rendergraphsnapshot.h"

class RenderGraphInspector
{
  public:
    static void SetEnabled(bool enabled);
    static std::vector<RenderGraphSnapshot> Take(); // 最後に終わったフレームの分
    static void EndFrame();

  private:
    static void Capture(const RenderGraph& graph, const uint32_t* barriersPerPass);
};

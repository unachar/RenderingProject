#pragma once
#include "../effects/niagara.h"

namespace ax::NodeEditor
{
    struct EditorContext;
}

namespace NiagaraGraph
{
    // キャンバス上の操作ボタン（ミニマップ / 最大化）が切り替える、ウィンドウ側の表示状態
    struct ViewState
    {
        bool& Maximized;
        bool& ShowMinimap;
        bool& ShowValues;
    };

    // ノードに出す値と、選べるパラメーターの元になるデータ。Particle が無ければ値は出さない
    struct Source
    {
        const Niagara::System& System;
        const Niagara::Particle* Particle = nullptr;
        float Time = 0.0f;
    };

    // 呼び出し側が編集履歴を記録する。マテリアルのデータモデルとキャンバスを共有する。
    bool Draw(Niagara::Module& module, ax::NodeEditor::EditorContext* context, std::string& diagnostic, ViewState& view,
              const Source& source);
}

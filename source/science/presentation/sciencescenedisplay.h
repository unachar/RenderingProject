#pragma once

namespace Science
{
    // Science シーンの表示：シーンのマテリアルが asset/texture/Science/ のテクスチャを使っていれば、
    // 対応する科学計算の結果をそのテクスチャへ毎秒数回書き込む（同じ SRV 番号のまま差し替える）。
    // シーン側はテクスチャのパスで表示したい現象を選ぶだけで、専用のコンポーネントは要らない。
    //
    // シーンが初めて現象のテクスチャを使ったとき、その現象のソルバーを有効にする（ScienceStudio で止めてもよい）。
    class ScienceSceneDisplay
    {
    public:
        // 主スレッドで、ScienceEngine::Update の後に呼ぶ
        static void Update(double wallSeconds);
    };
}

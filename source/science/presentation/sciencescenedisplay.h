#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace Science
{
    struct NaturalScienceComponent;
    struct SceneSimulationSettings;
    // Science シーンの表示：シーンのマテリアルが asset/texture/Science/ のテクスチャを使っていれば、
    // 対応する科学計算の結果をそのテクスチャへ毎秒数回書き込む（同じ SRV 番号のまま差し替える）。
    // シーンに NaturalScience があればその設定を使い、従来の表示テクスチャもそのまま扱う。
    class ScienceSceneDisplay
    {
    public:
        static const SceneSimulationSettings* PrepareScene();
        static void RestartScene();
        static std::size_t OutputCount();
        static const char* OutputName(std::size_t output);
        static std::string OutputPath(std::size_t output);
        static bool IsOutputTexture(std::string_view path);
        static void EnableOutput(NaturalScienceComponent& component, std::size_t output);
        // 主スレッドで、ScienceEngine::Update の後に呼ぶ
        static void Update(double wallSeconds);
    };
}

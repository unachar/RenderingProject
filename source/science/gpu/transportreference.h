#pragma once

#include "science/core/validationreport.h"

#include <array>
#include <vector>

namespace Science
{
    // GPU 輸送ソルバー（shader/hlsl/ScienceTransportCS.hlsl）と同じ式の CPU 参照実装。
    // float で同じ順に計算し、GPU の結果と比べる基準にする。
    struct TransportGrid
    {
        int SizeX = 0;
        int SizeY = 0;
        int SizeZ = 0;
        float CellMeters = 1.0f;

        size_t Count() const
        {
            return static_cast<size_t>(SizeX) * SizeY * SizeZ;
        }
        size_t Index(int x, int y, int z) const
        {
            return (static_cast<size_t>(z) * SizeY + y) * SizeX + x;
        }
    };

    // セミラグランジュ移流（出発点を 1 段でさかのぼり、三線形補間）
    void AdvectReference(const TransportGrid& grid, const std::vector<float>& source,
                         const std::vector<std::array<float, 3>>& velocity, float timeStep, std::vector<float>& destination);
    // 陽解法の拡散（7 点ラプラシアン、x, z 周期、y は勾配 0）。安定条件 D Δt / h² ≤ 1/6。
    void DiffuseReference(const TransportGrid& grid, const std::vector<float>& source, float diffusivity, float timeStep,
                          std::vector<float>& destination);

    // GPU 比較用の試験問題：ガウス分布の塊を、剛体回転と上昇流の速度場で運びながら拡散させる。
    struct TransportProblem
    {
        TransportGrid Grid{64, 48, 64, 100.0f};
        float TimeStep = 5.0f;
        float Diffusivity = 50.0f; // m²/s（雲解像モデルの渦拡散係数と同程度）
        int Steps = 20;
        std::vector<float> Initial;
        std::vector<std::array<float, 3>> Velocity;

        static TransportProblem Make();
        static TransportProblem Make(const TransportGrid& grid, float angularSpeed, float verticalSpeed, float radiusCells);
        // CPU で Steps 回（移流 → 拡散）進めた結果
        std::vector<float> SolveOnCpu() const;
    };

    // 拡散の解析解（周期領域のガウス分布の広がり）と総量の保存を CPU 参照実装で確かめる。
    ValidationReport RunTransportValidation();
}

#pragma once
// Field と SDF を平らにした命令列。CPU（256 要素ずつ）と GPU（GeometryNodesProgram.hlsli）が同じ列を実行する。
#include "geometryset.h"
#include "../../shader/hlsl/GeometryNodesOps.hlsli"
#include <functional>

namespace GeoNodes
{
    struct Instruction // HLSL の GeoInstruction と同じ 80 バイト
    {
        uint32_t Op = 0, Dst = 0, A = 0, B = 0, C = 0, Table = 0, Lanes = 1, Pad = 0;
        float P[12]{};
    };
    static_assert(sizeof(Instruction) == 80);

    using RampTable = std::shared_ptr<const std::array<Float4, GEO_LUT_SIZE>>;

    class Program
    {
      public:
        std::vector<Instruction> Code;
        std::vector<uint32_t> Outputs; // 出力ごとのレジスター番号
        uint32_t Registers = 0;
        std::vector<RampTable> Ramps;
        std::vector<std::shared_ptr<const Volume>> Grids;
        uint32_t InputCount = 0;

        // GPU の上限に収まるか
        bool FitsGpu() const { return Registers <= GEO_MAX_REGISTERS && Code.size() <= GEO_MAX_INSTRUCTIONS; }

        struct Inputs
        {
            const Float3* Positions = nullptr; // 無ければ 0
            const Float3* Normals = nullptr;
            const std::vector<GArray>* Arrays = nullptr;
            size_t FirstIndex = 0; // INDEX 命令が返す値の先頭
        };
        // count 要素を評価し、出力 o のレーン l を write(o, begin, n, lanes[4]) で受け取る。parallel なら呼び出しは並列
        using Sink = std::function<void(size_t output, size_t begin, size_t n, const float* const lanes[4])>;
        void Run(size_t count, const Inputs& inputs, const Sink& sink, bool parallel = true) const;
        // 1 出力のスカラー版（SDF 用）
        void RunScalar(const Float3* positions, size_t count, float* out, bool parallel = true) const;
    };

    // SSA で命令を積み、Finish でレジスターを割り当てる
    class ProgramBuilder
    {
      public:
        using Value = uint32_t; // 命令の番号
        static constexpr Value kNone = UINT32_MAX;

        Value Emit(uint32_t op, uint32_t lanes, Value a = kNone, Value b = kNone, Value c = kNone,
                   std::initializer_list<float> parameters = {}, uint32_t table = 0);
        Value Constant(const Float4& v, uint32_t lanes);
        Value Position();
        uint32_t AddRamp(const RampTable& ramp);
        uint32_t AddGrid(const std::shared_ptr<const Volume>& grid);
        uint32_t AddInput() { return m_Program.InputCount++; }
        Program Finish(const std::vector<Value>& outputs);

      private:
        Program m_Program;
        std::vector<std::pair<uint64_t, Value>> m_Lookup; // 共通部分式の除去（ハッシュ順でなく線形探索のバケット）
        Value m_Position = kNone;
    };
}

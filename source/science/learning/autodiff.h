#pragma once

#include "science/core/validationreport.h"

#include <cstddef>
#include <vector>

namespace Science
{
    // 逆モードの自動微分（テープ方式）。演算を記録し、Backward で出力から入力へ勾配を逆伝播する。
    //   Tape tape; Var x = tape.Input(2.0); Var y = x * x + sin(x); tape.Backward(y); tape.Gradient(x);
    class Tape;

    struct Var
    {
        Tape* Owner = nullptr;
        size_t Id = 0;

        double Value() const;
    };

    class Tape
    {
    public:
        Var Input(double value);
        Var Constant(double value);
        void Backward(const Var& output);
        double Gradient(const Var& variable) const;
        double Value(const Var& variable) const
        {
            return m_Nodes[variable.Id].Value;
        }
        void Clear()
        {
            m_Nodes.clear();
        }
        size_t Size() const
        {
            return m_Nodes.size();
        }

        // 1 引数・2 引数の演算を記録する（偏微分は呼び出し側が渡す）
        Var Unary(const Var& a, double value, double derivative);
        Var Binary(const Var& a, const Var& b, double value, double derivativeA, double derivativeB);

    private:
        struct Node
        {
            double Value = 0.0;
            size_t Parents[2] = {0, 0};
            double Partials[2] = {0.0, 0.0};
            int ParentCount = 0;
            double Adjoint = 0.0;
        };
        std::vector<Node> m_Nodes;
    };

    Var operator+(const Var& a, const Var& b);
    Var operator-(const Var& a, const Var& b);
    Var operator*(const Var& a, const Var& b);
    Var operator/(const Var& a, const Var& b);
    Var operator*(double a, const Var& b);
    Var operator+(const Var& a, double b);
    Var exp(const Var& a);
    Var log(const Var& a);
    Var sin(const Var& a);
    Var tanh(const Var& a);

    // 微分可能な 1 次元の熱伝導（陽解法）。熱拡散率 α から、最後の温度分布と観測値の二乗誤差を返す。
    // 逆問題：観測した温度分布から α を勾配降下法で推定する。
    struct InverseHeatResult
    {
        double TrueDiffusivity = 0.0;
        double EstimatedDiffusivity = 0.0;
        double FinalLoss = 0.0;
        int Iterations = 0;
    };
    InverseHeatResult SolveInverseHeatProblem(double trueDiffusivity, double initialGuess);

    // 小さなニューラルネット（1 入力・tanh 16 ユニット・1 出力）で物理式を近似する代理モデル（Neural Surrogate）。
    // 例：Bolton 1980 の飽和水蒸気圧 e_s(T) = 6.112 exp(17.67 T / (T + 243.5)) hPa、−40..40 °C。
    class TinySurrogate
    {
    public:
        static constexpr int HiddenUnits = 16;

        // 入力・出力は内部で [−1, 1] 付近へ正規化する
        void Train(const std::vector<double>& inputs, const std::vector<double>& targets, int epochs, double learningRate);
        double Predict(double input) const;

    private:
        double Forward(double normalizedInput, double* hidden) const;

        double m_InputCenter = 0.0, m_InputScale = 1.0;
        double m_OutputCenter = 0.0, m_OutputScale = 1.0;
        double m_W1[HiddenUnits] = {}, m_B1[HiddenUnits] = {}, m_W2[HiddenUnits] = {};
        double m_B2 = 0.0;
    };

    //  1. 自動微分の勾配と中心差分
    //  2. 熱伝導の逆問題で推定した拡散率
    //  3. 代理モデルの相対誤差（RMS）
    ValidationReport RunLearningValidation();
}

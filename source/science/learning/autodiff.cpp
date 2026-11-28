#include "autodiff.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    double Var::Value() const
    {
        return Owner->Value(*this);
    }

    Var Tape::Input(double value)
    {
        m_Nodes.push_back({value});
        return {this, m_Nodes.size() - 1};
    }

    Var Tape::Constant(double value)
    {
        return Input(value);
    }

    Var Tape::Unary(const Var& a, double value, double derivative)
    {
        Node node;
        node.Value = value;
        node.Parents[0] = a.Id;
        node.Partials[0] = derivative;
        node.ParentCount = 1;
        m_Nodes.push_back(node);
        return {this, m_Nodes.size() - 1};
    }

    Var Tape::Binary(const Var& a, const Var& b, double value, double derivativeA, double derivativeB)
    {
        Node node;
        node.Value = value;
        node.Parents[0] = a.Id;
        node.Parents[1] = b.Id;
        node.Partials[0] = derivativeA;
        node.Partials[1] = derivativeB;
        node.ParentCount = 2;
        m_Nodes.push_back(node);
        return {this, m_Nodes.size() - 1};
    }

    void Tape::Backward(const Var& output)
    {
        for (Node& node : m_Nodes)
        {
            node.Adjoint = 0.0;
        }
        m_Nodes[output.Id].Adjoint = 1.0;
        // 記録の逆順に辿れば、各ノードの随伴は使われる前に確定している
        for (size_t index = output.Id + 1; index-- > 0;)
        {
            const Node& node = m_Nodes[index];
            for (int parent = 0; parent < node.ParentCount; ++parent)
            {
                m_Nodes[node.Parents[parent]].Adjoint += node.Partials[parent] * node.Adjoint;
            }
        }
    }

    double Tape::Gradient(const Var& variable) const
    {
        return m_Nodes[variable.Id].Adjoint;
    }

    Var operator+(const Var& a, const Var& b)
    {
        return a.Owner->Binary(a, b, a.Value() + b.Value(), 1.0, 1.0);
    }
    Var operator-(const Var& a, const Var& b)
    {
        return a.Owner->Binary(a, b, a.Value() - b.Value(), 1.0, -1.0);
    }
    Var operator*(const Var& a, const Var& b)
    {
        return a.Owner->Binary(a, b, a.Value() * b.Value(), b.Value(), a.Value());
    }
    Var operator/(const Var& a, const Var& b)
    {
        const double inverse = 1.0 / b.Value();
        return a.Owner->Binary(a, b, a.Value() * inverse, inverse, -a.Value() * inverse * inverse);
    }
    Var operator*(double a, const Var& b)
    {
        return b.Owner->Unary(b, a * b.Value(), a);
    }
    Var operator+(const Var& a, double b)
    {
        return a.Owner->Unary(a, a.Value() + b, 1.0);
    }
    Var exp(const Var& a)
    {
        const double value = std::exp(a.Value());
        return a.Owner->Unary(a, value, value);
    }
    Var log(const Var& a)
    {
        return a.Owner->Unary(a, std::log(a.Value()), 1.0 / a.Value());
    }
    Var sin(const Var& a)
    {
        return a.Owner->Unary(a, std::sin(a.Value()), std::cos(a.Value()));
    }
    Var tanh(const Var& a)
    {
        const double value = std::tanh(a.Value());
        return a.Owner->Unary(a, value, 1.0 - value * value);
    }

    namespace
    {
        constexpr int RodCells = 32;
        constexpr int RodSteps = 3000; // dt = 0.02 s：α ≤ 2e-4 m²/s まで陽解法が安定（α dt / dx² ≤ 0.5）
        constexpr double RodLength = 0.1;   // m
        constexpr double RodDuration = 60.0; // s

        // 両端 0 °C・初期は中央が熱い棒の温度分布を陽解法で進め、観測との二乗誤差を返す（テープに記録する）
        Var RodLoss(Tape& tape, const Var& diffusivity, const std::vector<double>& observed, std::vector<double>* final)
        {
            const double dx = RodLength / RodCells;
            const double dt = RodDuration / RodSteps;
            std::vector<Var> temperature;
            for (int i = 0; i < RodCells; ++i)
            {
                const double x = (i + 0.5) * dx;
                temperature.push_back(tape.Constant(100.0 * std::sin(3.14159265358979 * x / RodLength)));
            }
            const Var factor = (dt / (dx * dx)) * diffusivity;
            const Var zero = tape.Constant(0.0);
            for (int step = 0; step < RodSteps; ++step)
            {
                std::vector<Var> next = temperature;
                for (int i = 0; i < RodCells; ++i)
                {
                    const Var left = i > 0 ? temperature[i - 1] : zero - temperature[i];            // 端で 0 になる鏡像
                    const Var right = i + 1 < RodCells ? temperature[i + 1] : zero - temperature[i];
                    next[i] = temperature[i] + factor * (left + right - 2.0 * temperature[i]);
                }
                temperature.swap(next);
            }
            Var loss = tape.Constant(0.0);
            for (int i = 0; i < RodCells; ++i)
            {
                if (final)
                {
                    final->push_back(temperature[i].Value());
                }
                if (!observed.empty())
                {
                    const Var difference = temperature[i] + -observed[i];
                    loss = loss + difference * difference;
                }
            }
            return loss;
        }

        double SaturationVaporPressure(double celsius)
        {
            return 6.112 * std::exp(17.67 * celsius / (celsius + 243.5)); // Bolton 1980 [hPa]
        }
    }

    InverseHeatResult SolveInverseHeatProblem(double trueDiffusivity, double initialGuess)
    {
        InverseHeatResult result;
        result.TrueDiffusivity = trueDiffusivity;
        std::vector<double> observed;
        {
            Tape tape;
            RodLoss(tape, tape.Input(trueDiffusivity), {}, &observed);
        }
        // 拡散率は 1e-5 m²/s 程度なので、対数 log α を変数にして勾配降下する（Gauss–Newton 風に勾配を正規化）
        double logAlpha = std::log(initialGuess);
        double loss = 0.0;
        int iteration = 0;
        for (; iteration < 200; ++iteration)
        {
            Tape tape;
            const Var parameter = tape.Input(logAlpha);
            const Var value = RodLoss(tape, exp(parameter), observed, nullptr);
            tape.Backward(value);
            loss = value.Value();
            const double gradient = tape.Gradient(parameter);
            if (loss < 1.0e-14 || gradient == 0.0)
            {
                break;
            }
            // 最小値 0 の 2 次関数 L = c (u − u*)² なら u − u* = 2 L / L'。少し控えめに 1.5 L / L' だけ進める。
            const double step = std::clamp(1.5 * loss / gradient, -0.5, 0.5);
            logAlpha -= step;
        }
        result.EstimatedDiffusivity = std::exp(logAlpha);
        result.FinalLoss = loss;
        result.Iterations = iteration;
        return result;
    }

    double TinySurrogate::Forward(double input, double* hidden) const
    {
        double output = m_B2;
        for (int unit = 0; unit < HiddenUnits; ++unit)
        {
            hidden[unit] = std::tanh(m_W1[unit] * input + m_B1[unit]);
            output += m_W2[unit] * hidden[unit];
        }
        return output;
    }

    void TinySurrogate::Train(const std::vector<double>& inputs, const std::vector<double>& targets, int epochs,
                              double learningRate)
    {
        const auto [inMin, inMax] = std::minmax_element(inputs.begin(), inputs.end());
        const auto [outMin, outMax] = std::minmax_element(targets.begin(), targets.end());
        m_InputCenter = 0.5 * (*inMin + *inMax);
        m_InputScale = 0.5 * (*inMax - *inMin);
        m_OutputCenter = 0.5 * (*outMin + *outMax);
        m_OutputScale = 0.5 * (*outMax - *outMin);
        // 決定的な初期値：隠れユニットの境目を入力範囲に均等に並べる
        for (int unit = 0; unit < HiddenUnits; ++unit)
        {
            const double center = -1.0 + 2.0 * (unit + 0.5) / HiddenUnits;
            m_W1[unit] = (unit % 2 ? 2.0 : -2.0);
            m_B1[unit] = -m_W1[unit] * center;
            m_W2[unit] = 0.0;
        }
        m_B2 = 0.0;

        // Adam（Kingma & Ba 2015）でまとめて（全データの勾配で）学習する
        constexpr int ParameterCount = 3 * HiddenUnits + 1;
        double moment[ParameterCount] = {}, velocity[ParameterCount] = {};
        const double beta1 = 0.9, beta2 = 0.999, epsilon = 1.0e-8;
        for (int epoch = 1; epoch <= epochs; ++epoch)
        {
            double gradient[ParameterCount] = {};
            for (size_t sample = 0; sample < inputs.size(); ++sample)
            {
                const double x = (inputs[sample] - m_InputCenter) / m_InputScale;
                const double y = (targets[sample] - m_OutputCenter) / m_OutputScale;
                double hidden[HiddenUnits];
                const double error = Forward(x, hidden) - y; // d(½ e²)/d出力
                for (int unit = 0; unit < HiddenUnits; ++unit)
                {
                    const double backHidden = error * m_W2[unit] * (1.0 - hidden[unit] * hidden[unit]);
                    gradient[unit] += backHidden * x;                     // W1
                    gradient[HiddenUnits + unit] += backHidden;           // B1
                    gradient[2 * HiddenUnits + unit] += error * hidden[unit]; // W2
                }
                gradient[3 * HiddenUnits] += error; // B2
            }
            double* parameters[ParameterCount];
            for (int unit = 0; unit < HiddenUnits; ++unit)
            {
                parameters[unit] = &m_W1[unit];
                parameters[HiddenUnits + unit] = &m_B1[unit];
                parameters[2 * HiddenUnits + unit] = &m_W2[unit];
            }
            parameters[3 * HiddenUnits] = &m_B2;
            const double correction1 = 1.0 - std::pow(beta1, epoch);
            const double correction2 = 1.0 - std::pow(beta2, epoch);
            for (int index = 0; index < ParameterCount; ++index)
            {
                const double g = gradient[index] / inputs.size();
                moment[index] = beta1 * moment[index] + (1.0 - beta1) * g;
                velocity[index] = beta2 * velocity[index] + (1.0 - beta2) * g * g;
                *parameters[index] -= learningRate * (moment[index] / correction1) /
                                      (std::sqrt(velocity[index] / correction2) + epsilon);
            }
        }
    }

    double TinySurrogate::Predict(double input) const
    {
        double hidden[HiddenUnits];
        return Forward((input - m_InputCenter) / m_InputScale, hidden) * m_OutputScale + m_OutputCenter;
    }

    ValidationReport RunLearningValidation()
    {
        ValidationReport report;
        // 1. f(x, y) = x y + sin(x) exp(y) / (1 + x²) の勾配
        const double x0 = 0.7, y0 = -0.3;
        const auto f = [](double x, double y) { return x * y + std::sin(x) * std::exp(y) / (1.0 + x * x); };
        Tape tape;
        const Var x = tape.Input(x0);
        const Var y = tape.Input(y0);
        const Var value = x * y + sin(x) * exp(y) / (x * x + 1.0);
        tape.Backward(value);
        const double h = 1.0e-6;
        const double numericX = (f(x0 + h, y0) - f(x0 - h, y0)) / (2.0 * h);
        const double numericY = (f(x0, y0 + h) - f(x0, y0 - h)) / (2.0 * h);
        report.push_back({"自動微分 ∂f/∂x と中心差分", tape.Gradient(x), numericX, 1.0e-8, "", "中心差分 h = 1e-6"});
        report.push_back({"自動微分 ∂f/∂y と中心差分", tape.Gradient(y), numericY, 1.0e-8, "", "中心差分 h = 1e-6"});

        // 2. 熱伝導の逆問題：α = 2e-5 m²/s（鋼に近い）を、3 倍ずれた初期推定から求める
        const InverseHeatResult inverse = SolveInverseHeatProblem(2.0e-5, 6.0e-5);
        report.push_back({"熱伝導の逆問題で推定した拡散率", inverse.EstimatedDiffusivity / inverse.TrueDiffusivity, 1.0, 1.0e-3,
                          "真値 = 1", "微分可能シミュレーション"});

        // 3. 代理モデル：飽和水蒸気圧。値が 0.2–74 hPa と 2 桁以上変わるので、対数 ln e_s を学習する。
        std::vector<double> inputs, targets;
        for (int i = 0; i <= 80; ++i)
        {
            inputs.push_back(-40.0 + i);
            targets.push_back(std::log(SaturationVaporPressure(-40.0 + i)));
        }
        TinySurrogate surrogate;
        surrogate.Train(inputs, targets, 6000, 0.01);
        double squared = 0.0;
        int count = 0;
        for (double t = -39.5; t < 40.0; t += 1.0) // 学習に使っていない点で評価する
        {
            const double expected = SaturationVaporPressure(t);
            const double relative = (std::exp(surrogate.Predict(t)) - expected) / expected;
            squared += relative * relative;
            ++count;
        }
        report.push_back({"代理モデルの飽和水蒸気圧 −40..40 °C の相対誤差（RMS）", std::sqrt(squared / count), 0.0, 0.05, "",
                          "Bolton 1980 の式"});
        return report;
    }
}

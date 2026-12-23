#include "pch.h"
#include "unablueprint.h"
#include "unacompiler.h"
#include "unacompilestack.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <utility>

// ============================================================================
// ブループリント → UNA ソースの変換
//  ・実行ピン（白い線）は文（if / while / 関数呼び出し）に、データピンは式に変換する
//  ・実行ピンを持つノードの出力値は、グローバル変数（__bo<ノード>_<ピン>）に入れて後から読めるようにする
//    （UE でも実行ノードの出力は 1 回計算して保持され、純粋ノードは使うたびに計算される）
//  ・複数の線が合流するノードは補助関数（__bpx_<ノード>_<ピン>）にして、コードの重複を防ぐ
//  ・Delay などの時間待ちは OnUpdate の中で残り時間を数えて、0 になったら続きを実行する
//  ・ノードの実行回数を __bx<ノード> に数え、エディターが実行中の線を光らせるのに使う
// ============================================================================
namespace Una::Blueprint
{
    namespace
    {
        struct Expr
        {
            std::string Code;
            PinType Type = PinType::Float;
        };

        struct Line
        {
            std::string Text;
            std::string Graph;
            uint32_t Node = 0;
        };

        const std::set<std::string>& ReservedNames()
        {
            static const std::set<std::string> names = {
                "if", "else", "for", "while", "switch", "case", "default", "break", "continue", "return", "true",
                "false", "null", "nullptr", "auto", "const", "public", "private", "class", "struct", "void", "bool",
                "int", "float", "float2", "float3", "float4", "string", "Entity", "Transform", "Physics", "Light",
                "Material", "Camera", "Move", "AnimationModel", "self", "transform", "OnStart", "OnUpdate",
                "OnDestroy", "OnFixedUpdate", "OnCollisionEnter", "OnCollisionStay", "OnCollisionExit",
                "OnTriggerEnter", "OnTriggerStay", "OnTriggerExit", "Math", "Input", "World", "Time", "Random", "Audio", "Matter", "Debug", "GetComponent",
                "HasComponent", "AddComponent"};
            return names;
        }

        bool IsValidIdentifier(const std::string& name)
        {
            if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])))
            {
                return false;
            }
            for (const char c : name)
            {
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                {
                    return false;
                }
            }
            return name.rfind("__", 0) != 0 && !ReservedNames().count(name);
        }

        bool IsSimpleIdentifier(const std::string& code)
        {
            if (code.empty() || std::isdigit(static_cast<unsigned char>(code[0])))
            {
                return false;
            }
            return std::all_of(code.begin(), code.end(),
                               [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
        }

        std::string FormatFloat(float value)
        {
            if (!std::isfinite(value))
            {
                value = 0.0f;
            }
            char buffer[48];
            snprintf(buffer, sizeof(buffer), "%.7g", value);
            std::string text = buffer;
            if (text.find_first_of(".e") == std::string::npos)
            {
                text += ".0";
            }
            return text + "f";
        }

        std::vector<float> ParseFloats(const std::string& text)
        {
            std::vector<float> values;
            std::stringstream stream(text);
            std::string part;
            while (std::getline(stream, part, ','))
            {
                values.push_back(static_cast<float>(std::atof(part.c_str())));
            }
            return values;
        }

        std::string QuoteString(const std::string& text)
        {
            std::string out = "\"";
            for (const char c : text)
            {
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                    out += c;
                }
                else if (c == '\n')
                {
                    out += "\\n";
                }
                else
                {
                    out += c;
                }
            }
            return out + "\"";
        }

        // メンバーアクセスの前に置ける形にする（a + b なら括弧で囲む）
        std::string Postfix(const std::string& code)
        {
            const bool needsParens = code.find(' ') != std::string::npos || (!code.empty() && (code[0] == '-' || code[0] == '!'));
            return needsParens ? "(" + code + ")" : code;
        }

        std::string ComponentAccessOnSelf(PinType type)
        {
            if (type == PinType::Transform)
            {
                return "transform";
            }
            return std::string("GetComponent<") + PinTypeCodeName(type) + ">()";
        }

        std::string LiteralFor(PinType type, const std::string& value)
        {
            switch (type)
            {
                case PinType::Bool:
                    return value == "true" || value == "1" ? "true" : "false";
                case PinType::Int:
                    return std::to_string(std::atoi(value.c_str()));
                case PinType::Float:
                    return FormatFloat(static_cast<float>(std::atof(value.c_str())));
                case PinType::Float2:
                case PinType::Float3:
                case PinType::Float4:
                {
                    const int dimension = GetVectorDimension(ToValueType(type));
                    std::vector<float> values = ParseFloats(value);
                    values.resize(static_cast<size_t>(dimension), 0.0f);
                    std::string code = std::string(PinTypeCodeName(type)) + "(";
                    for (int i = 0; i < dimension; ++i)
                    {
                        code += (i ? ", " : "") + FormatFloat(values[static_cast<size_t>(i)]);
                    }
                    return code + ")";
                }
                case PinType::String:
                    return QuoteString(value);
                case PinType::Entity:
                    return value.empty() ? "null" : "World::FindEntity(" + QuoteString(value) + ")";
                default:
                    if (IsArrayPinType(type))
                    {
                        // 要素は ; で区切る。1 成分の数値は , でもよい
                        const PinType element = ArrayElementPinType(type);
                        const bool commas = element == PinType::Bool || element == PinType::Int || element == PinType::Float;
                        std::string code = "[";
                        std::string item;
                        std::stringstream stream(value);
                        std::string text = value;
                        if (commas)
                        {
                            std::replace(text.begin(), text.end(), ',', ';');
                        }
                        stream.str(text);
                        while (std::getline(stream, item, ';'))
                        {
                            const size_t begin = item.find_first_not_of(" \t\n");
                            const size_t end = item.find_last_not_of(" \t\n");
                            item = begin == std::string::npos ? "" : item.substr(begin, end - begin + 1);
                            code += (code.size() > 1 ? ", " : "") + LiteralFor(element, item);
                        }
                        return code + "]";
                    }
                    if (IsComponentPinType(type) && !value.empty())
                    {
                        return "World::FindEntity(" + QuoteString(value) + ").GetComponent<" + PinTypeCodeName(type) + ">()";
                    }
                    return "null";
            }
        }

        class Generator
        {
          public:
            explicit Generator(const Asset& asset) : m_Asset(asset) {}

            GeneratedSource Run()
            {
                ValidateNames();
                GenerateEventGraph();
                for (const auto& graph : m_Asset.Graphs)
                {
                    if (graph.Kind == GraphKind::Function)
                    {
                        GenerateFunctionGraph(graph);
                    }
                }
                Assemble();
                return std::move(m_Out);
            }

          private:
            const Asset& m_Asset;
            GeneratedSource m_Out;
            const CompileStack m_Stack;

            // 出力先（関数本体ごとに切り替える）
            std::vector<Line>* m_Lines = nullptr;
            int m_Indent = 0;
            const Graph* m_Graph = nullptr;
            uint32_t m_CurrentNode = 0;
            bool m_InFunctionGraph = false;
            size_t m_LineBudget = 0;

            std::vector<Line> m_GlobalLines;
            std::set<std::string> m_DeclaredGlobals;
            std::vector<std::vector<Line>> m_Functions;
            std::set<std::string> m_SelectHelpers;

            // 合流ノードの補助関数
            std::map<std::pair<uint32_t, uint32_t>, std::string> m_Helpers;
            std::set<std::pair<uint32_t, uint32_t>> m_HelpersInProgress;
            // 実行の循環検出（ノード, 入力ピン）
            std::vector<std::pair<uint32_t, uint32_t>> m_ExecStack;
            std::vector<uint32_t> m_PureStack;
            std::set<uint32_t> m_ReportedNodes;

            // ------------------------------------------------------------ 診断
            void Error(uint32_t node, const std::string& message)
            {
                if (node != 0 && !m_ReportedNodes.insert(node).second)
                {
                    return; // 同じノードのエラーは 1 つだけ
                }
                m_Out.Diagnostics.push_back({m_Graph ? m_Graph->Name : std::string(), node, false, message});
            }

            bool CanDescend(uint32_t node)
            {
                if (m_Stack.HasRoom())
                {
                    return true;
                }
                Error(node, "ブループリントの入れ子が深すぎます。処理を別の関数に分けてください。");
                return false;
            }

            void Warning(uint32_t node, const std::string& message)
            {
                m_Out.Diagnostics.push_back({m_Graph ? m_Graph->Name : std::string(), node, true, message});
            }

            // ------------------------------------------------------------ 出力
            void Emit(const std::string& text)
            {
                if (!m_Lines)
                {
                    return;
                }
                if (m_LineBudget > 0)
                {
                    --m_LineBudget;
                    if (m_LineBudget == 0)
                    {
                        Error(m_CurrentNode, "グラフが大きすぎます。合流が多い処理は関数やカスタムイベントに分けてください");
                    }
                }
                m_Lines->push_back({std::string(static_cast<size_t>(m_Indent) * 4, ' ') + text,
                                    m_Graph ? m_Graph->Name : std::string(), m_CurrentNode});
            }

            void Open(const std::string& text)
            {
                Emit(text);
                Emit("{");
                ++m_Indent;
            }

            void Close()
            {
                --m_Indent;
                Emit("}");
            }

            void DeclareGlobal(PinType type, const std::string& name, const std::string& initializer = {})
            {
                if (!m_DeclaredGlobals.insert(name).second)
                {
                    return;
                }
                const std::string init = initializer.empty() ? LiteralFor(type, DefaultFor(type)) : initializer;
                m_GlobalLines.push_back({std::string(PinTypeCodeName(type)) + " " + name + " = " + init + ";",
                                         m_Graph ? m_Graph->Name : std::string(), m_CurrentNode});
            }

            static std::string DefaultFor(PinType type)
            {
                switch (type)
                {
                    case PinType::Bool:
                        return "false";
                    case PinType::Int:
                        return "0";
                    case PinType::Float:
                        return "0";
                    default:
                        return {};
                }
            }

            // ------------------------------------------------------------ 名前の確認
            void ValidateNames()
            {
                std::set<std::string> used;
                const auto check = [&](const std::string& name, const char* what) {
                    if (!IsValidIdentifier(name))
                    {
                        Error(0, std::string(what) + "「" + name +
                                     "」の名前が使えません（英数字と _ のみ、先頭は英字。予約語と __ で始まる名前は不可）");
                    }
                    else if (!used.insert(name).second)
                    {
                        Error(0, std::string(what) + "「" + name + "」と同じ名前がほかにあります");
                    }
                };
                for (const auto& variable : m_Asset.Variables)
                {
                    check(variable.Name, "変数");
                }
                for (const auto& graph : m_Asset.Graphs)
                {
                    if (graph.Kind == GraphKind::Function)
                    {
                        check(graph.Name, "関数");
                        std::set<std::string> parameters;
                        for (const auto& parameter : graph.Inputs)
                        {
                            if (!IsValidIdentifier(parameter.Name) || !parameters.insert(parameter.Name).second)
                            {
                                Error(0, "関数「" + graph.Name + "」の引数「" + parameter.Name + "」の名前が使えません");
                            }
                        }
                    }
                }
                if (m_Asset.Graphs.empty())
                {
                    return;
                }
                for (const auto& node : m_Asset.Graphs.front().Nodes)
                {
                    if (node.Key == "Event.Custom")
                    {
                        check(node.Name, "カスタムイベント");
                    }
                }
            }

            // グラフごとのリンク索引。小規模・未到達のグラフでは直接走査する。
            struct Endpoint
            {
                uint32_t Id;
                const Link* Edge;
                const Node* Owner = nullptr;
                const Pin* Value = nullptr;
            };
            std::vector<Endpoint> m_Endpoints;
            size_t m_PinQueries = 0;

            void BeginGraph(const Graph& graph)
            {
                m_Graph = &graph;
                m_Endpoints.clear();
                m_PinQueries = 0;
            }

            void IndexLinks()
            {
                // 未接続ノード数や最大ピン ID ではなく、リンク数に比例する領域だけを使う。
                m_Endpoints.reserve(m_Graph->Links.size() * 2);
                for (const auto& link : m_Graph->Links)
                {
                    m_Endpoints.push_back({link.From, &link});
                    if (link.From != link.To)
                    {
                        m_Endpoints.push_back({link.To, &link});
                    }
                }
                // Edge は同じ Links 配列の要素。リンク ID ではなく元の配列順を保つ。
                std::sort(m_Endpoints.begin(), m_Endpoints.end(), [](const Endpoint& a, const Endpoint& b) {
                    return a.Id != b.Id ? a.Id < b.Id : a.Edge < b.Edge;
                });
                for (const auto& node : m_Graph->Nodes)
                {
                    for (const auto* pins : {&node.Inputs, &node.Outputs})
                    {
                        for (const auto& pin : *pins)
                        {
                            if (pin.Id < m_Endpoints.front().Id || pin.Id > m_Endpoints.back().Id)
                            {
                                continue;
                            }
                            auto first = std::ranges::lower_bound(m_Endpoints, pin.Id, {}, &Endpoint::Id);
                            if (first != m_Endpoints.end() && first->Id == pin.Id && !first->Owner)
                            {
                                first->Owner = &node;
                                first->Value = &pin;
                            }
                        }
                    }
                }
            }

            const Node* FindPinOwner(uint32_t id, const Pin** pin = nullptr)
            {
                // 到達する線が少ない場合は索引構築の方が高くつくため、必要になってから作る。
                // 大規模なグラフでも、索引を作るまでの線形探索回数は一定以下に抑える。
                constexpr size_t minLinks = 128;
                const size_t minQueries = std::clamp<size_t>(m_Graph->Links.size() / 8, 16, 128);
                if (m_Graph->Links.size() >= minLinks && ++m_PinQueries == minQueries)
                {
                    IndexLinks();
                }
                if (m_Endpoints.empty())
                {
                    return m_Graph->FindPinOwner(id, pin);
                }
                // 同一 ID が複数ある場合も、Graph::FindPinOwner と同じく最初のピンを使う。
                const auto first = std::ranges::lower_bound(m_Endpoints, id, {}, &Endpoint::Id);
                if (first == m_Endpoints.end() || first->Id != id)
                {
                    return m_Graph->FindPinOwner(id, pin);
                }
                if (pin)
                {
                    *pin = first->Value;
                }
                return first->Owner;
            }

            // データ入力は先頭、実行入力の合流判定は 2 本目で走査を打ち切れる。
            template <typename Visitor>
            void VisitLinks(uint32_t id, uint32_t Link::*side, Visitor visit) const
            {
                if (m_Endpoints.empty())
                {
                    for (const auto& link : m_Graph->Links)
                    {
                        if (link.*side == id && !visit(link))
                        {
                            return;
                        }
                    }
                    return;
                }
                auto it = std::ranges::lower_bound(m_Endpoints, id, {}, &Endpoint::Id);
                for (; it != m_Endpoints.end() && it->Id == id; ++it)
                {
                    if (it->Edge->*side == id && !visit(*it->Edge))
                    {
                        return;
                    }
                }
            }

            const Link* FindLinkTo(uint32_t id) const
            {
                const Link* found = nullptr;
                VisitLinks(id, &Link::To, [&](const Link& link) {
                    found = &link;
                    return false;
                });
                return found;
            }

            // ------------------------------------------------------------ ピンの評価
            const Pin* FindInput(const Node& node, const std::string& name) const
            {
                for (const auto& pin : node.Inputs)
                {
                    if (pin.Name == name)
                    {
                        return &pin;
                    }
                }
                return nullptr;
            }

            const Pin* FindOutput(const Node& node, const std::string& name) const
            {
                for (const auto& pin : node.Outputs)
                {
                    if (pin.Name == name)
                    {
                        return &pin;
                    }
                }
                return nullptr;
            }

            bool IsLinked(const Node& node, const std::string& inputName) const
            {
                const Pin* pin = FindInput(node, inputName);
                return pin && FindLinkTo(pin->Id) != nullptr;
            }

            const Node* LinkedSource(const Pin* input, const Pin** output = nullptr)
            {
                const Link* link = input ? FindLinkTo(input->Id) : nullptr;
                return link ? FindPinOwner(link->From, output) : nullptr;
            }

            Expr Coerce(const Expr& expr, PinType to, uint32_t node)
            {
                if (to == PinType::Wildcard || expr.Type == to)
                {
                    return expr;
                }
                if (expr.Type == PinType::Int && to == PinType::Float)
                {
                    return {"float(" + expr.Code + ")", to};
                }
                if (expr.Type == PinType::Float && to == PinType::Int)
                {
                    return {"int(" + expr.Code + ")", to};
                }
                if (to == PinType::String)
                {
                    if (expr.Type == PinType::String)
                    {
                        return expr;
                    }
                    return {"(\"\" + " + expr.Code + ")", to};
                }
                Error(node, std::string("型が合いません: ") + PinTypeDisplayName(expr.Type) + " → " + PinTypeDisplayName(to));
                return {LiteralFor(to, DefaultFor(to)), to};
            }

            // 未接続の入力ピンの値。Target ピンは UE と同じく self になる
            Expr Unconnected(const Pin& pin)
            {
                if (pin.Name == "Target" && pin.Default.empty())
                {
                    if (pin.Type == PinType::Entity)
                    {
                        return {"self", pin.Type};
                    }
                    if (IsComponentPinType(pin.Type))
                    {
                        return {ComponentAccessOnSelf(pin.Type), pin.Type};
                    }
                }
                return {LiteralFor(pin.Type, pin.Default), pin.Type};
            }

            Expr Input(const Node& node, const std::string& name, PinType want = PinType::Wildcard)
            {
                const Pin* pin = FindInput(node, name);
                if (!pin)
                {
                    Error(node.Id, "ピン「" + name + "」が見つかりません（ノードを作り直してください）");
                    return {LiteralFor(want, DefaultFor(want)), want};
                }
                const PinType target = want == PinType::Wildcard ? pin->Type : want;
                const Pin* source = nullptr;
                const Node* sourceNode = LinkedSource(pin, &source);
                if (!sourceNode || !source)
                {
                    return Coerce(Unconnected(*pin), target, node.Id);
                }
                return Coerce(Output(*sourceNode, *source), target, node.Id);
            }

            std::string In(const Node& node, const std::string& name, PinType want = PinType::Wildcard)
            {
                return Input(node, name, want).Code;
            }

            // 出力ピンの値
            Expr Output(const Node& node, const Pin& pin)
            {
                if (!CanDescend(node.Id))
                {
                    return {LiteralFor(pin.Type, DefaultFor(pin.Type)), pin.Type};
                }
                const NodeDefinition* def = FindDefinition(node.Key);
                if (!def)
                {
                    Error(node.Id, "不明なノードです: " + node.Key);
                    return {LiteralFor(pin.Type, DefaultFor(pin.Type)), pin.Type};
                }
                if (def->Op == NodeOp::Reroute)
                {
                    if (std::find(m_PureStack.begin(), m_PureStack.end(), node.Id) != m_PureStack.end())
                    {
                        Error(node.Id, "データの線が循環しています");
                        return {LiteralFor(pin.Type, DefaultFor(pin.Type)), pin.Type};
                    }
                    m_PureStack.push_back(node.Id);
                    Expr value = Input(node, "In", pin.Type);
                    m_PureStack.pop_back();
                    return value;
                }
                switch (def->Op)
                {
                    case NodeOp::EventTick:
                        return {"__bp_dt", PinType::Float};
                    case NodeOp::FunctionEntry:
                        return {"__p_" + pin.Name, pin.Type};
                    case NodeOp::VariableSet:
                        return {node.Name, pin.Type};
                    default:
                        break;
                }
                if (!IsPureNode(node))
                {
                    // 実行ノードの出力：実行したときに入れた値を読む
                    const std::string name = OutputVariableName(node.Id, pin.Name);
                    DeclareGlobal(pin.Type, name);
                    return {name, pin.Type};
                }
                if (std::find(m_PureStack.begin(), m_PureStack.end(), node.Id) != m_PureStack.end())
                {
                    Error(node.Id, "データの線が循環しています");
                    return {LiteralFor(pin.Type, DefaultFor(pin.Type)), pin.Type};
                }
                m_PureStack.push_back(node.Id);
                Expr value = PureExpression(node, *def, pin);
                m_PureStack.pop_back();
                return value;
            }

            std::string Arguments(const Node& node, const std::vector<ValueType>& types, size_t firstInput)
            {
                std::string args;
                size_t index = 0;
                for (size_t i = firstInput; i < node.Inputs.size() && index < types.size(); ++i)
                {
                    const Pin& pin = node.Inputs[i];
                    if (pin.Type == PinType::Exec || pin.Name == "Target")
                    {
                        continue;
                    }
                    args += (args.empty() ? "" : ", ") + In(node, pin.Name, FromValueType(types[index]));
                    ++index;
                }
                return args;
            }

            std::string StaticCall(const Node& node, const NodeDefinition& def)
            {
                const auto& function = *def.Static;
                std::string args;
                if (function.AcceptsAnySingleArgument)
                {
                    args = In(node, "Value", PinType::String);
                }
                else
                {
                    args = Arguments(node, function.ParameterTypes, 0);
                }
                return function.NamespaceName + "::" + function.FunctionName + "(" + args + ")";
            }

            std::string MethodCall(const Node& node, const NodeDefinition& def)
            {
                return Postfix(In(node, "Target")) + "." + def.Method->MethodName + "(" +
                       Arguments(node, def.Method->ParameterTypes, 0) + ")";
            }

            std::string UserFunctionCall(const Node& node)
            {
                const Graph* function = m_Asset.FindGraph(node.Name);
                if (!function || function->Kind != GraphKind::Function)
                {
                    Error(node.Id, "関数「" + node.Name + "」が見つかりません");
                    return {};
                }
                std::string args;
                for (const auto& parameter : function->Inputs)
                {
                    args += (args.empty() ? "" : ", ") + In(node, parameter.Name, parameter.Type);
                }
                return node.Name + "(" + args + ")";
            }

            std::string ComponentOn(const Node& node, const char* operation)
            {
                const std::string type = PinTypeCodeName(node.ValueType);
                if (!IsComponentPinType(node.ValueType))
                {
                    Error(node.Id, "コンポーネントの種類を選んでください");
                }
                if (!IsLinked(node, "Target"))
                {
                    if (std::string(operation) == "GetComponent")
                    {
                        return ComponentAccessOnSelf(node.ValueType);
                    }
                    return std::string(operation) + "<" + type + ">()";
                }
                return Postfix(In(node, "Target", PinType::Entity)) + "." + operation + "<" + type + ">()";
            }

            // 関数名に使える型名（float[] → floatArray）
            static std::string TypeIdentifier(PinType type)
            {
                std::string name = PinTypeCodeName(type);
                return IsArrayPinType(type) ? name.substr(0, name.size() - 2) + "Array" : name;
            }

            void AddHelperFunction(const std::vector<std::string>& text)
            {
                std::vector<Line> lines;
                for (const auto& line : text)
                {
                    lines.push_back({line, {}, 0});
                }
                m_Functions.push_back(std::move(lines));
            }

            // 範囲外でも止まらない取り出し
            std::string ArrayGetHelper(PinType element)
            {
                const std::string name = "__bpGet_" + TypeIdentifier(element);
                if (m_SelectHelpers.insert(name).second)
                {
                    const std::string type = PinTypeCodeName(element);
                    AddHelperFunction({type + " " + name + "(" + type + "[] items, int index)", "{",
                                       "    return index >= 0 && index < items.Length ? items[index] : " +
                                           LiteralFor(element, DefaultFor(element)) + ";",
                                       "}"});
                }
                return name;
            }

            std::string ArrayRandomHelper(PinType element)
            {
                const std::string get = ArrayGetHelper(element);
                const std::string name = "__bpRandom_" + TypeIdentifier(element);
                if (m_SelectHelpers.insert(name).second)
                {
                    const std::string type = PinTypeCodeName(element);
                    AddHelperFunction({type + " " + name + "(" + type + "[] items)", "{",
                                       "    return " + get + "(items, Random::RangeInt(0, items.Length));", "}"});
                }
                return name;
            }

            // 書き込むノードの配列。つながっていないと変更がどこにも残らない
            std::string ArrayTarget(const Node& node)
            {
                if (!IsLinked(node, "Array"))
                {
                    Error(node.Id, "Array に配列をつないでください");
                }
                return Postfix(In(node, "Array"));
            }

            std::string ArrayCallExpression(const Node& node, const NodeDefinition& def)
            {
                std::string arguments;
                for (const auto& pin : node.Inputs)
                {
                    if (pin.Type != PinType::Exec && pin.Name != "Array")
                    {
                        arguments += (arguments.empty() ? "" : ", ") + In(node, pin.Name);
                    }
                }
                return (def.Impure ? ArrayTarget(node) : Postfix(In(node, "Array"))) + "." + def.MethodName + "(" +
                       arguments + ")";
            }

            std::string FormatExpression(const Node& node)
            {
                std::string code = "(\"\"";
                std::string text;
                const auto flush = [&] {
                    if (!text.empty())
                    {
                        code += " + " + QuoteString(text);
                        text.clear();
                    }
                };
                for (size_t i = 0; i < node.Name.size(); ++i)
                {
                    const size_t close = node.Name[i] == '{' ? node.Name.find('}', i) : std::string::npos;
                    const std::string name = close == std::string::npos ? "" : node.Name.substr(i + 1, close - i - 1);
                    if (!name.empty() && FindInput(node, name))
                    {
                        flush();
                        code += " + " + In(node, name, PinType::String);
                        i = close;
                    }
                    else
                    {
                        text.push_back(node.Name[i]);
                    }
                }
                flush();
                return code + ")";
            }

            // 時刻 → 値の関数。EvaluateTimeline と同じ計算
            std::string TimelineHelper(const Node& node)
            {
                const std::string name = "__bptl" + std::to_string(node.Id);
                if (m_SelectHelpers.insert(name).second)
                {
                    const auto keys = TimelineKeys(node);
                    std::vector<std::string> lines = {"float " + name + "(float t)", "{"};
                    lines.push_back("    if (t <= " + FormatFloat(keys.front().Time) + ") return " +
                                    FormatFloat(keys.front().Value) + ";");
                    for (size_t i = 1; i < keys.size(); ++i)
                    {
                        const auto& a = keys[i - 1];
                        const auto& b = keys[i];
                        if (!(b.Time > a.Time))
                        {
                            continue; // 同じ時刻のキー：後のキーへ飛ぶ
                        }
                        std::string value = FormatFloat(a.Value);
                        if (node.Count != static_cast<int>(TimelineInterpolation::Step))
                        {
                            const std::string ratio =
                                "(t - " + FormatFloat(a.Time) + ") / " + FormatFloat(b.Time - a.Time);
                            value = "Math::Lerp(" + FormatFloat(a.Value) + ", " + FormatFloat(b.Value) + ", " +
                                    (node.Count == static_cast<int>(TimelineInterpolation::Smooth)
                                         ? "Math::SmoothStep(0.0f, 1.0f, " + ratio + ")"
                                         : ratio) +
                                    ")";
                        }
                        lines.push_back("    if (t < " + FormatFloat(b.Time) + ") return " + value + ";");
                    }
                    lines.push_back("    return " + FormatFloat(keys.back().Value) + ";");
                    lines.push_back("}");
                    AddHelperFunction(lines);
                }
                return name;
            }

            std::string SelectHelper(PinType type)
            {
                const std::string name = "__bpSelect_" + TypeIdentifier(type);
                if (m_SelectHelpers.insert(name).second)
                {
                    const std::string typeName = PinTypeCodeName(type);
                    std::vector<Line> lines;
                    const auto add = [&](const std::string& text) { lines.push_back({text, {}, 0}); };
                    add(typeName + " " + name + "(bool pickA, " + typeName + " a, " + typeName + " b)");
                    add("{");
                    add("    if (pickA)");
                    add("    {");
                    add("        return a;");
                    add("    }");
                    add("    return b;");
                    add("}");
                    m_Functions.push_back(std::move(lines));
                }
                return name;
            }

            Expr PureExpression(const Node& node, const NodeDefinition& def, const Pin& pin)
            {
                const PinType type = pin.Type;
                const auto binary = [&](const char* op) {
                    return Expr{"(" + In(node, "A", node.ValueType) + " " + op + " " + In(node, "B", node.ValueType) + ")",
                                type};
                };
                switch (def.Op)
                {
                    case NodeOp::VariableGet:
                        if (!m_Asset.FindVariable(node.Name))
                        {
                            Error(node.Id, "変数「" + node.Name + "」が見つかりません");
                            return {LiteralFor(type, DefaultFor(type)), type};
                        }
                        return {node.Name, type};
                    case NodeOp::CallFunction:
                    {
                        const std::string call = UserFunctionCall(node);
                        return {call.empty() ? LiteralFor(type, DefaultFor(type)) : call, type};
                    }
                    case NodeOp::CallStatic:
                        return {StaticCall(node, def), type};
                    case NodeOp::GetField:
                        return {Postfix(In(node, "Target")) + "." + def.Field->FieldName, type};
                    case NodeOp::CallMethod:
                        return {MethodCall(node, def), type};
                    case NodeOp::Self:
                        return {"self", PinType::Entity};
                    case NodeOp::SelfTransform:
                        return {"transform", PinType::Transform};
                    case NodeOp::GetComponent:
                        return {ComponentOn(node, "GetComponent"), type};
                    case NodeOp::HasComponent:
                        return {ComponentOn(node, "HasComponent"), PinType::Bool};
                    case NodeOp::Add:
                        return binary("+");
                    case NodeOp::Subtract:
                        return binary("-");
                    case NodeOp::Multiply:
                        return binary("*");
                    case NodeOp::Divide:
                        return binary("/");
                    case NodeOp::Modulo:
                        return binary("%");
                    case NodeOp::Negate:
                        return {"(-" + Postfix(In(node, "A", node.ValueType)) + ")", type};
                    case NodeOp::Equal:
                        return binary("==");
                    case NodeOp::NotEqual:
                        return binary("!=");
                    case NodeOp::Less:
                        return binary("<");
                    case NodeOp::LessEqual:
                        return binary("<=");
                    case NodeOp::Greater:
                        return binary(">");
                    case NodeOp::GreaterEqual:
                        return binary(">=");
                    case NodeOp::And:
                        return {"(" + In(node, "A") + " && " + In(node, "B") + ")", PinType::Bool};
                    case NodeOp::Or:
                        return {"(" + In(node, "A") + " || " + In(node, "B") + ")", PinType::Bool};
                    case NodeOp::Xor:
                        return {"(" + In(node, "A") + " != " + In(node, "B") + ")", PinType::Bool};
                    case NodeOp::Not:
                        return {"(!" + Postfix(In(node, "A")) + ")", PinType::Bool};
                    case NodeOp::ScaleVector:
                        return {"(" + In(node, "A", node.ValueType) + " * " + In(node, "B", PinType::Float) + ")", type};
                    case NodeOp::MakeVector:
                    {
                        std::string args;
                        for (const auto& input : node.Inputs)
                        {
                            args += (args.empty() ? "" : ", ") + In(node, input.Name, PinType::Float);
                        }
                        return {std::string(PinTypeCodeName(node.ValueType)) + "(" + args + ")", type};
                    }
                    case NodeOp::BreakVector:
                    {
                        std::string component = pin.Name;
                        std::transform(component.begin(), component.end(), component.begin(),
                                       [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
                        return {Postfix(In(node, "InVec", node.ValueType)) + "." + component, PinType::Float};
                    }
                    case NodeOp::ToString:
                        return Coerce(Input(node, "In"), PinType::String, node.Id);
                    case NodeOp::ToFloat:
                        return {"float(" + In(node, "In", PinType::Int) + ")", PinType::Float};
                    case NodeOp::ToInt:
                        return {"int(" + In(node, "In", PinType::Float) + ")", PinType::Int};
                    case NodeOp::ToBool:
                        return {"(" + In(node, "In") + (node.ValueType == PinType::Int ? " != 0)" : " != 0.0f)"),
                                PinType::Bool};
                    case NodeOp::Append:
                        return {"(" + In(node, "A", PinType::String) + " + " + In(node, "B", PinType::String) + ")",
                                PinType::String};
                    case NodeOp::Literal:
                        return Input(node, "Value");
                    case NodeOp::Select:
                    {
                        const std::string helper = SelectHelper(node.ValueType);
                        return {helper + "(" + In(node, "PickA", PinType::Bool) + ", " + In(node, "A", node.ValueType) +
                                    ", " + In(node, "B", node.ValueType) + ")",
                                type};
                    }
                    case NodeOp::ArrayMake:
                    {
                        std::string items;
                        for (const auto& input : node.Inputs)
                        {
                            items += (items.empty() ? "" : ", ") + In(node, input.Name, node.ValueType);
                        }
                        // 空の配列にも型が要る
                        return {items.empty() ? std::string(PinTypeCodeName(type)) + "(0)" : "[" + items + "]", type};
                    }
                    case NodeOp::ArrayGet:
                        return {ArrayGetHelper(node.ValueType) + "(" + In(node, "Array") + ", " + In(node, "Index") + ")",
                                type};
                    case NodeOp::ArrayRandom:
                        return {ArrayRandomHelper(node.ValueType) + "(" + In(node, "Array") + ")", type};
                    case NodeOp::ArrayLength:
                        return {Postfix(In(node, "Array")) + ".Length", type};
                    case NodeOp::ArrayLastIndex:
                        return {"(" + Postfix(In(node, "Array")) + ".Length - 1)", type};
                    case NodeOp::ArrayIsValidIndex:
                    {
                        const std::string index = Postfix(In(node, "Index"));
                        return {"(" + index + " >= 0 && " + index + " < " + Postfix(In(node, "Array")) + ".Length)", type};
                    }
                    case NodeOp::ArrayCall:
                        return {ArrayCallExpression(node, def), type};
                    case NodeOp::FormatText:
                        return {FormatExpression(node), type};
                    case NodeOp::SineBob:
                        return {"(" + In(node, "Base") + " + " + Postfix(In(node, "Axis")) + " * (Math::Sin(World::GetTime() * " +
                                    Postfix(In(node, "Frequency")) + " * 6.2831853f) * " + Postfix(In(node, "Amplitude")) +
                                    "))",
                                PinType::Float3};
                    case NodeOp::SmoothFollow:
                        return {"Math::Lerp(" + In(node, "Current") + ", " + In(node, "Target") +
                                    ", 1.0f - Math::Exp(-" + Postfix(In(node, "Sharpness")) + " * __bp_dt))",
                                PinType::Float3};
                    default:
                        Error(node.Id, "このノードは値を計算できません");
                        return {LiteralFor(type, DefaultFor(type)), type};
                }
            }

            // ------------------------------------------------------------ 実行の流れ
            bool HasMultipleInputs(const Pin& pin) const
            {
                int count = 0;
                VisitLinks(pin.Id, &Link::To, [&](const Link&) { return ++count < 2; });
                return count > 1;
            }

            // 実行出力ピンの先をすべて実行する
            void Then(const Node& node, const std::string& outputName)
            {
                const Pin* pin = FindOutput(node, outputName);
                if (!pin)
                {
                    return;
                }
                VisitLinks(pin->Id, &Link::From, [&](const Link& link) {
                    const Pin* target = nullptr;
                    const Node* targetNode = FindPinOwner(link.To, &target);
                    if (targetNode && target)
                    {
                        const uint32_t saved = m_CurrentNode;
                        ExecuteInput(*targetNode, *target);
                        m_CurrentNode = saved;
                    }
                    return true;
                });
            }

            void ExecuteInput(const Node& node, const Pin& pin)
            {
                if (!CanDescend(node.Id))
                {
                    return;
                }
                const auto key = std::make_pair(node.Id, pin.Id);
                if (std::find(m_ExecStack.begin(), m_ExecStack.end(), key) != m_ExecStack.end())
                {
                    Error(node.Id, "実行の線がループしています。繰り返しには For Loop / While Loop を使ってください");
                    return;
                }
                if (!m_InFunctionGraph && HasMultipleInputs(pin))
                {
                    const std::string helper = EnsureHelper(node, pin);
                    if (!helper.empty())
                    {
                        m_CurrentNode = node.Id;
                        Emit(helper + "();");
                    }
                    return;
                }
                m_ExecStack.push_back(key);
                const NodeDefinition* def = FindDefinition(node.Key);
                if (def && def->Op == NodeOp::Reroute)
                {
                    Then(node, "Out");
                }
                else
                {
                    ExecuteNode(node, pin);
                }
                m_ExecStack.pop_back();
            }

            std::string EnsureHelper(const Node& node, const Pin& pin)
            {
                const auto key = std::make_pair(node.Id, pin.Id);
                const auto found = m_Helpers.find(key);
                if (found != m_Helpers.end())
                {
                    return found->second;
                }
                if (m_HelpersInProgress.count(key))
                {
                    Error(node.Id, "実行の線がループしています。繰り返しには For Loop / While Loop を使ってください");
                    return {};
                }
                m_HelpersInProgress.insert(key);
                const std::string name = "__bpx_" + std::to_string(node.Id) + "_" + pin.Name;

                // 出力先を補助関数に切り替えて本体を作る
                std::vector<Line> lines;
                std::vector<Line>* savedLines = m_Lines;
                const int savedIndent = m_Indent;
                const uint32_t savedNode = m_CurrentNode;
                auto savedStack = std::move(m_ExecStack);
                m_ExecStack.clear();
                m_Lines = &lines;
                m_Indent = 0;
                m_CurrentNode = node.Id;
                Open("void " + name + "()");
                m_ExecStack.push_back(key);
                const NodeDefinition* def = FindDefinition(node.Key);
                if (def && def->Op == NodeOp::Reroute)
                {
                    Then(node, "Out");
                }
                else
                {
                    ExecuteNode(node, pin);
                }
                m_ExecStack.pop_back();
                Close();
                m_Lines = savedLines;
                m_Indent = savedIndent;
                m_CurrentNode = savedNode;
                m_ExecStack = std::move(savedStack);
                m_Functions.push_back(std::move(lines));
                m_HelpersInProgress.erase(key);
                m_Helpers[key] = name;
                return name;
            }

            void CountExecution(const Node& node)
            {
                const std::string counter = ExecCounterName(node.Id);
                DeclareGlobal(PinType::Int, counter, "0");
                Emit(counter + " += 1;");
            }

            std::string State(const Node& node, const std::string& name, PinType type, const std::string& init)
            {
                const std::string variable = "__bs" + std::to_string(node.Id) + "_" + name;
                DeclareGlobal(type, variable, init);
                return variable;
            }

            std::string Out(const Node& node, const std::string& pinName)
            {
                const Pin* pin = FindOutput(node, pinName);
                const PinType type = pin ? pin->Type : PinType::Float;
                const std::string name = OutputVariableName(node.Id, pinName);
                DeclareGlobal(type, name);
                return name;
            }

            // 未接続のときだけ使えるピンの既定値（状態の初期値など、定数が必要な場所）
            std::string ConstantInput(const Node& node, const std::string& name)
            {
                const Pin* pin = FindInput(node, name);
                if (!pin)
                {
                    return "false";
                }
                if (FindLinkTo(pin->Id))
                {
                    Warning(node.Id, "「" + (pin->Label.empty() ? pin->Name : pin->Label) +
                                         "」は初期値として使うため、線ではなくピンの値を使います");
                }
                return LiteralFor(pin->Type, pin->Default);
            }

            // Release the large instruction-emission frame before following a linear link.
            void ExecuteNode(const Node& node, const Pin& entry)
            {
                if (EmitNode(node, entry))
                {
                    Then(node, "then");
                }
            }

            // True means the ordinary "then" pin is pending. Branches emit their own bodies.
            bool EmitNode(const Node& node, const Pin& entry)
            {
                m_CurrentNode = node.Id;
                const NodeDefinition* def = FindDefinition(node.Key);
                if (!def)
                {
                    Error(node.Id, "不明なノードです: " + node.Key);
                    return false;
                }
                if (m_InFunctionGraph && def->EventGraphOnly)
                {
                    Error(node.Id, "「" + def->Title + "」は関数の中では使えません（イベントグラフで使ってください）");
                    return false;
                }
                CountExecution(node);
                const std::string& entryName = entry.Name;
                switch (def->Op)
                {
                    case NodeOp::CallFunction:
                    {
                        const std::string call = UserFunctionCall(node);
                        if (!call.empty())
                        {
                            if (FindOutput(node, "ReturnValue"))
                            {
                                Emit(Out(node, "ReturnValue") + " = " + call + ";");
                            }
                            else
                            {
                                Emit(call + ";");
                            }
                        }
                        return true;
                    }
                    case NodeOp::CallCustomEvent:
                    {
                        const bool exists = !m_Asset.Graphs.empty() &&
                                            std::any_of(m_Asset.Graphs[0].Nodes.begin(), m_Asset.Graphs[0].Nodes.end(),
                                                        [&](const Node& n) { return n.Key == "Event.Custom" && n.Name == node.Name; });
                        if (!exists)
                        {
                            Error(node.Id, "カスタムイベント「" + node.Name + "」が見つかりません");
                        }
                        else
                        {
                            Emit(node.Name + "();");
                        }
                        return true;
                    }
                    case NodeOp::CallStatic:
                    {
                        const std::string call = StaticCall(node, *def);
                        if (FindOutput(node, "ReturnValue"))
                        {
                            Emit(Out(node, "ReturnValue") + " = " + call + ";");
                        }
                        else
                        {
                            Emit(call + ";");
                        }
                        return true;
                    }
                    case NodeOp::CallMethod:
                    {
                        const std::string call = MethodCall(node, *def);
                        if (FindOutput(node, "ReturnValue"))
                        {
                            Emit(Out(node, "ReturnValue") + " = " + call + ";");
                        }
                        else
                        {
                            Emit(call + ";");
                        }
                        return true;
                    }
                    case NodeOp::SetField:
                    {
                        std::string target = In(node, "Target");
                        if (!IsSimpleIdentifier(target))
                        {
                            const std::string temporary = OutputVariableName(node.Id, "Target");
                            DeclareGlobal(FromValueType(def->OwnerType), temporary);
                            Emit(temporary + " = " + target + ";");
                            target = temporary;
                        }
                        const auto& value = def->Inputs.back();
                        Emit(target + "." + def->Field->FieldName + " = " + In(node, value.Name) + ";");
                        return true;
                    }
                    case NodeOp::VariableSet:
                        if (!m_Asset.FindVariable(node.Name))
                        {
                            Error(node.Id, "変数「" + node.Name + "」が見つかりません");
                        }
                        else
                        {
                            Emit(node.Name + " = " + In(node, "Value") + ";");
                        }
                        return true;
                    case NodeOp::AddComponent:
                        Emit(Out(node, "Component") + " = " + ComponentOn(node, "AddComponent") + ";");
                        return true;
                    case NodeOp::PrintString:
                    {
                        static const char* kLevels[] = {"Log", "Warning", "Error"};
                        Emit(std::string("Debug::") + kLevels[std::clamp(node.Count, 0, 2)] + "(" +
                             In(node, "InString", PinType::String) + ");");
                        return true;
                    }
                    case NodeOp::IncrementInt:
                    case NodeOp::DecrementInt:
                    {
                        // 書き込み先には式の文字列を使わず、型変換のない中継点だけをたどる。
                        // 循環があってもグラフのノード数を上限に止める。
                        const Node* source = LinkedSource(FindInput(node, "Value"));
                        for (size_t left = m_Graph->Nodes.size(); left && source && source->Key == "Flow.Reroute"; --left)
                        {
                            if (source->ValueType != PinType::Int && source->ValueType != PinType::Wildcard)
                            {
                                break;
                            }
                            source = LinkedSource(FindInput(*source, "In"));
                        }
                        if (!source || source->Key != "Variable.Get" || !m_Asset.FindVariable(source->Name))
                        {
                            Error(node.Id, "Value には Integer 変数の Get ノードをつないでください");
                        }
                        else
                        {
                            Emit(source->Name + (def->Op == NodeOp::IncrementInt ? " += 1;" : " -= 1;"));
                            Emit(Out(node, "Result") + " = " + source->Name + ";");
                        }
                        return true;
                    }
                    case NodeOp::FunctionResult:
                        if (!m_InFunctionGraph)
                        {
                            Error(node.Id, "Return Node は関数の中でだけ使えます");
                            break;
                        }
                        if (FindInput(node, "ReturnValue"))
                        {
                            Emit("return " + In(node, "ReturnValue") + ";");
                        }
                        else
                        {
                            Emit("return;");
                        }
                        break;
                    case NodeOp::Branch:
                        Open("if (" + In(node, "Condition", PinType::Bool) + ")");
                        Then(node, "True");
                        Close();
                        Open("else");
                        Then(node, "False");
                        Close();
                        break;
                    case NodeOp::Sequence:
                        for (const auto& output : node.Outputs)
                        {
                            Then(node, output.Name);
                        }
                        break;
                    case NodeOp::ForLoop:
                    case NodeOp::ForLoopWithBreak:
                    {
                        const std::string index = Out(node, "Index");
                        const std::string last = State(node, "Last", PinType::Int, "0");
                        const std::string broken = State(node, "Broken", PinType::Bool, "false");
                        if (entryName == "Break")
                        {
                            Emit(broken + " = true;");
                            break;
                        }
                        Emit(broken + " = false;");
                        Emit(index + " = " + In(node, "FirstIndex", PinType::Int) + ";");
                        Emit(last + " = " + In(node, "LastIndex", PinType::Int) + ";");
                        Open("while (!" + broken + " && " + index + " <= " + last + ")");
                        Then(node, "LoopBody");
                        m_CurrentNode = node.Id;
                        Open("if (!" + broken + ")");
                        Emit(index + " += 1;");
                        Close();
                        Close();
                        Then(node, "Completed");
                        break;
                    }
                    case NodeOp::ForEachLoop:
                    case NodeOp::ForEachLoopWithBreak:
                    {
                        const std::string broken = State(node, "Broken", PinType::Bool, "false");
                        if (entryName == "Break")
                        {
                            Emit(broken + " = true;");
                            break;
                        }
                        const std::string items = State(node, "Array", ArrayPinTypeOf(node.ValueType), {});
                        const std::string index = Out(node, "ArrayIndex");
                        const std::string element = Out(node, "ArrayElement");
                        Emit(items + " = " + In(node, "Array") + ";");
                        Emit(broken + " = false;");
                        Emit(index + " = 0;");
                        // 本体で要素が増減してもよいように、長さは毎回調べる
                        Open("while (!" + broken + " && " + index + " < " + items + ".Length)");
                        Emit(element + " = " + items + "[" + index + "];");
                        Then(node, "LoopBody");
                        m_CurrentNode = node.Id;
                        Emit(index + " += 1;");
                        Close();
                        Then(node, "Completed");
                        break;
                    }
                    case NodeOp::ArraySet:
                    {
                        const std::string items = ArrayTarget(node);
                        const std::string index = State(node, "Index", PinType::Int, "0");
                        Emit(index + " = " + In(node, "Index") + ";");
                        Open("if (" + In(node, "SizeToFit", PinType::Bool) + " && " + index + " >= " + items + ".Length)");
                        Emit(items + ".Resize(" + index + " + 1);");
                        Close();
                        Open("if (" + index + " >= 0 && " + index + " < " + items + ".Length)");
                        Emit(items + "[" + index + "] = " + In(node, "Item", node.ValueType) + ";");
                        Close();
                        return true;
                    }
                    case NodeOp::ArrayCall:
                    {
                        const std::string call = ArrayCallExpression(node, *def);
                        Emit((FindOutput(node, "ReturnValue") ? Out(node, "ReturnValue") + " = " : "") + call + ";");
                        return true;
                    }
                    case NodeOp::Timeline:
                    {
                        const std::string direction = State(node, "Direction", PinType::Float, "0.0f");
                        if (entryName == "PlayFromStart")
                        {
                            Emit(State(node, "Position", PinType::Float, "0.0f") + " = 0.0f;");
                        }
                        Emit(direction + (entryName == "Stop"      ? " = 0.0f;"
                                          : entryName == "Reverse" ? " = -1.0f;"
                                                                   : " = 1.0f;"));
                        break; // Update と Finished は OnUpdate から実行する
                    }
                    case NodeOp::WhileLoop:
                        Open("while (" + In(node, "Condition", PinType::Bool) + ")");
                        Then(node, "LoopBody");
                        Close();
                        Then(node, "Completed");
                        break;
                    case NodeOp::DoOnce:
                    {
                        const std::string closed = State(node, "Closed", PinType::Bool, ConstantInput(node, "StartClosed"));
                        if (entryName == "Reset")
                        {
                            Emit(closed + " = false;");
                            break;
                        }
                        Open("if (!" + closed + ")");
                        Emit(closed + " = true;");
                        Then(node, "Completed");
                        Close();
                        break;
                    }
                    case NodeOp::DoN:
                    {
                        const std::string counter = Out(node, "Counter");
                        if (entryName == "Reset")
                        {
                            Emit(counter + " = 0;");
                            break;
                        }
                        Open("if (" + counter + " < " + In(node, "N", PinType::Int) + ")");
                        Emit(counter + " += 1;");
                        Then(node, "Exit");
                        Close();
                        break;
                    }
                    case NodeOp::FlipFlop:
                    {
                        const std::string next = State(node, "NextIsA", PinType::Bool, "true");
                        const std::string isA = Out(node, "IsA");
                        Open("if (" + next + ")");
                        Emit(next + " = false;");
                        Emit(isA + " = true;");
                        Then(node, "A");
                        Close();
                        Open("else");
                        Emit(next + " = true;");
                        Emit(isA + " = false;");
                        Then(node, "B");
                        Close();
                        break;
                    }
                    case NodeOp::Gate:
                    {
                        const std::string startClosed = ConstantInput(node, "StartClosed");
                        const std::string open = State(node, "Open", PinType::Bool, startClosed == "true" ? "false" : "true");
                        if (entryName == "Open")
                        {
                            Emit(open + " = true;");
                        }
                        else if (entryName == "Close")
                        {
                            Emit(open + " = false;");
                        }
                        else if (entryName == "Toggle")
                        {
                            Emit(open + " = !" + open + ";");
                        }
                        else
                        {
                            Open("if (" + open + ")");
                            Then(node, "Exit");
                            Close();
                        }
                        break;
                    }
                    case NodeOp::MultiGate:
                        ExecuteMultiGate(node, entryName);
                        break;
                    case NodeOp::SwitchInt:
                    {
                        Open("switch (" + In(node, "Selection", PinType::Int) + ")");
                        for (int i = 0; i < node.Count; ++i)
                        {
                            Emit("case " + std::to_string(i) + ":");
                            ++m_Indent;
                            Emit("{");
                            ++m_Indent;
                            Then(node, "Case" + std::to_string(i));
                            m_CurrentNode = node.Id;
                            Close();
                            Emit("break;");
                            --m_Indent;
                        }
                        Emit("default:");
                        ++m_Indent;
                        Emit("{");
                        ++m_Indent;
                        Then(node, "Default");
                        m_CurrentNode = node.Id;
                        Close();
                        Emit("break;");
                        --m_Indent;
                        Close();
                        break;
                    }
                    case NodeOp::SwitchString:
                    {
                        const std::string selection = State(node, "Selection", PinType::String, "\"\"");
                        Emit(selection + " = " + In(node, "Selection", PinType::String) + ";");
                        for (size_t i = 0; i < node.Cases.size(); ++i)
                        {
                            Open(std::string(i ? "else if (" : "if (") + selection + " == " + QuoteString(node.Cases[i]) + ")");
                            Then(node, "Case" + std::to_string(i));
                            m_CurrentNode = node.Id;
                            Close();
                        }
                        if (node.Cases.empty())
                        {
                            Then(node, "Default");
                        }
                        else
                        {
                            Open("else");
                            Then(node, "Default");
                            Close();
                        }
                        break;
                    }
                    case NodeOp::Delay:
                    case NodeOp::RetriggerableDelay:
                    {
                        const std::string remaining = State(node, "Remaining", PinType::Float, "-1.0f");
                        const std::string duration = "Math::Max(" + In(node, "Duration", PinType::Float) + ", 0.0f)";
                        if (def->Op == NodeOp::Delay)
                        {
                            Open("if (" + remaining + " < 0.0f)");
                            Emit(remaining + " = " + duration + ";");
                            Close();
                        }
                        else
                        {
                            Emit(remaining + " = " + duration + ";");
                        }
                        break; // Completed は OnUpdate の待ち処理から実行する
                    }
                    case NodeOp::Countdown:
                    {
                        const std::string remaining = State(node, "Remaining", PinType::Float, "-1.0f");
                        const std::string shown = Out(node, "Remaining");
                        if (entryName == "Stop")
                        {
                            Emit(remaining + " = -1.0f;");
                            Emit(shown + " = 0.0f;");
                            break;
                        }
                        Emit(remaining + " = Math::Max(" + In(node, "Seconds", PinType::Float) + ", 0.0f);");
                        Emit(shown + " = " + remaining + ";");
                        return true;
                    }
                    case NodeOp::OrbitAround:
                    {
                        const std::string target = In(node, "Target");
                        const std::string position = Out(node, "Position");
                        const std::string angle = "World::GetTime() * " + Postfix(In(node, "DegreesPerSecond")) + " * 0.017453292f";
                        Emit(position + " = " + In(node, "Center") + " + float3(Math::Cos(" + angle + ") * " +
                             Postfix(In(node, "Radius")) + ", " + In(node, "Height") + ", Math::Sin(" + angle + ") * " +
                             Postfix(In(node, "Radius")) + ");");
                        Emit(Postfix(target) + ".Position = " + position + ";");
                        return true;
                    }
                    case NodeOp::MoveTowardsTarget:
                    {
                        const std::string target = Postfix(In(node, "Target"));
                        const std::string destination = State(node, "Destination", PinType::Float3, "float3(0.0f, 0.0f, 0.0f)");
                        Emit(destination + " = " + In(node, "Destination") + ";");
                        Emit(target + ".Position = Math::MoveTowards3(" + target + ".Position, " + destination + ", " +
                             Postfix(In(node, "Speed")) + " * __bp_dt);");
                        Emit(Out(node, "Arrived") + " = Math::Distance(" + target + ".Position, " + destination +
                             ") <= 0.001f;");
                        return true;
                    }
                    case NodeOp::RotateContinuously:
                        Emit(Postfix(In(node, "Target")) + ".RotateDegrees(" + Postfix(In(node, "DegreesPerSecond")) +
                             " * __bp_dt);");
                        return true;
                    case NodeOp::RaycastHit:
                    {
                        const std::string entity = Out(node, "HitEntity");
                        Emit(entity + " = Physics::Raycast(" + In(node, "Origin") + ", " + In(node, "Direction") + ", " +
                             In(node, "MaxDistance") + ");");
                        Emit(Out(node, "Hit") + " = " + entity + " != null;");
                        Emit(Out(node, "HitPoint") + " = Physics::GetHitPoint();");
                        Emit(Out(node, "HitNormal") + " = Physics::GetHitNormal();");
                        Emit(Out(node, "Distance") + " = Physics::GetHitDistance();");
                        return true;
                    }
                    case NodeOp::SampleMatter:
                    {
                        // 全出力が同じシミュレーション時刻を指すよう、1 回だけ取得する。
                        const std::string sample = State(node, "Sample", PinType::Float4, "float4(0.0f, 0.0f, 0.0f, 0.0f)");
                        const std::string valid = Out(node, "Valid");
                        const std::string temperature = Out(node, "TemperatureK");
                        Emit(sample + " = Matter::Sample(" + In(node, "Target") + ");");
                        Emit(valid + " = " + sample + ".w > 0.0f;");
                        Emit(temperature + " = " + sample + ".x;");
                        Emit(Out(node, "LiquidFraction") + " = " + sample + ".y;");
                        Emit(Out(node, "HeatFlowW") + " = " + sample + ".z;");
                        Emit(Out(node, "AtOrAbove") + " = " + valid + " && " + temperature + " >= " +
                             In(node, "ThresholdK") + ";");
                        return true;
                    }
                    case NodeOp::IsGrounded:
                    {
                        const std::string ground = Out(node, "Ground");
                        Emit(ground + " = Physics::Raycast(" + Postfix(In(node, "Target")) +
                             ".Position, float3(0.0f, -1.0f, 0.0f), " + In(node, "Distance") + ");");
                        Emit(Out(node, "Grounded") + " = " + ground + " != null;");
                        return true;
                    }
                    case NodeOp::SimpleMove:
                    {
                        const std::string input = Out(node, "MoveInput");
                        const std::string target = Postfix(In(node, "Target"));
                        Emit(input + " = Input::GetMoveInput();");
                        Emit(target + ".Position = " + target + ".Position + float3(" + input + ".x, 0.0f, " + input +
                             ".y) * (" + In(node, "Speed") + " * __bp_dt);");
                        return true;
                    }
                    case NodeOp::SpawnEntityAt:
                    {
                        const std::string spawned = Out(node, "Spawned");
                        const std::string life = State(node, "Life", PinType::Float, "0.0f");
                        Emit(spawned + " = World::CreateEntity(" + In(node, "Name") + ");");
                        Open("if (" + spawned + " != null)");
                        Emit(spawned + ".GetComponent<Transform>().Position = " + In(node, "Location") + ";");
                        Emit(life + " = " + In(node, "LifeSeconds") + ";");
                        Open("if (" + life + " > 0.0f)");
                        Emit(spawned + ".Destroy(" + life + ");");
                        Close();
                        Close();
                        return true;
                    }
                    case NodeOp::LookAtEntity:
                    {
                        const std::string look = State(node, "LookTarget", PinType::Entity, "null");
                        Emit(look + " = " + In(node, "LookTarget") + ";");
                        Open("if (" + look + " != null)");
                        Emit(Postfix(In(node, "Target")) + ".LookAt(" + look + ".GetComponent<Transform>().Position);");
                        Close();
                        return true;
                    }
                    default:
                        Error(node.Id, "「" + def->Title + "」は実行ピンから使えません");
                        break;
                }
                return false;
            }

            void ExecuteMultiGate(const Node& node, const std::string& entryName)
            {
                const int count = (std::max)(node.Count, 1);
                std::vector<std::string> fired;
                for (int i = 0; i < count; ++i)
                {
                    fired.push_back(State(node, "Fired" + std::to_string(i), PinType::Bool, "false"));
                }
                const std::string remaining = State(node, "Remaining", PinType::Int, std::to_string(count));
                const auto reset = [&] {
                    for (const auto& flag : fired)
                    {
                        Emit(flag + " = false;");
                    }
                    Emit(remaining + " = " + std::to_string(count) + ";");
                };
                if (entryName == "Reset")
                {
                    reset();
                    return;
                }
                const std::string pick = State(node, "Pick", PinType::Int, "-1");
                const std::string scan = State(node, "Scan", PinType::Int, "0");
                const std::string start = State(node, "Start", PinType::Int, "0");
                const std::string probe = State(node, "Probe", PinType::Int, "0");
                Open("if (" + remaining + " <= 0 && " + In(node, "Loop", PinType::Bool) + ")");
                reset();
                Close();
                Emit(pick + " = -1;");
                Open("if (" + remaining + " > 0)");
                Open("if (" + In(node, "IsRandom", PinType::Bool) + ")");
                Emit(start + " = Random::RangeInt(0, " + std::to_string(count) + ");");
                Close();
                Open("else");
                Emit(start + " = " + In(node, "StartIndex", PinType::Int) + ";");
                Open("if (" + start + " < 0)");
                Emit(start + " = 0;");
                Close();
                Close();
                Emit(scan + " = 0;");
                Open("while (" + pick + " < 0 && " + scan + " < " + std::to_string(count) + ")");
                Emit(probe + " = (" + start + " + " + scan + ") % " + std::to_string(count) + ";");
                for (int i = 0; i < count; ++i)
                {
                    Open(std::string(i ? "else if (" : "if (") + probe + " == " + std::to_string(i) + " && !" +
                         fired[static_cast<size_t>(i)] + ")");
                    Emit(pick + " = " + std::to_string(i) + ";");
                    Close();
                }
                Emit(scan + " += 1;");
                Close();
                Close();
                for (int i = 0; i < count; ++i)
                {
                    Open(std::string(i ? "else if (" : "if (") + pick + " == " + std::to_string(i) + ")");
                    Emit(fired[static_cast<size_t>(i)] + " = true;");
                    Emit(remaining + " -= 1;");
                    Then(node, "Out" + std::to_string(i));
                    m_CurrentNode = node.Id;
                    Close();
                }
            }

            // ------------------------------------------------------------ イベントグラフ
            void BeginFunction(std::vector<Line>& lines, const std::string& signature, uint32_t node)
            {
                m_Lines = &lines;
                m_Indent = 0;
                m_CurrentNode = node;
                m_ExecStack.clear();
                m_PureStack.clear();
                Open(signature);
            }

            void EndFunction(std::vector<Line>& lines)
            {
                Close();
                m_Functions.push_back(std::move(lines));
                m_Lines = nullptr;
            }

            void GenerateEventGraph()
            {
                if (m_Asset.Graphs.empty())
                {
                    return;
                }
                const Graph& graph = m_Asset.Graphs[0];
                BeginGraph(graph);
                m_InFunctionGraph = false;
                m_LineBudget = 0;
                DeclareGlobal(PinType::Float, "__bp_dt", "0.0f");

                const Node* beginPlay = nullptr;
                const Node* tick = nullptr;
                const Node* endPlay = nullptr;
                std::map<NodeOp, const Node*> physicsEvents; // 物理イベント（それぞれ 1 つだけ）
                std::vector<const Node*> customEvents;
                std::vector<const Node*> pollers; // OnUpdate で毎フレーム調べるノード
                for (const auto& node : graph.Nodes)
                {
                    const NodeDefinition* def = FindDefinition(node.Key);
                    if (!def)
                    {
                        Error(node.Id, "不明なノードです: " + node.Key);
                        continue;
                    }
                    const auto single = [&](const Node*& slot) {
                        if (slot)
                        {
                            Error(node.Id, "「" + def->Title + "」はグラフに 1 つだけ置けます");
                        }
                        else
                        {
                            slot = &node;
                        }
                    };
                    switch (def->Op)
                    {
                        case NodeOp::EventBeginPlay:
                            single(beginPlay);
                            break;
                        case NodeOp::EventTick:
                            single(tick);
                            break;
                        case NodeOp::EventEndPlay:
                            single(endPlay);
                            break;
                        case NodeOp::EventPhysicsTick:
                        case NodeOp::EventHit:
                        case NodeOp::EventHitStay:
                        case NodeOp::EventHitEnd:
                        case NodeOp::EventBeginOverlap:
                        case NodeOp::EventOverlapStay:
                        case NodeOp::EventEndOverlap:
                            single(physicsEvents[def->Op]);
                            break;
                        case NodeOp::CustomEvent:
                            customEvents.push_back(&node);
                            break;
                        case NodeOp::InputKeyEvent:
                        case NodeOp::MouseButtonEvent:
                        case NodeOp::EveryNSeconds:
                        case NodeOp::Delay:
                        case NodeOp::RetriggerableDelay:
                        case NodeOp::Countdown:
                        case NodeOp::Timeline:
                            pollers.push_back(&node);
                            break;
                        case NodeOp::FunctionEntry:
                        case NodeOp::FunctionResult:
                            Error(node.Id, "関数の入口 / Return Node はイベントグラフでは使えません");
                            break;
                        default:
                            break;
                    }
                }

                const auto eventBody = [&](const Node* node, const std::string& signature, const char* prelude) {
                    std::vector<Line> lines;
                    BeginFunction(lines, signature, node ? node->Id : 0);
                    if (prelude)
                    {
                        Emit(prelude);
                    }
                    if (node)
                    {
                        m_CurrentNode = node->Id;
                        CountExecution(*node);
                        Then(*node, "then");
                    }
                    return lines;
                };

                if (beginPlay)
                {
                    auto lines = eventBody(beginPlay, "void OnStart()", nullptr);
                    EndFunction(lines);
                }
                if (tick || !pollers.empty())
                {
                    std::vector<Line> lines;
                    BeginFunction(lines, "void OnUpdate(float dt)", tick ? tick->Id : 0);
                    Emit("__bp_dt = dt;");
                    // UE と同じ順：入力 → Tick → タイマー / 時間待ち
                    for (const Node* node : pollers)
                    {
                        const NodeOp op = FindDefinition(node->Key)->Op;
                        if (op == NodeOp::InputKeyEvent || op == NodeOp::MouseButtonEvent)
                        {
                            EmitPoller(*node, op);
                        }
                    }
                    if (tick)
                    {
                        m_CurrentNode = tick->Id;
                        CountExecution(*tick);
                        Then(*tick, "then");
                    }
                    for (const Node* node : pollers)
                    {
                        const NodeOp op = FindDefinition(node->Key)->Op;
                        if (op != NodeOp::InputKeyEvent && op != NodeOp::MouseButtonEvent)
                        {
                            EmitPoller(*node, op);
                        }
                    }
                    EndFunction(lines);
                }
                if (endPlay)
                {
                    auto lines = eventBody(endPlay, "void OnDestroy()", nullptr);
                    EndFunction(lines);
                }
                for (const auto& [op, node] : physicsEvents)
                {
                    if (node)
                    {
                        GeneratePhysicsEvent(*node, op);
                    }
                }
                for (const Node* node : customEvents)
                {
                    if (!IsValidIdentifier(node->Name))
                    {
                        continue; // 名前のエラーは ValidateNames で出している
                    }
                    auto lines = eventBody(node, "void " + node->Name + "()", nullptr);
                    EndFunction(lines);
                }
            }

            // 物理イベントを UNA のコールバックにする。引数は出力ピンの変数へ入れてから then へ進む
            // （他のイベントの線からも、最後に起きたときの値を読めるように）
            void GeneratePhysicsEvent(const Node& node, NodeOp op)
            {
                const char* signature = "";
                bool hasContact = false; // Location / Normal を持つ（衝突系）
                bool hasOther = true;
                switch (op)
                {
                    case NodeOp::EventPhysicsTick:
                        signature = "void OnFixedUpdate(float dt)";
                        hasOther = false;
                        break;
                    case NodeOp::EventHit:
                        signature = "void OnCollisionEnter(Entity other, float3 point, float3 normal)";
                        hasContact = true;
                        break;
                    case NodeOp::EventHitStay:
                        signature = "void OnCollisionStay(Entity other, float3 point, float3 normal)";
                        hasContact = true;
                        break;
                    case NodeOp::EventHitEnd:
                        signature = "void OnCollisionExit(Entity other, float3 point, float3 normal)";
                        hasContact = true;
                        break;
                    case NodeOp::EventBeginOverlap:
                        signature = "void OnTriggerEnter(Entity other)";
                        break;
                    case NodeOp::EventOverlapStay:
                        signature = "void OnTriggerStay(Entity other)";
                        break;
                    case NodeOp::EventEndOverlap:
                        signature = "void OnTriggerExit(Entity other)";
                        break;
                    default:
                        return;
                }

                std::vector<Line> lines;
                BeginFunction(lines, signature, node.Id);
                const auto storeOutput = [&](const char* pinName, PinType type, const char* argument) {
                    const std::string name = OutputVariableName(node.Id, pinName);
                    DeclareGlobal(type, name);
                    Emit(name + " = " + argument + ";");
                };
                if (op == NodeOp::EventPhysicsTick)
                {
                    storeOutput("DeltaSeconds", PinType::Float, "dt");
                }
                if (hasOther)
                {
                    storeOutput("Other", PinType::Entity, "other");
                }
                if (hasContact)
                {
                    storeOutput("Location", PinType::Float3, "point");
                    storeOutput("Normal", PinType::Float3, "normal");
                }
                m_CurrentNode = node.Id;
                CountExecution(node);
                Then(node, "then");
                EndFunction(lines);
            }

            void EmitPoller(const Node& node, NodeOp op)
            {
                m_CurrentNode = node.Id;
                m_ExecStack.clear();
                switch (op)
                {
                    case NodeOp::InputKeyEvent:
                    case NodeOp::MouseButtonEvent:
                    {
                        std::string pressed;
                        std::string released;
                        if (op == NodeOp::InputKeyEvent)
                        {
                            if (ApiCatalog::ResolveVirtualKeyFromName(node.Name) == 0)
                            {
                                Warning(node.Id, "キー名「" + node.Name + "」を認識できません（例: Space, A, Left, Shift）");
                            }
                            pressed = "Input::IsKeyPress(" + QuoteString(node.Name) + ")";
                            released = "Input::IsKeyRelease(" + QuoteString(node.Name) + ")";
                        }
                        else
                        {
                            const std::string button = std::to_string(std::clamp(node.Count, 0, 2));
                            pressed = "Input::IsMouseButtonDown(" + button + ")";
                            released = "Input::IsMouseButtonUp(" + button + ")";
                        }
                        Open("if (" + pressed + ")");
                        CountExecution(node);
                        Then(node, "Pressed");
                        Close();
                        m_CurrentNode = node.Id;
                        Open("if (" + released + ")");
                        CountExecution(node);
                        Then(node, "Released");
                        Close();
                        break;
                    }
                    case NodeOp::EveryNSeconds:
                    {
                        const std::string elapsed = State(node, "Elapsed", PinType::Float, "0.0f");
                        const std::string interval = State(node, "Interval", PinType::Float, "1.0f");
                        const std::string count = Out(node, "Count");
                        Emit(interval + " = Math::Max(" + In(node, "Interval", PinType::Float) + ", 0.01f);");
                        Emit(elapsed + " += __bp_dt;");
                        Open("if (" + elapsed + " >= " + interval + ")");
                        Emit(elapsed + " -= " + interval + ";");
                        Emit(count + " += 1;");
                        CountExecution(node);
                        Then(node, "then");
                        Close();
                        break;
                    }
                    case NodeOp::Timeline:
                    {
                        const std::string direction = State(node, "Direction", PinType::Float, "0.0f");
                        const std::string position = State(node, "Position", PinType::Float, "0.0f");
                        const std::string done = State(node, "Done", PinType::Bool, "false");
                        const std::string length = FormatFloat((std::max)(TimelineKeys(node).back().Time, 0.001f));
                        Open("if (" + direction + " != 0.0f)");
                        Emit(position + " += __bp_dt * " + direction + " * Math::Max(" +
                             In(node, "PlayRate", PinType::Float) + ", 0.0f);");
                        Emit(done + " = " + direction + " > 0.0f ? " + position + " >= " + length + " : " + position +
                             " <= 0.0f;");
                        Open("if (" + done + ")");
                        Open("if (" + In(node, "Loop", PinType::Bool) + ")");
                        Emit(position + " = Math::Repeat(" + position + ", " + length + ");");
                        Emit(done + " = false;");
                        Close();
                        Open("else");
                        Emit(position + " = " + direction + " > 0.0f ? " + length + " : 0.0f;");
                        Emit(direction + " = 0.0f;");
                        Close();
                        Close();
                        Emit(Out(node, "Time") + " = " + position + ";");
                        Emit(Out(node, "Value") + " = " + TimelineHelper(node) + "(" + position + ");");
                        CountExecution(node);
                        Then(node, "Update");
                        m_CurrentNode = node.Id;
                        Open("if (" + done + ")");
                        Then(node, "Finished");
                        Close();
                        Close();
                        break;
                    }
                    case NodeOp::Delay:
                    case NodeOp::RetriggerableDelay:
                    case NodeOp::Countdown:
                    {
                        const std::string remaining = State(node, "Remaining", PinType::Float, "-1.0f");
                        Open("if (" + remaining + " >= 0.0f)");
                        Emit(remaining + " -= __bp_dt;");
                        if (op == NodeOp::Countdown)
                        {
                            Emit(Out(node, "Remaining") + " = Math::Max(" + remaining + ", 0.0f);");
                        }
                        Open("if (" + remaining + " <= 0.0f)");
                        Emit(remaining + " = -1.0f;");
                        CountExecution(node);
                        Then(node, op == NodeOp::Countdown ? "Finished" : "Completed");
                        Close();
                        Close();
                        break;
                    }
                    default:
                        break;
                }
            }

            // ------------------------------------------------------------ 関数グラフ
            void GenerateFunctionGraph(const Graph& graph)
            {
                BeginGraph(graph);
                m_InFunctionGraph = true;
                const Node* entry = nullptr;
                for (const auto& node : graph.Nodes)
                {
                    const NodeDefinition* def = FindDefinition(node.Key);
                    if (def && def->Op == NodeOp::FunctionEntry)
                    {
                        if (entry)
                        {
                            Error(node.Id, "関数の入口は 1 つだけ置けます");
                        }
                        else
                        {
                            entry = &node;
                        }
                    }
                }
                if (!IsValidIdentifier(graph.Name))
                {
                    return;
                }
                std::string signature = std::string(graph.HasOutput ? PinTypeCodeName(graph.OutputType) : "void") + " " +
                                        graph.Name + "(";
                for (size_t i = 0; i < graph.Inputs.size(); ++i)
                {
                    signature += (i ? ", " : "") + std::string(PinTypeCodeName(graph.Inputs[i].Type)) + " __p_" +
                                 graph.Inputs[i].Name;
                }
                signature += ")";
                std::vector<Line> lines;
                BeginFunction(lines, signature, entry ? entry->Id : 0);
                m_LineBudget = 20000; // 関数グラフは合流を展開するので、大きくなりすぎたら止める
                if (!entry)
                {
                    Error(0, "関数「" + graph.Name + "」に入口ノードがありません");
                }
                else
                {
                    CountExecution(*entry);
                    Then(*entry, "then");
                }
                m_LineBudget = 0;
                if (graph.HasOutput)
                {
                    m_CurrentNode = 0;
                    Emit("return " + LiteralFor(graph.OutputType, DefaultFor(graph.OutputType)) + ";");
                }
                EndFunction(lines);
                m_InFunctionGraph = false;
            }

            // ------------------------------------------------------------ 組み立て
            void Assemble()
            {
                // Only the header needs formatting now. Keep the existing globals and functions in place.
                std::vector<std::string> header;
                header.reserve(8 + m_Asset.Variables.size());
                size_t headerBytes = 0;
                const auto add = [&](std::string text) {
                    headerBytes += text.size() + 1;
                    header.push_back(std::move(text));
                };
                add("// ============================================================");
                add("// UNA Blueprint から自動生成されたコードです。");
                add("// 編集はブループリントエディターで行ってください（このコードは保存されません）。");
                add("// ============================================================");
                if (!m_Asset.Description.empty())
                {
                    add("// " + m_Asset.Description);
                }
                add("");
                add("// ---- 変数");
                for (const auto& variable : m_Asset.Variables)
                {
                    if (!variable.Tooltip.empty())
                    {
                        std::string tooltip = variable.Tooltip;
                        std::replace(tooltip.begin(), tooltip.end(), '\n', ' ');
                        add("// " + tooltip);
                    }
                    if (variable.Editable)
                    {
                        if (variable.HasRange && (variable.Type == PinType::Float || variable.Type == PinType::Int))
                        {
                            add("@editable(" + FormatFloat(variable.Min) + ", " + FormatFloat(variable.Max) + ")");
                        }
                        else
                        {
                            add("@editable");
                        }
                        if (variable.IsColor && (variable.Type == PinType::Float3 || variable.Type == PinType::Float4))
                        {
                            add("@color");
                        }
                    }
                    add(std::string(PinTypeCodeName(variable.Type)) + " " + variable.Name + " = " +
                        LiteralFor(variable.Type, variable.Default) + ";");
                }
                add("");
                add("// ---- ブループリントの内部状態");

                // Reserve one newline per line, including an unmapped separator before each function.
                size_t originCount = header.size() + m_Functions.size();
                size_t byteCount = headerBytes + m_Functions.size();
                const auto measure = [&](const std::vector<Line>& lines) {
                    originCount += lines.size();
                    byteCount += lines.size();
                    for (const auto& line : lines)
                    {
                        byteCount += line.Text.size();
                    }
                };
                measure(m_GlobalLines);
                for (const auto& function : m_Functions)
                {
                    measure(function);
                }
                m_Out.Code.reserve(byteCount);
                m_Out.LineOrigins.reserve(originCount);

                m_Out.LineOrigins.resize(header.size());
                for (const auto& text : header)
                {
                    m_Out.Code.append(text).push_back('\n');
                }
                // This is the last pass over generated lines. Transfer owned names to the final map.
                const auto appendLines = [this](std::vector<Line>& lines) {
                    for (auto& line : lines)
                    {
                        m_Out.Code.append(line.Text).push_back('\n');
                        m_Out.LineOrigins.push_back({std::move(line.Graph), line.Node});
                    }
                };
                appendLines(m_GlobalLines);
                for (auto& function : m_Functions)
                {
                    m_Out.Code.push_back('\n');
                    m_Out.LineOrigins.emplace_back();
                    appendLines(function);
                }
            }
        };
    }

    GeneratedSource GenerateSource(const Asset& asset)
    {
        return Generator(asset).Run();
    }

    bool CompileAndMap(GeneratedSource& source)
    {
        CompiledProgram program;
        std::vector<Diagnostic> diagnostics;
        const bool success = Compiler::Compile(source.Code, program, diagnostics);
        for (const auto& diagnostic : diagnostics)
        {
            if (diagnostic.IsWarning)
            {
                continue; // 生成コードの書き方への警告で、グラフでは直せない
            }
            GraphDiagnostic mapped;
            mapped.IsWarning = diagnostic.IsWarning;
            mapped.Message = "UNA: " + diagnostic.Message + "（生成コード " + std::to_string(diagnostic.Line) + " 行目）";
            const size_t index = static_cast<size_t>((std::max)(diagnostic.Line, 1) - 1);
            if (index < source.LineOrigins.size())
            {
                mapped.GraphName = source.LineOrigins[index].GraphName;
                mapped.NodeId = source.LineOrigins[index].NodeId;
            }
            source.Diagnostics.push_back(std::move(mapped));
        }
        return success && !source.HasErrors();
    }
}

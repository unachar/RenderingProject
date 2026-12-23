#include "pch.h"
#include "unablueprint.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <unordered_map>

namespace Una::Blueprint
{
    // ======================================================================== 型
    PinType FromValueType(ValueType type)
    {
        // Bool〜AnimationModel は ValueType と同じ並び
        if (type == ValueType::Void)
        {
            return PinType::Wildcard;
        }
        // 配列は Wildcard の次から ValueType と同じ並び
        return static_cast<PinType>(static_cast<uint8_t>(type) + (IsArrayType(type) ? 1 : 0));
    }

    ValueType ToValueType(PinType type)
    {
        if (type == PinType::Exec || type == PinType::Wildcard || type == PinType::WildcardArray)
        {
            return ValueType::Void;
        }
        return static_cast<ValueType>(static_cast<uint8_t>(type) - (type > PinType::Wildcard ? 1 : 0));
    }

    bool IsArrayPinType(PinType type)
    {
        return type == PinType::WildcardArray || IsArrayType(ToValueType(type));
    }

    PinType ArrayPinTypeOf(PinType elementType)
    {
        return FromValueType(ArrayTypeOf(ToValueType(elementType)));
    }

    PinType ArrayElementPinType(PinType arrayType)
    {
        const ValueType type = ToValueType(arrayType);
        return IsArrayType(type) ? FromValueType(ArrayElementType(type)) : PinType::Wildcard;
    }

    const char* PinTypeCodeName(PinType type)
    {
        switch (type)
        {
            case PinType::WildcardArray:
                return "wildcard";
            case PinType::Exec:
                return "exec";
            case PinType::Wildcard:
                return "wildcard";
            default:
                return GetValueTypeName(ToValueType(type));
        }
    }

    const char* PinTypeDisplayName(PinType type)
    {
        switch (type)
        {
            case PinType::Exec:
                return "Exec";
            case PinType::Bool:
                return "Boolean";
            case PinType::Int:
                return "Integer";
            case PinType::Float:
                return "Float";
            case PinType::Float2:
                return "Vector2D";
            case PinType::Float3:
                return "Vector";
            case PinType::Float4:
                return "Vector4";
            case PinType::String:
                return "String";
            case PinType::Entity:
                return "Entity";
            case PinType::Transform:
                return "Transform";
            case PinType::Physics:
                return "Physics";
            case PinType::Light:
                return "Light";
            case PinType::Material:
                return "Material";
            case PinType::Camera:
                return "Camera";
            case PinType::Move:
                return "Move";
            case PinType::AnimationModel:
                return "AnimationModel";
            case PinType::Wildcard:
                return "Wildcard";
            case PinType::BoolArray:
                return "Boolean Array";
            case PinType::IntArray:
                return "Integer Array";
            case PinType::FloatArray:
                return "Float Array";
            case PinType::Float2Array:
                return "Vector2D Array";
            case PinType::Float3Array:
                return "Vector Array";
            case PinType::Float4Array:
                return "Vector4 Array";
            case PinType::StringArray:
                return "String Array";
            case PinType::EntityArray:
                return "Entity Array";
            case PinType::WildcardArray:
                return "Array";
        }
        return "?";
    }

    bool TryParsePinType(const std::string& codeName, PinType& outType)
    {
        if (codeName == "exec")
        {
            outType = PinType::Exec;
            return true;
        }
        if (codeName == "wildcard")
        {
            outType = PinType::Wildcard;
            return true;
        }
        ValueType valueType{};
        if (TryParseValueType(codeName, valueType) || TryParseComponentType(codeName, valueType))
        {
            if (valueType == ValueType::Void)
            {
                return false;
            }
            outType = FromValueType(valueType);
            return true;
        }
        return false;
    }

    bool IsComponentPinType(PinType type)
    {
        return IsComponentHandleType(ToValueType(type));
    }

    bool CanConvert(PinType from, PinType to)
    {
        if (from == to)
        {
            return true;
        }
        if (from == PinType::Exec || to == PinType::Exec)
        {
            return from == PinType::Wildcard || to == PinType::Wildcard;
        }
        if (from == PinType::Wildcard || to == PinType::Wildcard)
        {
            return true;
        }
        if (from == PinType::WildcardArray || to == PinType::WildcardArray)
        {
            return IsArrayPinType(from) && IsArrayPinType(to);
        }
        if ((from == PinType::Int && to == PinType::Float) || (from == PinType::Float && to == PinType::Int))
        {
            return true;
        }
        return to == PinType::String; // 何でも文字列にできる（Print String に直接つなぐなど）
    }

    const std::vector<PinType>& VariableTypes()
    {
        static const std::vector<PinType> types = {
            PinType::Bool,   PinType::Int,       PinType::Float,   PinType::Float2,   PinType::Float3,
            PinType::Float4, PinType::String,    PinType::Entity,  PinType::Transform, PinType::Physics,
            PinType::Light,  PinType::Material,  PinType::Camera,  PinType::Move,     PinType::AnimationModel,
            PinType::BoolArray,   PinType::IntArray,    PinType::FloatArray,  PinType::Float2Array,
            PinType::Float3Array, PinType::Float4Array, PinType::StringArray, PinType::EntityArray,
        };
        return types;
    }

    const std::vector<PinType>& ArrayElementTypes()
    {
        static const std::vector<PinType> types = {PinType::Bool,   PinType::Int,    PinType::Float,  PinType::Float2,
                                                   PinType::Float3, PinType::Float4, PinType::String, PinType::Entity};
        return types;
    }

    std::vector<std::string> FormatPlaceholders(const std::string& format)
    {
        std::vector<std::string> names;
        for (size_t open = format.find('{'); open != std::string::npos; open = format.find('{', open + 1))
        {
            size_t end = open + 1;
            while (end < format.size() && (std::isalnum(static_cast<unsigned char>(format[end])) || format[end] == '_'))
            {
                ++end;
            }
            if (end > open + 1 && end < format.size() && format[end] == '}')
            {
                const std::string name = format.substr(open + 1, end - open - 1);
                if (std::find(names.begin(), names.end(), name) == names.end())
                {
                    names.push_back(name);
                }
            }
        }
        return names;
    }

    std::vector<TimelineKey> TimelineKeys(const Node& node)
    {
        std::vector<TimelineKey> keys;
        for (const auto& text : node.Cases)
        {
            TimelineKey key;
            char* end = nullptr;
            key.Time = std::strtof(text.c_str(), &end);
            key.Value = *end == ',' ? std::strtof(end + 1, nullptr) : 0.0f;
            if (std::isfinite(key.Time) && std::isfinite(key.Value))
            {
                key.Time = (std::max)(key.Time, 0.0f);
                keys.push_back(key);
            }
        }
        std::stable_sort(keys.begin(), keys.end(),
                         [](const TimelineKey& a, const TimelineKey& b) { return a.Time < b.Time; });
        if (keys.empty())
        {
            keys = {{0.0f, 0.0f}, {1.0f, 1.0f}};
        }
        return keys;
    }

    void SetTimelineKeys(Node& node, const std::vector<TimelineKey>& keys)
    {
        node.Cases.clear();
        for (const auto& key : keys)
        {
            char text[64];
            std::snprintf(text, sizeof(text), "%.6g,%.6g", key.Time, key.Value);
            node.Cases.push_back(text);
        }
    }

    float EvaluateTimeline(const std::vector<TimelineKey>& keys, TimelineInterpolation interpolation, float time)
    {
        if (keys.empty() || time <= keys.front().Time)
        {
            return keys.empty() ? 0.0f : keys.front().Value;
        }
        for (size_t i = 1; i < keys.size(); ++i)
        {
            if (time < keys[i].Time)
            {
                float t = (time - keys[i - 1].Time) / (keys[i].Time - keys[i - 1].Time);
                t = interpolation == TimelineInterpolation::Step     ? 0.0f
                    : interpolation == TimelineInterpolation::Smooth ? t * t * (3.0f - 2.0f * t)
                                                                     : t;
                return keys[i - 1].Value + (keys[i].Value - keys[i - 1].Value) * t;
            }
        }
        return keys.back().Value;
    }

    namespace
    {
        std::string DefaultForType(PinType type)
        {
            switch (type)
            {
                case PinType::Bool:
                    return "false";
                case PinType::Int:
                    return "0";
                case PinType::Float:
                    return "0.0";
                case PinType::Float2:
                    return "0,0";
                case PinType::Float3:
                    return "0,0,0";
                case PinType::Float4:
                    return "0,0,0,0";
                default:
                    return {};
            }
        }

        // 「GetDeltaTime」→「Get Delta Time」（UE のノード名と同じく単語を空ける）
        std::string SplitCamelCase(const std::string& text)
        {
            std::string result;
            for (size_t i = 0; i < text.size(); ++i)
            {
                const char c = text[i];
                if (i > 0 && std::isupper(static_cast<unsigned char>(c)) &&
                    (std::islower(static_cast<unsigned char>(text[i - 1])) ||
                     (i + 1 < text.size() && std::islower(static_cast<unsigned char>(text[i + 1])) &&
                      std::isupper(static_cast<unsigned char>(text[i - 1])))))
                {
                    result += ' ';
                }
                result += c;
            }
            return result;
        }

        std::string Capitalize(std::string text)
        {
            if (!text.empty())
            {
                text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
            }
            return text;
        }

        // "float Math::Clamp(float value, float minVal, float maxVal)" → {"value", "minVal", "maxVal"}
        std::vector<std::string> ParseParameterNames(const std::string& signature)
        {
            std::vector<std::string> names;
            const size_t open = signature.find('(');
            const size_t close = signature.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open + 1)
            {
                return names;
            }
            std::stringstream stream(signature.substr(open + 1, close - open - 1));
            std::string part;
            while (std::getline(stream, part, ','))
            {
                while (!part.empty() && std::isspace(static_cast<unsigned char>(part.back())))
                {
                    part.pop_back();
                }
                const size_t space = part.find_last_of(" \t");
                names.push_back(space == std::string::npos ? part : part.substr(space + 1));
            }
            return names;
        }

        PinSpec Exec(const std::string& name, const std::string& label = {}, const std::string& tooltip = {})
        {
            return {name, label, PinType::Exec, {}, tooltip};
        }

        PinSpec Data(const std::string& name, PinType type, const std::string& defaultValue = {},
                     const std::string& label = {}, const std::string& tooltip = {})
        {
            return {name, label, type, defaultValue.empty() ? DefaultForType(type) : defaultValue, tooltip};
        }

        const std::vector<PinType> kArithmeticTypes = {PinType::Int, PinType::Float, PinType::Float2, PinType::Float3,
                                                       PinType::Float4};
        const std::vector<PinType> kScalarTypes = {PinType::Int, PinType::Float};
        const std::vector<PinType> kVectorTypes = {PinType::Float2, PinType::Float3, PinType::Float4};

        bool IsImpureStatic(BuiltinFunctionId id)
        {
            switch (id)
            {
                case BuiltinFunctionId::World_CreateEntity:
                case BuiltinFunctionId::Physics_Raycast:
                case BuiltinFunctionId::Physics_RaycastMasked:
                case BuiltinFunctionId::Physics_OverlapSphere:
                case BuiltinFunctionId::Audio_PlayOneShot:
                case BuiltinFunctionId::Audio_PlayOneShotVolume:
                case BuiltinFunctionId::Audio_PlayMusic:
                    return true;
                default:
                    return false;
            }
        }

        void AddFixedDefinitions(std::vector<NodeDefinition>& defs)
        {
            const auto add = [&defs](NodeDefinition def) { defs.push_back(std::move(def)); };

            // ---------------------------------------------------------------- イベント
            {
                NodeDefinition d;
                d.Key = "Event.BeginPlay";
                d.Title = "Event BeginPlay";
                d.Category = "Events";
                d.Tooltip = "再生開始時に 1 回だけ呼ばれます（UNA の OnStart）";
                d.Keywords = "開始 start onstart イベント";
                d.Op = NodeOp::EventBeginPlay;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("then")};
                d.Hotkey = 'P';
                d.EventGraphOnly = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Event.Tick";
                d.Title = "Event Tick";
                d.Category = "Events";
                d.Tooltip = "毎フレーム呼ばれます（UNA の OnUpdate）。Delta Seconds は前のフレームからの経過秒";
                d.Keywords = "毎フレーム update onupdate tick イベント";
                d.Op = NodeOp::EventTick;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("then"), Data("DeltaSeconds", PinType::Float, {}, "Delta Seconds")};
                d.EventGraphOnly = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Event.EndPlay";
                d.Title = "Event EndPlay";
                d.Category = "Events";
                d.Tooltip = "再生の終了時、またはエンティティの破棄時に呼ばれます（UNA の OnDestroy）";
                d.Keywords = "終了 destroy ondestroy イベント";
                d.Op = NodeOp::EventEndPlay;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("then")};
                d.EventGraphOnly = true;
                add(d);
            }

            // ---- 物理イベント（UE の名前。生成する UNA は Unity と同じ OnCollision / OnTrigger 系）
            const auto addPhysicsEvent = [&add](const char* key, const char* title, NodeOp op, const char* tooltip,
                                                const char* keywords, std::vector<PinSpec> outputs) {
                NodeDefinition d;
                d.Key = key;
                d.Title = title;
                d.Category = "Events|Physics";
                d.Tooltip = tooltip;
                d.Keywords = keywords;
                d.Op = op;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("then")};
                d.Outputs.insert(d.Outputs.end(), outputs.begin(), outputs.end());
                d.EventGraphOnly = true;
                add(d);
            };
            const auto otherActor = [] {
                return Data("Other", PinType::Entity, {}, "Other Actor", "ぶつかった（重なった）相手のエンティティ");
            };
            const auto hitLocation = [] {
                return Data("Location", PinType::Float3, {}, "Hit Location", "接触点（ワールド座標）");
            };
            const auto hitNormal = [] {
                return Data("Normal", PinType::Float3, {}, "Hit Normal", "相手から自分へ向かう法線（自分が押し出される向き）");
            };
            addPhysicsEvent("Event.PhysicsTick", "Event Physics Tick", NodeOp::EventPhysicsTick,
                            "物理の固定ステップごとに呼ばれます（UNA の OnFixedUpdate、Unity の FixedUpdate）。"
                            "力を加える処理はここに置きます",
                            "物理 固定 fixedupdate onfixedupdate physics tick イベント",
                            {Data("DeltaSeconds", PinType::Float, {}, "Delta Seconds", "固定ステップの秒数")});
            addPhysicsEvent("Event.Hit", "Event Hit", NodeOp::EventHit,
                            "他のコライダーとぶつかり始めたときに呼ばれます（UNA の OnCollisionEnter）",
                            "衝突 当たり判定 hit collision oncollisionenter ぶつかる イベント",
                            {otherActor(), hitLocation(), hitNormal()});
            addPhysicsEvent("Event.HitStay", "Event Hit Stay", NodeOp::EventHitStay,
                            "ぶつかっている間、物理の固定ステップごとに呼ばれます（UNA の OnCollisionStay）",
                            "衝突中 当たり判定 hit stay collision oncollisionstay イベント",
                            {otherActor(), hitLocation(), hitNormal()});
            addPhysicsEvent("Event.HitEnd", "Event Hit End", NodeOp::EventHitEnd,
                            "ぶつかっていた相手と離れたときに呼ばれます（UNA の OnCollisionExit）。相手が消えたときも呼ばれます",
                            "離れる 当たり判定 hit end collision oncollisionexit イベント",
                            {otherActor(), hitLocation(), hitNormal()});
            addPhysicsEvent("Event.BeginOverlap", "Event ActorBeginOverlap", NodeOp::EventBeginOverlap,
                            "Is Trigger のコライダーと重なり始めたときに呼ばれます（UNA の OnTriggerEnter）",
                            "重なり トリガー overlap trigger ontriggerenter イベント", {otherActor()});
            addPhysicsEvent("Event.OverlapStay", "Event ActorOverlapStay", NodeOp::EventOverlapStay,
                            "Is Trigger のコライダーと重なっている間、物理の固定ステップごとに呼ばれます（UNA の OnTriggerStay）",
                            "重なり中 トリガー overlap stay trigger ontriggerstay イベント", {otherActor()});
            addPhysicsEvent("Event.EndOverlap", "Event ActorEndOverlap", NodeOp::EventEndOverlap,
                            "Is Trigger のコライダーとの重なりが終わったときに呼ばれます（UNA の OnTriggerExit）",
                            "重なり終わり トリガー overlap end trigger ontriggerexit イベント", {otherActor()});
            {
                NodeDefinition d;
                d.Key = "Event.Custom";
                d.Title = "Custom Event";
                d.Category = "Events";
                d.Tooltip = "名前を付けた独自のイベント。「Call」ノードから呼び出せます";
                d.Keywords = "カスタムイベント custom event";
                d.Op = NodeOp::CustomEvent;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("then")};
                d.EventGraphOnly = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Event.CallCustom";
                d.Title = "Call Custom Event";
                d.Category = ""; // カスタムイベントの一覧から追加する
                d.Tooltip = "カスタムイベントを呼び出します";
                d.Op = NodeOp::CallCustomEvent;
                d.Style = NodeStyle::Function;
                d.Inputs = {Exec("exec")};
                d.Outputs = {Exec("then")};
                d.Impure = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Event.InputKey";
                d.Title = "Input Key";
                d.Category = "Input";
                d.Tooltip = "キーが押された / 離された瞬間に実行します。キー名は詳細パネルで変更できます（Space, A, Left など）";
                d.Keywords = "キー入力 key keyboard キーボード 押した 離した";
                d.Op = NodeOp::InputKeyEvent;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("Pressed"), Exec("Released")};
                d.EventGraphOnly = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Event.MouseButton";
                d.Title = "Mouse Button";
                d.Category = "Input";
                d.Tooltip = "マウスボタンが押された / 離された瞬間に実行します（0 = 左, 1 = 右, 2 = 中）";
                d.Keywords = "マウス mouse click クリック";
                d.Op = NodeOp::MouseButtonEvent;
                d.Style = NodeStyle::Event;
                d.Outputs = {Exec("Pressed"), Exec("Released")};
                d.EventGraphOnly = true;
                add(d);
            }

            // ---------------------------------------------------------------- 関数グラフ
            {
                NodeDefinition d;
                d.Key = "Function.Entry";
                d.Title = "Function Entry";
                d.Op = NodeOp::FunctionEntry;
                d.Style = NodeStyle::FunctionEntry;
                d.Outputs = {Exec("then")};
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Function.Result";
                d.Title = "Return Node";
                d.Category = "Utilities";
                d.Tooltip = "関数を終了し、値を返します";
                d.Keywords = "return 戻り値 返す";
                d.Op = NodeOp::FunctionResult;
                d.Style = NodeStyle::FunctionResult;
                d.Inputs = {Exec("exec")};
                d.Impure = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Function.Call";
                d.Title = "Call Function";
                d.Op = NodeOp::CallFunction;
                d.Style = NodeStyle::Function;
                add(d);
            }

            // ---------------------------------------------------------------- 変数
            {
                NodeDefinition d;
                d.Key = "Variable.Get";
                d.Title = "Get";
                d.Op = NodeOp::VariableGet;
                d.Style = NodeStyle::VariableGet;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Variable.Set";
                d.Title = "SET";
                d.Op = NodeOp::VariableSet;
                d.Style = NodeStyle::VariableSet;
                d.Impure = true;
                add(d);
            }

            // ---------------------------------------------------------------- フロー制御
            const auto flow = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                  NodeOp op, std::vector<PinSpec> inputs, std::vector<PinSpec> outputs, char hotkey = 0) {
                NodeDefinition d;
                d.Key = key;
                d.Title = title;
                d.Category = "Flow Control";
                d.Tooltip = tooltip;
                d.Keywords = keywords;
                d.Op = op;
                d.Style = NodeStyle::FlowControl;
                d.Inputs = std::move(inputs);
                d.Outputs = std::move(outputs);
                d.Hotkey = hotkey;
                d.Impure = true;
                return d;
            };
            add(flow("Flow.Branch", "Branch", "条件が true なら True、false なら False を実行します（if 文）",
                     "if 分岐 条件 branch", NodeOp::Branch,
                     {Exec("exec"), Data("Condition", PinType::Bool, "true")},
                     {Exec("True", "True"), Exec("False", "False")}, 'B'));
            {
                auto d = flow("Flow.Sequence", "Sequence", "つないだ出力を上から順にすべて実行します",
                              "順番 sequence then", NodeOp::Sequence, {Exec("exec")}, {}, 'S');
                d.DynamicPins = true;
                add(d);
            }
            add(flow("Flow.ForLoop", "For Loop", "First Index から Last Index まで（両端を含む）Loop Body を繰り返します",
                     "for ループ 繰り返し", NodeOp::ForLoop,
                     {Exec("exec"), Data("FirstIndex", PinType::Int, "0", "First Index"),
                      Data("LastIndex", PinType::Int, "4", "Last Index")},
                     {Exec("LoopBody", "Loop Body"), Data("Index", PinType::Int), Exec("Completed", "Completed")}, 'F'));
            add(flow("Flow.ForLoopWithBreak", "For Loop with Break",
                     "For Loop と同じですが、Break を実行すると途中で抜けます", "for break ループ 中断",
                     NodeOp::ForLoopWithBreak,
                     {Exec("exec"), Data("FirstIndex", PinType::Int, "0", "First Index"),
                      Data("LastIndex", PinType::Int, "4", "Last Index"), Exec("Break", "Break")},
                     {Exec("LoopBody", "Loop Body"), Data("Index", PinType::Int), Exec("Completed", "Completed")}));
            add(flow("Flow.WhileLoop", "While Loop", "Condition が true の間、Loop Body を繰り返します",
                     "while ループ 繰り返し", NodeOp::WhileLoop,
                     {Exec("exec"), Data("Condition", PinType::Bool, "false")},
                     {Exec("LoopBody", "Loop Body"), Exec("Completed", "Completed")}));
            add(flow("Flow.DoOnce", "DoOnce", "最初の 1 回だけ実行します。Reset で再び実行できるようになります",
                     "一度だけ once", NodeOp::DoOnce,
                     {Exec("exec"), Exec("Reset", "Reset"), Data("StartClosed", PinType::Bool, "false", "Start Closed")},
                     {Exec("Completed", "Completed")}, 'O'));
            add(flow("Flow.DoN", "DoN", "N 回まで実行します。Counter は実行した回数", "n回 回数 don",
                     NodeOp::DoN, {Exec("Enter", "Enter"), Data("N", PinType::Int, "1"), Exec("Reset", "Reset")},
                     {Exec("Exit", "Exit"), Data("Counter", PinType::Int)}, 'N'));
            add(flow("Flow.FlipFlop", "FlipFlop", "実行するたびに A と B を交互に実行します", "交互 切り替え toggle",
                     NodeOp::FlipFlop, {Exec("exec")},
                     {Exec("A", "A"), Exec("B", "B"), Data("IsA", PinType::Bool, {}, "Is A")}));
            add(flow("Flow.Gate", "Gate", "門が開いているときだけ Enter を Exit へ通します。Open / Close / Toggle で開け閉めします",
                     "門 ゲート gate 開閉", NodeOp::Gate,
                     {Exec("Enter", "Enter"), Exec("Open", "Open"), Exec("Close", "Close"), Exec("Toggle", "Toggle"),
                      Data("StartClosed", PinType::Bool, "true", "Start Closed")},
                     {Exec("Exit", "Exit")}, 'G'));
            {
                auto d = flow("Flow.MultiGate", "MultiGate",
                              "実行するたびに出力を 1 つずつ順番に（Is Random なら無作為に）実行します。Loop で最初に戻ります",
                              "multigate 順番 ランダム", NodeOp::MultiGate,
                              {Exec("exec"), Exec("Reset", "Reset"), Data("IsRandom", PinType::Bool, "false", "Is Random"),
                               Data("Loop", PinType::Bool, "false"), Data("StartIndex", PinType::Int, "-1", "Start Index")},
                              {}, 'M');
                d.DynamicPins = true;
                add(d);
            }
            {
                auto d = flow("Flow.SwitchInt", "Switch on Int", "整数の値に応じて出力を選んで実行します（switch 文）",
                              "switch 整数 分岐", NodeOp::SwitchInt,
                              {Exec("exec"), Data("Selection", PinType::Int)}, {});
                d.DynamicPins = true;
                add(d);
            }
            {
                auto d = flow("Flow.SwitchString", "Switch on String", "文字列に応じて出力を選んで実行します",
                              "switch 文字列 分岐", NodeOp::SwitchString,
                              {Exec("exec"), Data("Selection", PinType::String)}, {});
                d.DynamicPins = true;
                add(d);
            }
            {
                auto d = flow("Flow.Delay", "Delay",
                              "指定した秒数だけ待ってから Completed を実行します。待っている間の実行は無視されます",
                              "待つ 遅延 delay wait 秒", NodeOp::Delay,
                              {Exec("exec"), Data("Duration", PinType::Float, "0.2")}, {Exec("Completed", "Completed")},
                              'D');
                d.Style = NodeStyle::Latent;
                d.EventGraphOnly = true;
                add(d);
            }
            {
                auto d = flow("Flow.RetriggerableDelay", "Retriggerable Delay",
                              "Delay と同じですが、待っている間に実行されると待ち時間を最初からやり直します",
                              "待つ 遅延 delay retrigger", NodeOp::RetriggerableDelay,
                              {Exec("exec"), Data("Duration", PinType::Float, "0.2")}, {Exec("Completed", "Completed")});
                d.Style = NodeStyle::Latent;
                d.EventGraphOnly = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Flow.Reroute";
                d.Title = "Add Reroute Node";
                d.Category = "Utilities";
                d.Tooltip = "線を整理するための中継点（線をダブルクリックしても追加できます）";
                d.Keywords = "reroute 中継 knot";
                d.Op = NodeOp::Reroute;
                d.Style = NodeStyle::Reroute;
                d.Inputs = {{"In", "", PinType::Wildcard, {}, {}}};
                d.Outputs = {{"Out", "", PinType::Wildcard, {}, {}}};
                d.UsesWildcard = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Comment";
                d.Title = "Add Comment";
                d.Category = "Utilities";
                d.Tooltip = "ノードを囲むコメント枠（ノードを選んで C キーでも作れます）";
                d.Keywords = "comment コメント 枠 メモ";
                d.Op = NodeOp::Comment;
                d.Style = NodeStyle::Comment;
                add(d);
            }

            // ---------------------------------------------------------------- 演算子
            const auto op = [&](const char* key, const char* title, const char* category, const char* tooltip,
                                const char* keywords, NodeOp nodeOp, std::vector<PinSpec> inputs,
                                std::vector<PinSpec> outputs, std::vector<PinType> wildcardTypes) {
                NodeDefinition d;
                d.Key = key;
                d.Title = title;
                d.Category = category;
                d.Tooltip = tooltip;
                d.Keywords = keywords;
                d.Op = nodeOp;
                d.Style = NodeStyle::Operator;
                d.Inputs = std::move(inputs);
                d.Outputs = std::move(outputs);
                d.WildcardTypes = std::move(wildcardTypes);
                d.UsesWildcard = !d.WildcardTypes.empty();
                return d;
            };
            const auto wild = [](const char* name) { return PinSpec{name, "", PinType::Wildcard, {}, {}}; };
            const auto binary = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                    NodeOp nodeOp, const std::vector<PinType>& types) {
                return op(key, title, "Math", tooltip, keywords, nodeOp, {wild("A"), wild("B")}, {wild("ReturnValue")},
                          types);
            };
            add(binary("Math.Add", "+", "A + B（つないだ型に合わせて Integer / Float / Vector になります）",
                       "add 足す 加算 plus", NodeOp::Add, kArithmeticTypes));
            add(binary("Math.Subtract", "-", "A - B", "subtract 引く 減算 minus", NodeOp::Subtract, kArithmeticTypes));
            add(binary("Math.Multiply", "×", "A × B（ベクトル同士は成分ごと）", "multiply 掛ける 乗算 *",
                       NodeOp::Multiply, kArithmeticTypes));
            add(binary("Math.Divide", "÷", "A ÷ B", "divide 割る 除算 /", NodeOp::Divide, kArithmeticTypes));
            add(binary("Math.Modulo", "%", "A を B で割った余り", "modulo 余り mod %", NodeOp::Modulo, kScalarTypes));
            add(op("Math.Negate", "-X", "Math", "符号を反転します", "negate 符号 反転", NodeOp::Negate, {wild("A")},
                   {wild("ReturnValue")}, kArithmeticTypes));
            const auto compare = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                     NodeOp nodeOp, std::vector<PinType> types) {
                auto d = op(key, title, "Math|Comparison", tooltip, keywords, nodeOp, {wild("A"), wild("B")},
                            {Data("ReturnValue", PinType::Bool)}, std::move(types));
                return d;
            };
            std::vector<PinType> equatable = VariableTypes();
            std::erase_if(equatable, IsArrayPinType);
            add(compare("Math.Equal", "==", "A と B が等しければ true", "equal 等しい 同じ ==", NodeOp::Equal, equatable));
            add(compare("Math.NotEqual", "!=", "A と B が異なれば true", "not equal 異なる !=", NodeOp::NotEqual,
                        equatable));
            add(compare("Math.Less", "<", "A < B", "less 小さい 未満", NodeOp::Less, kScalarTypes));
            add(compare("Math.LessEqual", "<=", "A <= B", "less equal 以下", NodeOp::LessEqual, kScalarTypes));
            add(compare("Math.Greater", ">", "A > B", "greater 大きい 超", NodeOp::Greater, kScalarTypes));
            add(compare("Math.GreaterEqual", ">=", "A >= B", "greater equal 以上", NodeOp::GreaterEqual, kScalarTypes));
            const auto boolean = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                     NodeOp nodeOp, bool unary) {
                std::vector<PinSpec> inputs = {Data("A", PinType::Bool)};
                if (!unary)
                {
                    inputs.push_back(Data("B", PinType::Bool));
                }
                return op(key, title, "Math|Boolean", tooltip, keywords, nodeOp, inputs,
                          {Data("ReturnValue", PinType::Bool)}, {});
            };
            add(boolean("Math.And", "AND", "A と B が両方 true なら true", "and かつ &&", NodeOp::And, false));
            add(boolean("Math.Or", "OR", "A と B のどちらかが true なら true", "or または ||", NodeOp::Or, false));
            add(boolean("Math.Not", "NOT", "true と false を反転します", "not 否定 !", NodeOp::Not, true));
            add(boolean("Math.Xor", "XOR", "A と B が異なるときだけ true", "xor 排他", NodeOp::Xor, false));
            add(op("Math.ScaleVector", "Vector × Float", "Math|Vector", "ベクトルの各成分に数値を掛けます",
                   "scale 拡大 掛ける vector float", NodeOp::ScaleVector, {wild("A"), Data("B", PinType::Float, "1.0")},
                   {wild("ReturnValue")}, kVectorTypes));
            {
                NodeDefinition d;
                d.Key = "Math.MakeVector";
                d.Title = "Make Vector";
                d.Category = "Math|Vector";
                d.Tooltip = "数値からベクトルを作ります（float2 / float3 / float4）";
                d.Keywords = "make vector ベクトル作成 float3";
                d.Op = NodeOp::MakeVector;
                d.Style = NodeStyle::PureFunction;
                d.UsesWildcard = true;
                d.WildcardTypes = kVectorTypes;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Math.BreakVector";
                d.Title = "Break Vector";
                d.Category = "Math|Vector";
                d.Tooltip = "ベクトルを X / Y / Z / W の数値に分けます";
                d.Keywords = "break vector 分解 成分 xyz";
                d.Op = NodeOp::BreakVector;
                d.Style = NodeStyle::PureFunction;
                d.UsesWildcard = true;
                d.WildcardTypes = kVectorTypes;
                add(d);
            }

            // ---------------------------------------------------------------- 配列（ArrayElementTypes の型だけを要素にできる）
            {
                const auto wildArray = [](const char* name, const char* label = "") {
                    return Data(name, PinType::WildcardArray, {}, label);
                };
                const auto item = [](const char* name, const char* label = "") {
                    return Data(name, PinType::Wildcard, {}, label);
                };
                const auto array = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                       NodeOp nodeOp, bool impure, std::vector<PinSpec> inputs,
                                       std::vector<PinSpec> outputs, const char* method = "") {
                    NodeDefinition d;
                    d.Key = std::string("Array.") + key;
                    d.Title = title;
                    d.Category = "Array";
                    d.Tooltip = tooltip;
                    d.Keywords = std::string("array 配列 ") + keywords;
                    d.Op = nodeOp;
                    d.Style = impure ? NodeStyle::Function : NodeStyle::PureFunction;
                    d.Impure = impure;
                    d.UsesWildcard = true;
                    d.WildcardTypes = ArrayElementTypes();
                    d.MethodName = method;
                    if (impure)
                    {
                        d.Inputs.push_back(Exec("exec"));
                        d.Outputs.push_back(Exec("then"));
                    }
                    d.Inputs.insert(d.Inputs.end(), inputs.begin(), inputs.end());
                    d.Outputs.insert(d.Outputs.end(), outputs.begin(), outputs.end());
                    return d;
                };
                const auto result = [](PinType type) { return Data("ReturnValue", type, {}, "Return Value"); };
                {
                    auto d = array("Make", "Make Array", "要素を並べて新しい配列を作ります", "make 作成 リスト", NodeOp::ArrayMake,
                                   false, {}, {wildArray("Array")});
                    d.DynamicPins = true;
                    add(d);
                }
                add(array("Get", "Get (a copy)", "指定した位置の要素を返します。範囲外なら 0 や空の値になります", "get 取得 要素 添字",
                          NodeOp::ArrayGet, false, {wildArray("Array"), Data("Index", PinType::Int)}, {item("Item")}));
                add(array("Set", "Set Array Elem", "指定した位置の要素を書き換えます。Size to Fit なら足りない分だけ長くします",
                          "set 書き換え 代入", NodeOp::ArraySet, true,
                          {wildArray("Array"), Data("Index", PinType::Int), item("Item"),
                           Data("SizeToFit", PinType::Bool, "false", "Size to Fit")},
                          {}));
                add(array("Length", "Length", "要素の数を返します", "length count 個数 長さ", NodeOp::ArrayLength, false,
                          {wildArray("Array")}, {result(PinType::Int)}));
                add(array("LastIndex", "Last Index", "最後の要素の位置を返します（空なら -1）", "last 最後", NodeOp::ArrayLastIndex,
                          false, {wildArray("Array")}, {result(PinType::Int)}));
                add(array("IsValidIndex", "Is Valid Index", "その位置に要素があるかを返します", "valid 範囲", NodeOp::ArrayIsValidIndex,
                          false, {wildArray("Array"), Data("Index", PinType::Int)}, {result(PinType::Bool)}));
                add(array("Random", "Random Array Item", "無作為に選んだ要素を返します。空の配列なら 0 や空の値になります", "random ランダム 乱数",
                          NodeOp::ArrayRandom, false, {wildArray("Array")}, {item("Item")}));
                add(array("Add", "Add", "末尾に要素を追加します", "add 追加 push", NodeOp::ArrayCall, true,
                          {wildArray("Array"), item("Item")}, {}, "Add"));
                add(array("Insert", "Insert", "指定した位置に要素を挿入します", "insert 挿入", NodeOp::ArrayCall, true,
                          {wildArray("Array"), Data("Index", PinType::Int), item("Item")}, {}, "Insert"));
                add(array("RemoveIndex", "Remove Index", "指定した位置の要素を取り除きます", "remove 削除", NodeOp::ArrayCall, true,
                          {wildArray("Array"), Data("Index", PinType::Int)}, {}, "RemoveAt"));
                add(array("RemoveItem", "Remove Item", "最初に見つかった要素を取り除きます。Return Value は見つかったかどうか", "remove 削除",
                          NodeOp::ArrayCall, true, {wildArray("Array"), item("Item")}, {result(PinType::Bool)}, "Remove"));
                add(array("Clear", "Clear", "すべての要素を取り除きます", "clear 空 全消去", NodeOp::ArrayCall, true,
                          {wildArray("Array")}, {}, "Clear"));
                add(array("Resize", "Resize", "要素の数を変えます。増えた分は 0 や空の値になります", "resize 長さ", NodeOp::ArrayCall, true,
                          {wildArray("Array"), Data("Size", PinType::Int)}, {}, "Resize"));
                add(array("Reverse", "Reverse", "並びを逆にします", "reverse 逆順", NodeOp::ArrayCall, true,
                          {wildArray("Array")}, {}, "Reverse"));
                {
                    auto d = array("Sort", "Sort", "小さい順（文字列は辞書順）に並べます", "sort 並べ替え 整列", NodeOp::ArrayCall, true,
                                   {wildArray("Array")}, {}, "Sort");
                    d.WildcardTypes = {PinType::Int, PinType::Float, PinType::String};
                    add(d);
                }
                add(array("Contains", "Contains Item", "要素が含まれるかを返します", "contains 含む", NodeOp::ArrayCall, false,
                          {wildArray("Array"), item("Item")}, {result(PinType::Bool)}, "Contains"));
                add(array("Find", "Find Item", "最初に見つかった位置を返します（無ければ -1）", "find index 検索", NodeOp::ArrayCall, false,
                          {wildArray("Array"), item("Item")}, {result(PinType::Int)}, "IndexOf"));
                add(array("Copy", "Copy Array", "中身を複製した新しい配列を返します。線をつなぐだけだと同じ配列を共有します", "copy 複製",
                          NodeOp::ArrayCall, false, {wildArray("Array")}, {wildArray("Copy")}, "Copy"));
                add(array("Join", "Join", "要素を文字列にして、区切り文字でつなぎます", "join 文字列 連結", NodeOp::ArrayCall, false,
                          {wildArray("Array"), Data("Separator", PinType::String, ", ")}, {result(PinType::String)}, "Join"));

                const auto forEach = [&](const char* key, const char* title, const char* tooltip, bool withBreak) {
                    auto d = array(key, title, tooltip, "foreach for each ループ 繰り返し", withBreak ? NodeOp::ForEachLoopWithBreak
                                                                                               : NodeOp::ForEachLoop,
                                   false, {}, {});
                    d.Key = std::string("Flow.") + key;
                    d.Category = "Flow Control";
                    d.Style = NodeStyle::FlowControl;
                    d.Impure = true;
                    d.Inputs = {Exec("exec"), wildArray("Array")};
                    if (withBreak)
                    {
                        d.Inputs.push_back(Exec("Break", "Break"));
                    }
                    d.Outputs = {Exec("LoopBody", "Loop Body"), item("ArrayElement", "Array Element"),
                                 Data("ArrayIndex", PinType::Int, {}, "Array Index"), Exec("Completed", "Completed")};
                    return d;
                };
                add(forEach("ForEachLoop", "For Each Loop", "配列の要素を順に取り出して Loop Body を実行します", false));
                add(forEach("ForEachLoopWithBreak", "For Each Loop with Break",
                            "For Each Loop と同じですが、Break を実行すると途中で抜けます", true));
            }

            // ---------------------------------------------------------------- タイムライン
            {
                NodeDefinition d;
                d.Key = "Flow.Timeline";
                d.Title = "Timeline";
                d.Category = "Flow Control";
                d.Tooltip = "カーブに沿って値を変えながら、再生中は毎フレーム Update を実行します。\n"
                            "キーと補間は詳細パネルで編集します。最後のキーの時刻が長さです";
                d.Keywords = "timeline タイムライン カーブ アニメーション 補間 curve tween";
                d.Op = NodeOp::Timeline;
                d.Style = NodeStyle::Latent;
                d.Inputs = {Exec("Play", "Play"), Exec("PlayFromStart", "Play from Start"), Exec("Stop", "Stop"),
                            Exec("Reverse", "Reverse"), Data("Loop", PinType::Bool, "false"),
                            Data("PlayRate", PinType::Float, "1.0", "Play Rate")};
                d.Outputs = {Exec("Update", "Update"), Exec("Finished", "Finished"), Data("Value", PinType::Float),
                             Data("Time", PinType::Float)};
                d.EventGraphOnly = true;
                d.Impure = true;
                add(d);
            }

            // ---------------------------------------------------------------- 変換・文字列・ユーティリティ
            {
                auto d = op("String.Format", "Format Text", "Utilities|String",
                            "{名前} の部分を入力ピンの値に置き換えます。文章は詳細パネルで編集します", "format 書式 文字列 埋め込み",
                            NodeOp::FormatText, {}, {Data("ReturnValue", PinType::String)}, {});
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                auto d = op("Convert.ToString", "To String", "Utilities|Conversion", "値を文字列にします",
                            "to string 文字列 変換", NodeOp::ToString, {wild("In")}, {Data("ReturnValue", PinType::String)},
                            VariableTypes());
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                auto d = op("Convert.ToFloat", "To Float", "Utilities|Conversion", "整数を小数にします",
                            "to float 変換 小数", NodeOp::ToFloat, {Data("In", PinType::Int)},
                            {Data("ReturnValue", PinType::Float)}, {});
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                auto d = op("Convert.ToInt", "Truncate", "Utilities|Conversion", "小数点以下を切り捨てて整数にします",
                            "to int truncate 整数 切り捨て", NodeOp::ToInt, {Data("In", PinType::Float)},
                            {Data("ReturnValue", PinType::Int)}, {});
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                auto d = op("Convert.ToBool", "To Boolean", "Utilities|Conversion", "0 以外なら true",
                            "to bool 真偽 変換", NodeOp::ToBool, {wild("In")}, {Data("ReturnValue", PinType::Bool)},
                            kScalarTypes);
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                auto d = op("String.Append", "Append", "Utilities|String", "A の後ろに B をつなげます（数値も文字列になります）",
                            "append 連結 文字列 結合 concat", NodeOp::Append,
                            {Data("A", PinType::String), Data("B", PinType::String)},
                            {Data("ReturnValue", PinType::String)}, {});
                d.Style = NodeStyle::PureFunction;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Utility.Select";
                d.Title = "Select";
                d.Category = "Utilities";
                d.Tooltip = "Pick A が true なら A、false なら B を返します";
                d.Keywords = "select 選択 三項 条件";
                d.Op = NodeOp::Select;
                d.Style = NodeStyle::PureFunction;
                d.Inputs = {wild("A"), wild("B"), Data("PickA", PinType::Bool, "true", "Pick A")};
                d.Outputs = {wild("ReturnValue")};
                d.UsesWildcard = true;
                d.WildcardTypes = VariableTypes();
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Utility.Literal";
                d.Title = "Make Literal";
                d.Category = "Utilities";
                d.Tooltip = "決まった値を作ります（型は詳細パネルで変更できます）";
                d.Keywords = "literal 定数 値 constant";
                d.Op = NodeOp::Literal;
                d.Style = NodeStyle::PureFunction;
                d.UsesWildcard = true;
                d.WildcardTypes = {PinType::Bool, PinType::Int, PinType::Float, PinType::Float2, PinType::Float3,
                                   PinType::Float4, PinType::String};
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Utility.PrintString";
                d.Title = "Print String";
                d.Category = "Development";
                d.Tooltip = "出力ログと UNA コンソールに文字列を表示します（数値などもそのままつなげます）";
                d.Keywords = "print log 表示 出力 debug デバッグ";
                d.Op = NodeOp::PrintString;
                d.Style = NodeStyle::Function;
                d.Inputs = {Exec("exec"), Data("InString", PinType::String, "Hello", "In String")};
                d.Outputs = {Exec("then")};
                d.Impure = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Utility.IncrementInt";
                d.Title = "Increment Int";
                d.Category = "Math|Integer";
                d.Tooltip = "つないだ Integer 変数に 1 を足します（Value には変数の Get をつなぎます）";
                d.Keywords = "increment ++ 増やす 加算";
                d.Op = NodeOp::IncrementInt;
                d.Style = NodeStyle::Function;
                d.Inputs = {Exec("exec"), Data("Value", PinType::Int)};
                d.Outputs = {Exec("then"), Data("Result", PinType::Int)};
                d.Impure = true;
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Utility.DecrementInt";
                d.Title = "Decrement Int";
                d.Category = "Math|Integer";
                d.Tooltip = "つないだ Integer 変数から 1 を引きます（Value には変数の Get をつなぎます）";
                d.Keywords = "decrement -- 減らす 減算";
                d.Op = NodeOp::DecrementInt;
                d.Style = NodeStyle::Function;
                d.Inputs = {Exec("exec"), Data("Value", PinType::Int)};
                d.Outputs = {Exec("then"), Data("Result", PinType::Int)};
                d.Impure = true;
                add(d);
            }

            // ---------------------------------------------------------------- 自身・コンポーネント
            {
                NodeDefinition d;
                d.Key = "Self.Self";
                d.Title = "Get a reference to self";
                d.Category = "Utilities";
                d.Tooltip = "このスクリプトが付いているエンティティ";
                d.Keywords = "self 自分 自身 this";
                d.Op = NodeOp::Self;
                d.Style = NodeStyle::VariableGet;
                d.Outputs = {Data("Self", PinType::Entity, {}, "Self")};
                add(d);
            }
            {
                NodeDefinition d;
                d.Key = "Self.Transform";
                d.Title = "Get Self Transform";
                d.Category = "Transform";
                d.Tooltip = "自身の Transform コンポーネント";
                d.Keywords = "transform 自分 位置 座標";
                d.Op = NodeOp::SelfTransform;
                d.Style = NodeStyle::VariableGet;
                d.Outputs = {Data("Transform", PinType::Transform, {}, "Transform")};
                add(d);
            }
            const auto component = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                       NodeOp nodeOp, bool impure) {
                NodeDefinition d;
                d.Key = key;
                d.Title = title;
                d.Category = "Components";
                d.Tooltip = tooltip;
                d.Keywords = keywords;
                d.Op = nodeOp;
                d.Style = impure ? NodeStyle::Function : NodeStyle::PureFunction;
                d.Impure = impure;
                if (impure)
                {
                    d.Inputs.push_back(Exec("exec"));
                    d.Outputs.push_back(Exec("then"));
                }
                d.Inputs.push_back(Data("Target", PinType::Entity, {}, "Target", "未接続なら self"));
                d.UsesWildcard = true;
                return d;
            };
            {
                auto d = component("Component.Get", "Get Component",
                                   "エンティティのコンポーネントを取得します（ない場合は無効なハンドル）",
                                   "getcomponent コンポーネント取得", NodeOp::GetComponent, false);
                d.Outputs.push_back(wild("Component"));
                add(d);
            }
            {
                auto d = component("Component.Has", "Has Component", "エンティティがコンポーネントを持っていれば true",
                                   "hascomponent コンポーネント 持つ", NodeOp::HasComponent, false);
                d.Outputs.push_back(Data("ReturnValue", PinType::Bool));
                add(d);
            }
            {
                auto d = component("Component.Add", "Add Component", "エンティティにコンポーネントを追加します",
                                   "addcomponent コンポーネント追加", NodeOp::AddComponent, true);
                d.Outputs.push_back(wild("Component"));
                add(d);
            }

            // ---------------------------------------------------------------- UNA オリジナル
            const auto original = [&](const char* key, const char* title, const char* tooltip, const char* keywords,
                                      NodeOp nodeOp, bool impure, std::vector<PinSpec> inputs,
                                      std::vector<PinSpec> outputs) {
                NodeDefinition d;
                d.Key = key;
                d.Title = title;
                d.Category = "UNA Original";
                d.Tooltip = tooltip;
                d.Keywords = keywords;
                d.Op = nodeOp;
                d.Style = NodeStyle::Original;
                d.Impure = impure;
                if (impure)
                {
                    inputs.insert(inputs.begin(), Exec("exec"));
                    outputs.insert(outputs.begin(), Exec("then"));
                }
                d.Inputs = std::move(inputs);
                d.Outputs = std::move(outputs);
                return d;
            };
            const PinSpec selfTransform = Data("Target", PinType::Transform, {}, "Target", "未接続なら self の Transform");
            {
                NodeDefinition d;
                d.Key = "Original.EveryNSeconds";
                d.Title = "Event Every N Seconds";
                d.Category = "UNA Original";
                d.Tooltip = "Interval 秒ごとに実行されるイベント（タイマー）。Count は実行した回数";
                d.Keywords = "timer タイマー 定期 周期 秒ごと interval";
                d.Op = NodeOp::EveryNSeconds;
                d.Style = NodeStyle::Event;
                d.Inputs = {Data("Interval", PinType::Float, "1.0")};
                d.Outputs = {Exec("then"), Data("Count", PinType::Int)};
                d.EventGraphOnly = true;
                add(d);
            }
            add(original("Original.OrbitAround", "Orbit Around",
                         "Center を中心に円を描くように Target を動かします（時間から位置を計算するので状態を持ちません）",
                         "orbit 周回 回る 円運動", NodeOp::OrbitAround, true,
                         {selfTransform, Data("Center", PinType::Float3), Data("Radius", PinType::Float, "3.0"),
                          Data("DegreesPerSecond", PinType::Float, "90.0", "Degrees / Sec"),
                          Data("Height", PinType::Float, "0.0")},
                         {Data("Position", PinType::Float3)}));
            add(original("Original.SineBob", "Sine Bob",
                         "Base を Axis 方向に sin 波で揺らした位置を返します（浮遊アイテムの上下運動など）",
                         "bob 揺れ 浮遊 sin 上下", NodeOp::SineBob, false,
                         {Data("Base", PinType::Float3), Data("Axis", PinType::Float3, "0,1,0"),
                          Data("Amplitude", PinType::Float, "0.25"), Data("Frequency", PinType::Float, "1.0", "Frequency (Hz)")},
                         {Data("ReturnValue", PinType::Float3, {}, "Position")}));
            add(original("Original.MoveTowards", "Move Towards Location",
                         "Target を Destination へ一定の速さで近づけます。Arrived は到着したら true（Tick で使います）",
                         "move towards 移動 近づく 追いかける", NodeOp::MoveTowardsTarget, true,
                         {selfTransform, Data("Destination", PinType::Float3), Data("Speed", PinType::Float, "3.0")},
                         {Data("Arrived", PinType::Bool)}));
            add(original("Original.SmoothFollow", "Smooth Follow",
                         "Current から Target へフレームレートに依存せず滑らかに近づけた値を返します（カメラ追従など）",
                         "smooth follow 追従 補間 lerp なめらか", NodeOp::SmoothFollow, false,
                         {Data("Current", PinType::Float3), Data("Target", PinType::Float3),
                          Data("Sharpness", PinType::Float, "5.0")},
                         {Data("ReturnValue", PinType::Float3, {}, "Result")}));
            add(original("Original.RotateContinuously", "Rotate Continuously",
                         "毎秒 Degrees / Sec だけ回転させます（Tick で使います）", "rotate 回転 回す spin",
                         NodeOp::RotateContinuously, true,
                         {selfTransform, Data("DegreesPerSecond", PinType::Float3, "0,90,0", "Degrees / Sec")}, {}));
            add(original("Original.RaycastHit", "Line Trace",
                         "Origin から Direction へレイを飛ばし、当たったかどうかと当たった情報をまとめて返します（自身は除外）",
                         "raycast line trace レイ 当たり判定", NodeOp::RaycastHit, true,
                         {Data("Origin", PinType::Float3), Data("Direction", PinType::Float3, "0,0,1"),
                          Data("MaxDistance", PinType::Float, "100.0", "Max Distance")},
                         {Data("Hit", PinType::Bool, {}, "Hit"), Data("HitEntity", PinType::Entity, {}, "Hit Entity"),
                          Data("HitPoint", PinType::Float3, {}, "Hit Point"),
                          Data("HitNormal", PinType::Float3, {}, "Hit Normal"), Data("Distance", PinType::Float)}));
            add(original("Original.SampleMatter", "Sample Matter",
                         "直近の温度・液相質量比・熱流を取得します。温度が Threshold 以上なら At or Above が true。"
                         "未計算・対象外なら数値は 0、Valid と At or Above は false です",
                         "matter sample science temperature threshold 物質 温度 熱流 液相 閾値 自然科学", NodeOp::SampleMatter, true,
                         {Data("Target", PinType::Entity, {}, "Target", "未接続なら self"),
                          Data("ThresholdK", PinType::Float, "373.15", "Threshold (K)")},
                         {Data("Valid", PinType::Bool), Data("TemperatureK", PinType::Float, {}, "Temperature (K)"),
                          Data("LiquidFraction", PinType::Float, {}, "Liquid Fraction", "全質量に占める液体の割合（0～1）"),
                          Data("HeatFlowW", PinType::Float, {}, "Heat Flow (W)"),
                          Data("AtOrAbove", PinType::Bool, {}, "At or Above")}));
            add(original("Original.IsGrounded", "Is Grounded",
                         "Target の真下にレイを飛ばし、Distance 以内に地面があるか調べます", "grounded 接地 地面 ジャンプ",
                         NodeOp::IsGrounded, true, {selfTransform, Data("Distance", PinType::Float, "1.1")},
                         {Data("Grounded", PinType::Bool), Data("Ground", PinType::Entity)}));
            add(original("Original.SimpleMove", "Simple Move (WASD)",
                         "WASD / 矢印キー / 左スティックの入力で Target を XZ 平面上に動かします（Tick で使います）",
                         "move wasd 移動 キャラクター 操作", NodeOp::SimpleMove, true,
                         {selfTransform, Data("Speed", PinType::Float, "5.0")},
                         {Data("MoveInput", PinType::Float2, {}, "Move Input")}));
            add(original("Original.SpawnEntityAt", "Spawn Entity At",
                         "エンティティを作って Location に置きます。Life Seconds が 0 より大きければその秒数後に破棄します",
                         "spawn 生成 作成 entity 出現", NodeOp::SpawnEntityAt, true,
                         {Data("Name", PinType::String, "Spawned"), Data("Location", PinType::Float3),
                          Data("LifeSeconds", PinType::Float, "0.0", "Life Seconds")},
                         {Data("Spawned", PinType::Entity)}));
            add(original("Original.LookAtEntity", "Look At Entity", "Target を Look Target の方へ向けます",
                         "look at 向く 注視", NodeOp::LookAtEntity, true,
                         {selfTransform, Data("LookTarget", PinType::Entity, {}, "Look Target")}, {}));
            {
                NodeDefinition d;
                d.Key = "Original.Countdown";
                d.Title = "Countdown Timer";
                d.Category = "UNA Original";
                d.Tooltip = "Start で秒読みを始め、0 になったら Finished を実行します。Stop で止めます。Remaining は残り秒";
                d.Keywords = "countdown timer タイマー 秒読み 制限時間";
                d.Op = NodeOp::Countdown;
                d.Style = NodeStyle::Latent;
                d.Inputs = {Exec("Start", "Start"), Exec("Stop", "Stop"), Data("Seconds", PinType::Float, "3.0")};
                d.Outputs = {Exec("then"), Exec("Finished", "Finished"), Data("Remaining", PinType::Float)};
                d.EventGraphOnly = true;
                d.Impure = true;
                add(d);
            }
        }

        void AddCatalogDefinitions(std::vector<NodeDefinition>& defs)
        {
            // 静的関数（Math:: / Input:: / World:: など）
            const auto& functions = ApiCatalog::GetStaticFunctions();
            for (const auto& function : functions)
            {
                // 物質状態は float4 の各成分を型付きピンで返す専用ノードのみを表示する。
                if (function.Id == BuiltinFunctionId::Matter_Sample)
                    continue;
                NodeDefinition d;
                std::string types;
                for (ValueType parameter : function.ParameterTypes)
                {
                    types += (types.empty() ? "" : ",") + std::string(GetValueTypeName(parameter));
                }
                if (function.AcceptsAnySingleArgument)
                {
                    types = "any";
                }
                d.Key = "Static:" + function.NamespaceName + "::" + function.FunctionName + "(" + types + ")";
                d.Title = SplitCamelCase(function.FunctionName);
                d.Category = function.NamespaceName;
                d.Tooltip = function.DisplaySignature + "\n" + function.Description;
                d.Keywords = function.NamespaceName + "::" + function.FunctionName + " " + function.Description;
                d.Op = NodeOp::CallStatic;
                d.Static = &function;
                d.Impure = function.ReturnType == ValueType::Void || IsImpureStatic(function.Id);
                d.Style = d.Impure ? NodeStyle::Function : NodeStyle::PureFunction;
                if (d.Impure)
                {
                    d.Inputs.push_back(Exec("exec"));
                    d.Outputs.push_back(Exec("then"));
                }
                const auto names = ParseParameterNames(function.DisplaySignature);
                if (function.AcceptsAnySingleArgument)
                {
                    d.Inputs.push_back(Data("Value", PinType::String, {}, "Value"));
                }
                for (size_t i = 0; i < function.ParameterTypes.size(); ++i)
                {
                    const std::string name = i < names.size() ? names[i] : "Arg" + std::to_string(i);
                    d.Inputs.push_back(Data(name, FromValueType(function.ParameterTypes[i]), {}, Capitalize(name)));
                }
                if (function.ReturnType != ValueType::Void)
                {
                    d.Outputs.push_back(Data("ReturnValue", FromValueType(function.ReturnType), {}, "Return Value"));
                }
                defs.push_back(std::move(d));
            }

            // 同じ名前の関数（オーバーロード）は引数名を見出しに足して区別する
            std::map<std::string, int> titleCounts;
            for (const auto& d : defs)
            {
                if (d.Op == NodeOp::CallStatic)
                {
                    ++titleCounts[d.Category + "/" + d.Title];
                }
            }
            for (auto& d : defs)
            {
                if (d.Op != NodeOp::CallStatic || titleCounts[d.Category + "/" + d.Title] < 2)
                {
                    continue;
                }
                std::string suffix;
                for (const auto& pin : d.Inputs)
                {
                    if (pin.Type != PinType::Exec)
                    {
                        suffix += (suffix.empty() ? "" : ", ") + std::string(PinTypeDisplayName(pin.Type));
                    }
                }
                d.Title += " (" + suffix + ")";
            }

            // コンポーネントのフィールド（Transform.Position など）
            for (const auto& field : ApiCatalog::GetMemberFields())
            {
                if (IsVectorType(field.OwnerType) || IsArrayType(field.OwnerType))
                {
                    continue; // ベクトルの x / y / z は Break Vector、配列は Array のノードで扱う
                }
                const PinType owner = FromValueType(field.OwnerType);
                const std::string ownerName = GetValueTypeName(field.OwnerType);
                const PinSpec target = Data("Target", owner, {}, "Target",
                                            owner == PinType::String ? ""
                                            : owner == PinType::Entity ? "未接続なら self" : "未接続なら self の " + ownerName);
                {
                    NodeDefinition d;
                    d.Key = "Field:" + ownerName + "." + field.FieldName + ".Get";
                    d.Title = "Get " + SplitCamelCase(field.FieldName);
                    d.Category = ownerName;
                    d.Tooltip = ownerName + "." + field.FieldName + " を取得します\n" + field.Description;
                    d.Keywords = ownerName + "." + field.FieldName + " get " + field.Description;
                    d.Op = NodeOp::GetField;
                    d.Style = NodeStyle::PureFunction;
                    d.Field = &field;
                    d.OwnerType = field.OwnerType;
                    d.Inputs = {target};
                    d.Outputs = {Data(field.FieldName, FromValueType(field.FieldType), {}, SplitCamelCase(field.FieldName))};
                    defs.push_back(std::move(d));
                }
                if (!field.IsReadOnly)
                {
                    NodeDefinition d;
                    d.Key = "Field:" + ownerName + "." + field.FieldName + ".Set";
                    d.Title = "Set " + SplitCamelCase(field.FieldName);
                    d.Category = ownerName;
                    d.Tooltip = ownerName + "." + field.FieldName + " を変更します\n" + field.Description;
                    d.Keywords = ownerName + "." + field.FieldName + " set " + field.Description;
                    d.Op = NodeOp::SetField;
                    d.Style = NodeStyle::Function;
                    d.Field = &field;
                    d.OwnerType = field.OwnerType;
                    d.Impure = true;
                    // Camera.Target の注視点は、操作対象の Camera ピン（Target）と区別する。
                    const std::string valueName = field.Id == BuiltinFieldId::Camera_Target ? "TargetPosition" : field.FieldName;
                    d.Inputs = {Exec("exec"), target,
                                Data(valueName, FromValueType(field.FieldType), {}, SplitCamelCase(valueName))};
                    d.Outputs = {Exec("then")};
                    defs.push_back(std::move(d));
                }
            }

            // メソッド（Transform.Translate / Entity.GetName など）
            for (const auto& method : ApiCatalog::GetMemberMethods())
            {
                if (IsArrayType(method.OwnerType))
                {
                    continue; // 型ごとに分けず、Array のノードで扱う
                }
                const PinType owner = FromValueType(method.OwnerType);
                const std::string ownerName = GetValueTypeName(method.OwnerType);
                const bool vectorOwner = IsVectorType(method.OwnerType);
                NodeDefinition d;
                std::string types;
                for (ValueType parameter : method.ParameterTypes)
                {
                    types += (types.empty() ? "" : ",") + std::string(GetValueTypeName(parameter));
                }
                d.Key = "Method:" + ownerName + "." + method.MethodName + "(" + types + ")";
                d.Title = SplitCamelCase(method.MethodName);
                if (vectorOwner)
                {
                    d.Title += " (" + std::string(PinTypeDisplayName(owner)) + ")";
                }
                d.Category = vectorOwner ? "Math|Vector" : ownerName;
                d.Tooltip = method.DisplaySignature + "\n" + method.Description;
                d.Keywords = ownerName + "." + method.MethodName + " " + method.Description;
                d.Op = NodeOp::CallMethod;
                d.Method = &method;
                d.OwnerType = method.OwnerType;
                d.Impure = method.ReturnType == ValueType::Void || method.Id == BuiltinMethodId::Entity_SetParent;
                d.Style = d.Impure ? NodeStyle::Function : NodeStyle::PureFunction;
                if (d.Impure)
                {
                    d.Inputs.push_back(Exec("exec"));
                    d.Outputs.push_back(Exec("then"));
                }
                d.Inputs.push_back(Data("Target", owner, {}, "Target",
                                        vectorOwner || owner == PinType::String ? ""
                                        : owner == PinType::Entity ? "未接続なら self"
                                                                   : "未接続なら self の " + ownerName));
                const auto names = ParseParameterNames(method.DisplaySignature);
                for (size_t i = 0; i < method.ParameterTypes.size(); ++i)
                {
                    const std::string name = i < names.size() ? names[i] : "Arg" + std::to_string(i);
                    d.Inputs.push_back(Data(name, FromValueType(method.ParameterTypes[i]), {}, Capitalize(name)));
                }
                if (method.ReturnType != ValueType::Void)
                {
                    d.Outputs.push_back(Data("ReturnValue", FromValueType(method.ReturnType), {}, "Return Value"));
                }
                defs.push_back(std::move(d));
            }

            // 同じ名前のメソッド（Destroy() と Destroy(float)）を区別する
            std::map<std::string, int> methodCounts;
            for (const auto& d : defs)
            {
                if (d.Op == NodeOp::CallMethod)
                {
                    ++methodCounts[d.Category + "/" + d.Title];
                }
            }
            for (auto& d : defs)
            {
                if (d.Op == NodeOp::CallMethod && methodCounts[d.Category + "/" + d.Title] > 1 &&
                    !d.Method->ParameterTypes.empty())
                {
                    d.Title += " (" + std::string(PinTypeDisplayName(FromValueType(d.Method->ParameterTypes[0]))) + ")";
                }
            }
        }
    }

    const std::vector<NodeDefinition>& Definitions()
    {
        static const std::vector<NodeDefinition> definitions = [] {
            std::vector<NodeDefinition> defs;
            AddFixedDefinitions(defs);
            AddCatalogDefinitions(defs);
            return defs;
        }();
        return definitions;
    }

    const NodeDefinition* FindDefinition(const std::string& key)
    {
        static const std::unordered_map<std::string, const NodeDefinition*> index = [] {
            std::unordered_map<std::string, const NodeDefinition*> map;
            for (const auto& def : Definitions())
            {
                map.emplace(def.Key, &def);
            }
            return map;
        }();
        const auto found = index.find(key);
        return found != index.end() ? found->second : nullptr;
    }

    // ======================================================================== グラフ
    Node* Graph::FindNode(uint32_t id)
    {
        for (auto& node : Nodes)
        {
            if (node.Id == id)
            {
                return &node;
            }
        }
        return nullptr;
    }

    const Node* Graph::FindNode(uint32_t id) const
    {
        return const_cast<Graph*>(this)->FindNode(id);
    }

    Node* Graph::FindPinOwner(uint32_t pinId, Pin** outPin)
    {
        for (auto& node : Nodes)
        {
            for (auto* pins : {&node.Inputs, &node.Outputs})
            {
                for (auto& pin : *pins)
                {
                    if (pin.Id == pinId)
                    {
                        if (outPin)
                        {
                            *outPin = &pin;
                        }
                        return &node;
                    }
                }
            }
        }
        return nullptr;
    }

    const Node* Graph::FindPinOwner(uint32_t pinId, const Pin** outPin) const
    {
        Pin* pin = nullptr;
        const Node* node = const_cast<Graph*>(this)->FindPinOwner(pinId, &pin);
        if (outPin)
        {
            *outPin = pin;
        }
        return node;
    }

    const Link* Graph::FindLinkTo(uint32_t inputPin) const
    {
        for (const auto& link : Links)
        {
            if (link.To == inputPin)
            {
                return &link;
            }
        }
        return nullptr;
    }

    std::vector<const Link*> Graph::FindLinksFrom(uint32_t outputPin) const
    {
        std::vector<const Link*> result;
        for (const auto& link : Links)
        {
            if (link.From == outputPin)
            {
                result.push_back(&link);
            }
        }
        return result;
    }

    bool Graph::IsPinLinked(uint32_t pinId) const
    {
        return std::any_of(Links.begin(), Links.end(),
                           [pinId](const Link& link) { return link.From == pinId || link.To == pinId; });
    }

    void Graph::RemoveLinksOfPin(uint32_t pinId)
    {
        Links.erase(std::remove_if(Links.begin(), Links.end(),
                                   [pinId](const Link& link) { return link.From == pinId || link.To == pinId; }),
                    Links.end());
    }

    void Graph::RemoveNode(uint32_t nodeId)
    {
        const Node* node = FindNode(nodeId);
        if (!node)
        {
            return;
        }
        for (const auto* pins : {&node->Inputs, &node->Outputs})
        {
            for (const auto& pin : *pins)
            {
                RemoveLinksOfPin(pin.Id);
            }
        }
        Nodes.erase(std::remove_if(Nodes.begin(), Nodes.end(), [nodeId](const Node& n) { return n.Id == nodeId; }),
                    Nodes.end());
    }

    Variable* Asset::FindVariable(const std::string& name)
    {
        for (auto& variable : Variables)
        {
            if (variable.Name == name)
            {
                return &variable;
            }
        }
        return nullptr;
    }

    const Variable* Asset::FindVariable(const std::string& name) const
    {
        return const_cast<Asset*>(this)->FindVariable(name);
    }

    Graph* Asset::FindGraph(const std::string& name)
    {
        for (auto& graph : Graphs)
        {
            if (graph.Name == name)
            {
                return &graph;
            }
        }
        return nullptr;
    }

    const Graph* Asset::FindGraph(const std::string& name) const
    {
        return const_cast<Asset*>(this)->FindGraph(name);
    }

    bool Asset::IsNameUsed(const std::string& name) const
    {
        if (FindVariable(name) || FindGraph(name))
        {
            return true;
        }
        for (const auto& graph : Graphs)
        {
            for (const auto& node : graph.Nodes)
            {
                if (node.Key == "Event.Custom" && node.Name == name)
                {
                    return true;
                }
            }
        }
        return false;
    }

    std::string Asset::MakeUniqueName(const std::string& base) const
    {
        if (!IsNameUsed(base))
        {
            return base;
        }
        for (int i = 0;; ++i)
        {
            const std::string candidate = base + "_" + std::to_string(i);
            if (!IsNameUsed(candidate))
            {
                return candidate;
            }
        }
    }

    Asset MakeDefaultAsset()
    {
        Asset asset;
        Graph eventGraph;
        eventGraph.Name = "EventGraph";
        eventGraph.Kind = GraphKind::Event;
        asset.Graphs.push_back(std::move(eventGraph));
        Graph& graph = asset.Graphs[0];
        AddNode(asset, graph, "Event.BeginPlay", 0.0f, 0.0f);
        AddNode(asset, graph, "Event.Tick", 0.0f, 200.0f);
        return asset;
    }

    int AddFunctionGraph(Asset& asset, const std::string& name)
    {
        Graph graph;
        graph.Name = asset.MakeUniqueName(name);
        graph.Kind = GraphKind::Function;
        asset.Graphs.push_back(std::move(graph));
        const int index = static_cast<int>(asset.Graphs.size()) - 1;
        AddNode(asset, asset.Graphs[index], "Function.Entry", 0.0f, 0.0f);
        AddNode(asset, asset.Graphs[index], "Function.Result", 420.0f, 0.0f);
        return index;
    }

    Node& AddNode(Asset& asset, Graph& graph, const std::string& key, float x, float y, const std::string& name,
                  PinType valueType)
    {
        Node node;
        node.Id = asset.AllocateId();
        node.Key = key;
        node.X = x;
        node.Y = y;
        node.Name = name;
        node.ValueType = valueType;
        const NodeDefinition* def = FindDefinition(key);
        if (def)
        {
            switch (def->Op)
            {
                case NodeOp::Sequence:
                case NodeOp::SwitchInt:
                case NodeOp::MultiGate:
                    node.Count = def->Op == NodeOp::SwitchInt ? 3 : 2;
                    break;
                case NodeOp::SwitchString:
                    node.Cases = {"A", "B"};
                    break;
                case NodeOp::ArrayMake:
                    node.Count = 3;
                    break;
                case NodeOp::FormatText:
                    if (node.Name.empty())
                    {
                        node.Name = "{A} / {B}";
                    }
                    break;
                case NodeOp::Timeline:
                    node.Cases = {"0,0", "1,1"};
                    break;
                case NodeOp::InputKeyEvent:
                    if (node.Name.empty())
                    {
                        node.Name = "Space";
                    }
                    break;
                case NodeOp::CustomEvent:
                    if (node.Name.empty())
                    {
                        node.Name = asset.MakeUniqueName("CustomEvent");
                    }
                    break;
                case NodeOp::Comment:
                    node.Comment = "コメント";
                    node.Width = 400.0f;
                    node.Height = 200.0f;
                    break;
                case NodeOp::PrintString:
                    node.Count = 0; // 0 = Log, 1 = Warning, 2 = Error
                    break;
                default:
                    break;
            }
            if (node.ValueType == PinType::Wildcard && def->UsesWildcard && def->Op != NodeOp::Reroute)
            {
                if (def->Op == NodeOp::GetComponent || def->Op == NodeOp::HasComponent || def->Op == NodeOp::AddComponent)
                {
                    node.ValueType = PinType::Physics;
                }
                else if (def->Op == NodeOp::MakeVector || def->Op == NodeOp::BreakVector ||
                         def->Op == NodeOp::ScaleVector)
                {
                    node.ValueType = PinType::Float3;
                }
                else if (!def->WildcardTypes.empty() &&
                         std::find(def->WildcardTypes.begin(), def->WildcardTypes.end(), PinType::Float) ==
                             def->WildcardTypes.end())
                {
                    node.ValueType = def->WildcardTypes.front();
                }
                else
                {
                    node.ValueType = PinType::Float;
                }
            }
        }
        graph.Nodes.push_back(std::move(node));
        Node& added = graph.Nodes.back();
        ReconstructNode(asset, graph, added);
        return added;
    }

    namespace
    {
        // 定義と設定から、そのノードが持つべきピンを作る
        void BuildPinSpecs(const Asset& asset, const Graph& graph, const Node& node, std::vector<PinSpec>& inputs,
                           std::vector<PinSpec>& outputs, bool& keepExisting)
        {
            keepExisting = false;
            const NodeDefinition* def = FindDefinition(node.Key);
            if (!def)
            {
                keepExisting = true;
                return;
            }
            inputs = def->Inputs;
            outputs = def->Outputs;
            const PinType resolved = node.ValueType;
            for (auto* pins : {&inputs, &outputs})
            {
                for (auto& pin : *pins)
                {
                    if (pin.Type == PinType::WildcardArray)
                    {
                        const PinType array = ArrayPinTypeOf(resolved);
                        pin.Type = array == PinType::Wildcard ? PinType::WildcardArray : array;
                    }
                    else if (pin.Type == PinType::Wildcard)
                    {
                        pin.Type = resolved;
                        if (pin.Default.empty())
                        {
                            pin.Default = DefaultForType(resolved);
                        }
                    }
                }
            }
            switch (def->Op)
            {
                case NodeOp::FunctionEntry:
                    for (const auto& parameter : graph.Inputs)
                    {
                        outputs.push_back(Data(parameter.Name, parameter.Type, {}, parameter.Name));
                    }
                    break;
                case NodeOp::FunctionResult:
                    if (graph.HasOutput)
                    {
                        inputs.push_back(Data("ReturnValue", graph.OutputType, {}, "Return Value"));
                    }
                    break;
                case NodeOp::CallFunction:
                {
                    const Graph* function = asset.FindGraph(node.Name);
                    if (!function || function->Kind != GraphKind::Function)
                    {
                        keepExisting = true;
                        return;
                    }
                    if (!function->Pure)
                    {
                        inputs.push_back(Exec("exec"));
                        outputs.push_back(Exec("then"));
                    }
                    for (const auto& parameter : function->Inputs)
                    {
                        inputs.push_back(Data(parameter.Name, parameter.Type, {}, parameter.Name));
                    }
                    if (function->HasOutput)
                    {
                        outputs.push_back(Data("ReturnValue", function->OutputType, {}, "Return Value"));
                    }
                    break;
                }
                case NodeOp::VariableGet:
                case NodeOp::VariableSet:
                {
                    const Variable* variable = asset.FindVariable(node.Name);
                    if (!variable)
                    {
                        keepExisting = true;
                        return;
                    }
                    if (def->Op == NodeOp::VariableGet)
                    {
                        outputs.push_back(Data("Value", variable->Type, {}, variable->Name));
                    }
                    else
                    {
                        inputs.push_back(Exec("exec"));
                        inputs.push_back(Data("Value", variable->Type, variable->Default, variable->Name));
                        outputs.push_back(Exec("then"));
                        outputs.push_back(Data("Output", variable->Type, {}, ""));
                    }
                    break;
                }
                case NodeOp::Sequence:
                    for (int i = 0; i < (std::max)(node.Count, 1); ++i)
                    {
                        outputs.push_back(Exec("Then" + std::to_string(i), "Then " + std::to_string(i)));
                    }
                    break;
                case NodeOp::ArrayMake:
                    for (int i = 0; i < (std::max)(node.Count, 0); ++i)
                    {
                        inputs.push_back(Data("Item" + std::to_string(i), resolved, {}, "[" + std::to_string(i) + "]"));
                    }
                    break;
                case NodeOp::FormatText:
                    for (const auto& name : FormatPlaceholders(node.Name))
                    {
                        inputs.push_back(Data(name, PinType::String));
                    }
                    break;
                case NodeOp::MultiGate:
                    for (int i = 0; i < (std::max)(node.Count, 1); ++i)
                    {
                        outputs.push_back(Exec("Out" + std::to_string(i), "Out " + std::to_string(i)));
                    }
                    break;
                case NodeOp::SwitchInt:
                    for (int i = 0; i < (std::max)(node.Count, 1); ++i)
                    {
                        outputs.push_back(Exec("Case" + std::to_string(i), std::to_string(i)));
                    }
                    outputs.push_back(Exec("Default", "Default"));
                    break;
                case NodeOp::SwitchString:
                    for (size_t i = 0; i < node.Cases.size(); ++i)
                    {
                        outputs.push_back(Exec("Case" + std::to_string(i), node.Cases[i]));
                    }
                    outputs.push_back(Exec("Default", "Default"));
                    break;
                case NodeOp::MakeVector:
                case NodeOp::BreakVector:
                {
                    static const char* kComponents[] = {"X", "Y", "Z", "W"};
                    const int dimension = (std::max)(GetVectorDimension(ToValueType(resolved)), 2);
                    std::vector<PinSpec> components;
                    for (int i = 0; i < dimension; ++i)
                    {
                        components.push_back(Data(kComponents[i], PinType::Float));
                    }
                    const PinSpec vector = Data(def->Op == NodeOp::MakeVector ? "ReturnValue" : "InVec", resolved, {},
                                                PinTypeDisplayName(resolved));
                    if (def->Op == NodeOp::MakeVector)
                    {
                        inputs = components;
                        outputs = {vector};
                    }
                    else
                    {
                        inputs = {vector};
                        outputs = components;
                    }
                    break;
                }
                case NodeOp::Literal:
                    inputs = {Data("Value", resolved, {}, "Value")};
                    outputs = {Data("ReturnValue", resolved, {}, "Return Value")};
                    break;
                default:
                    break;
            }
        }

        // 読み込み・Undo では保存時のピンをそのまま使うことが多い。両端の型を一度だけ確認する。
        // 欠損・型違いはここでは直さず、従来どおり各ノードの再構築順に判定する。
        bool VerifyLinks(const Graph& graph)
        {
            // 小規模なら直接走査。大きなグラフでも最大 ID や未接続ノード数に比例する領域を使わない。
            struct Endpoint
            {
                uint32_t Id;
                const Pin* Value = nullptr;
            };
            std::vector<Endpoint> endpoints;
            const auto endpoint = [&](uint32_t id) -> Endpoint* {
                auto it = std::ranges::lower_bound(endpoints, id, {}, &Endpoint::Id);
                return it != endpoints.end() && it->Id == id ? &*it : nullptr;
            };
            if (graph.Links.size() >= 32)
            {
                endpoints.reserve(2 * graph.Links.size());
                for (const auto& link : graph.Links)
                {
                    endpoints.push_back({link.From});
                    endpoints.push_back({link.To});
                }
                std::ranges::sort(endpoints, {}, &Endpoint::Id);
                for (const auto& node : graph.Nodes)
                {
                    for (const auto* pins : {&node.Inputs, &node.Outputs})
                    {
                        for (const auto& pin : *pins)
                        {
                            if (pin.Id < endpoints.front().Id || pin.Id > endpoints.back().Id)
                            {
                                continue;
                            }
                            if (Endpoint* entry = endpoint(pin.Id); entry && !entry->Value)
                            {
                                entry->Value = &pin; // FindPinOwner と同じく、重複 ID は最初のピンを使う
                            }
                        }
                    }
                }
            }
            const auto findPin = [&](uint32_t id) {
                if (const Endpoint* entry = endpoint(id))
                {
                    return entry->Value;
                }
                const Pin* pin = nullptr;
                graph.FindPinOwner(id, &pin);
                return pin;
            };
            for (const auto& link : graph.Links)
            {
                const Pin* from = findPin(link.From);
                const Pin* to = findPin(link.To);
                if (!from || !to || !CanConvert(from->Type, to->Type))
                {
                    return false;
                }
            }
            return true;
        }
    }

    static void ReconstructNodeImpl(Asset& asset, Graph& graph, Node& node, bool& linksVerified)
    {
        std::vector<PinSpec> inputs;
        std::vector<PinSpec> outputs;
        bool keepExisting = false;
        BuildPinSpecs(asset, graph, node, inputs, outputs, keepExisting);
        if (keepExisting)
        {
            return; // 参照先（変数や関数）が見つからない：リンクを残したまま、コンパイルでエラーにする
        }

        // 旧形式では Camera と float3 の両方が Target。名前で照合する前に注視点を分ける。
        if (node.Key == "Field:Camera.Target.Set" && node.Inputs.size() == 3 && node.Inputs.back().Name == "Target")
        {
            Pin& position = node.Inputs.back();
            position.Name = inputs.back().Name;
            if (position.Id == node.Inputs[1].Id)
            {
                position.Id = asset.AllocateId(); // 旧エディターで再保存して ID が重なった場合
                linksVerified = false;
            }
        }

        const auto rebuild = [&](std::vector<Pin>& pins, const std::vector<PinSpec>& specs, bool isInput) {
            std::vector<Pin> rebuilt;
            for (const auto& spec : specs)
            {
                Pin pin;
                pin.Name = spec.Name;
                pin.Label = spec.Label;
                pin.Type = spec.Type;
                pin.IsInput = isInput;
                pin.Default = spec.Default;
                pin.Tooltip = spec.Tooltip;
                const auto old = std::find_if(pins.begin(), pins.end(), [&](const Pin& p) { return p.Name == spec.Name; });
                if (old != pins.end())
                {
                    pin.Id = old->Id;
                    if (old->Type == spec.Type)
                    {
                        pin.Default = old->Default;
                    }
                }
                else
                {
                    pin.Id = asset.AllocateId();
                }
                rebuilt.push_back(std::move(pin));
            }
            // ピンの並び・ID・型が変わったら、このノード以降は通常のリンク検証に戻す。
            if (linksVerified)
            {
                linksVerified = std::equal(pins.begin(), pins.end(), rebuilt.begin(), rebuilt.end(),
                                           [](const Pin& a, const Pin& b) { return a.Id == b.Id && a.Type == b.Type; });
            }
            if (!linksVerified)
            {
                // なくなったピンのリンクを外す
                for (const auto& old : pins)
                {
                    if (std::none_of(rebuilt.begin(), rebuilt.end(), [&](const Pin& p) { return p.Id == old.Id; }))
                    {
                        graph.RemoveLinksOfPin(old.Id);
                    }
                }
            }
            pins = std::move(rebuilt);
        };
        rebuild(node.Inputs, inputs, true);
        rebuild(node.Outputs, outputs, false);
        if (linksVerified)
        {
            return;
        }

        // 型が合わなくなったリンクを外す
        std::vector<uint32_t> invalid;
        for (const auto& link : graph.Links)
        {
            const Pin* from = nullptr;
            const Pin* to = nullptr;
            const Node* fromNode = graph.FindPinOwner(link.From, &from);
            const Node* toNode = graph.FindPinOwner(link.To, &to);
            if (!fromNode || !toNode || !from || !to)
            {
                invalid.push_back(link.Id);
                continue;
            }
            if ((fromNode->Id == node.Id || toNode->Id == node.Id) && !CanConvert(from->Type, to->Type))
            {
                invalid.push_back(link.Id);
            }
        }
        graph.Links.erase(std::remove_if(graph.Links.begin(), graph.Links.end(),
                                         [&](const Link& link) {
                                             return std::find(invalid.begin(), invalid.end(), link.Id) != invalid.end();
                                         }),
                          graph.Links.end());
    }

    void ReconstructNode(Asset& asset, Graph& graph, Node& node)
    {
        bool linksVerified = false;
        ReconstructNodeImpl(asset, graph, node, linksVerified);
    }

    void ReconstructAll(Asset& asset)
    {
        for (auto& graph : asset.Graphs)
        {
            bool linksVerified = graph.Nodes.size() >= 8 && !graph.Links.empty() && VerifyLinks(graph);
            for (auto& node : graph.Nodes)
            {
                ReconstructNodeImpl(asset, graph, node, linksVerified);
            }
        }
    }

    NodeStyle GetNodeStyle(const Node& node)
    {
        const NodeDefinition* def = FindDefinition(node.Key);
        if (!def)
        {
            return NodeStyle::Function;
        }
        if (def->Op == NodeOp::CallFunction)
        {
            const bool hasExec = std::any_of(node.Inputs.begin(), node.Inputs.end(),
                                             [](const Pin& p) { return p.Type == PinType::Exec; });
            return hasExec ? NodeStyle::Function : NodeStyle::PureFunction;
        }
        return def->Style;
    }

    bool IsSingletonEvent(NodeOp op)
    {
        switch (op)
        {
            case NodeOp::EventBeginPlay:
            case NodeOp::EventTick:
            case NodeOp::EventEndPlay:
            case NodeOp::EventPhysicsTick:
            case NodeOp::EventHit:
            case NodeOp::EventHitStay:
            case NodeOp::EventHitEnd:
            case NodeOp::EventBeginOverlap:
            case NodeOp::EventOverlapStay:
            case NodeOp::EventEndOverlap:
                return true;
            default:
                return false;
        }
    }

    bool IsPureNode(const Node& node)
    {
        for (const auto* pins : {&node.Inputs, &node.Outputs})
        {
            for (const auto& pin : *pins)
            {
                if (pin.Type == PinType::Exec)
                {
                    return false;
                }
            }
        }
        const NodeDefinition* def = FindDefinition(node.Key);
        if (def && (def->Style == NodeStyle::Event || def->Op == NodeOp::FunctionEntry))
        {
            return false;
        }
        return true;
    }

    std::string NodeTitle(const Asset& asset, const Node& node)
    {
        (void)asset;
        const NodeDefinition* def = FindDefinition(node.Key);
        if (!def)
        {
            return "不明なノード (" + node.Key + ")";
        }
        switch (def->Op)
        {
            case NodeOp::VariableGet:
            case NodeOp::CallFunction:
            case NodeOp::CustomEvent:
            case NodeOp::CallCustomEvent:
                return node.Name;
            case NodeOp::InputKeyEvent:
                return node.Name + " (Key)";
            case NodeOp::MouseButtonEvent:
            {
                static const char* kButtons[] = {"Left Mouse Button", "Right Mouse Button", "Middle Mouse Button"};
                return kButtons[std::clamp(node.Count, 0, 2)];
            }
            case NodeOp::GetComponent:
            case NodeOp::HasComponent:
            case NodeOp::AddComponent:
                return def->Title + " (" + PinTypeDisplayName(node.ValueType) + ")";
            case NodeOp::MakeVector:
                return std::string("Make ") + PinTypeDisplayName(node.ValueType);
            case NodeOp::BreakVector:
                return std::string("Break ") + PinTypeDisplayName(node.ValueType);
            case NodeOp::Literal:
                return std::string("Make Literal ") + PinTypeDisplayName(node.ValueType);
            case NodeOp::Comment:
                return node.Comment;
            default:
                return def->Title;
        }
    }

    namespace
    {
        bool IsWildcardAllowed(const NodeDefinition& def, PinType type)
        {
            if (def.Op == NodeOp::Reroute)
            {
                return type != PinType::Wildcard;
            }
            if (type == PinType::Exec || type == PinType::Wildcard)
            {
                return false;
            }
            if (def.Op == NodeOp::GetComponent || def.Op == NodeOp::AddComponent || def.Op == NodeOp::HasComponent)
            {
                return IsComponentPinType(type);
            }
            return def.WildcardTypes.empty() ||
                   std::find(def.WildcardTypes.begin(), def.WildcardTypes.end(), type) != def.WildcardTypes.end();
        }

        // ノードのワイルドカードピンが、ほかのリンクで型を決められているか
        bool IsWildcardSpec(const NodeDefinition& def, const Pin& pin)
        {
            for (const auto& spec : pin.IsInput ? def.Inputs : def.Outputs)
            {
                if (spec.Name == pin.Name)
                {
                    return spec.Type == PinType::Wildcard || spec.Type == PinType::WildcardArray;
                }
            }
            // ピンを増やせる Make Array の要素
            return def.Op == NodeOp::ArrayMake;
        }

        // ピンを other につないだとき、ノードの Wildcard が何になるか（決められなければ Wildcard）
        PinType WildcardFor(const NodeDefinition& def, const Pin& pin, PinType other)
        {
            for (const auto& spec : pin.IsInput ? def.Inputs : def.Outputs)
            {
                if (spec.Name == pin.Name && spec.Type == PinType::WildcardArray)
                {
                    return ArrayElementPinType(other);
                }
            }
            return other;
        }

        bool HasOtherWildcardLinks(const Graph& graph, const Node& node, const NodeDefinition& def, uint32_t exceptPin)
        {
            const auto isWildPin = [&def](const Pin& pin, bool) {
                return IsWildcardSpec(def, pin) || def.Op == NodeOp::MakeVector || def.Op == NodeOp::BreakVector;
            };
            for (const auto& pin : node.Inputs)
            {
                if (pin.Id != exceptPin && isWildPin(pin, true) && graph.IsPinLinked(pin.Id))
                {
                    return true;
                }
            }
            for (const auto& pin : node.Outputs)
            {
                // データ出力は分岐できる。入力の差し替えと違い、同じ出力の既存リンクも型を固定する。
                // 実行ピンも扱う中継点は従来の型解決を維持する。
                if ((pin.Id != exceptPin || def.Op != NodeOp::Reroute) && isWildPin(pin, false) &&
                    graph.IsPinLinked(pin.Id))
                {
                    return true;
                }
            }
            return false;
        }

        // pin がノード定義上ワイルドカードか
        bool IsWildcardPin(const Node& node, const Pin& pin)
        {
            const NodeDefinition* def = FindDefinition(node.Key);
            if (!def || !def->UsesWildcard)
            {
                return false;
            }
            if (def->Op == NodeOp::MakeVector)
            {
                return !pin.IsInput;
            }
            if (def->Op == NodeOp::BreakVector)
            {
                return pin.IsInput;
            }
            if (def->Op == NodeOp::Literal)
            {
                return false;
            }
            return IsWildcardSpec(*def, pin);
        }
    }

    bool CanConnect(const Graph& graph, uint32_t outputPin, uint32_t inputPin, std::string& outReason)
    {
        const Pin* from = nullptr;
        const Pin* to = nullptr;
        const Node* fromNode = graph.FindPinOwner(outputPin, &from);
        const Node* toNode = graph.FindPinOwner(inputPin, &to);
        if (!fromNode || !toNode)
        {
            outReason = "ピンが見つかりません";
            return false;
        }
        if (from->IsInput || !to->IsInput)
        {
            outReason = "出力ピンと入力ピンをつないでください";
            return false;
        }
        if (fromNode->Id == toNode->Id)
        {
            outReason = "同じノードの中ではつなげません";
            return false;
        }
        PinType fromType = from->Type;
        PinType toType = to->Type;
        // ワイルドカード：まだ型が決まっていない（ほかにつながっていない）なら、相手の型に合わせられる
        const auto adapts = [&graph](const Node& node, const Pin& pin, PinType other) {
            if (other == PinType::Wildcard || other == PinType::WildcardArray || !IsWildcardPin(node, pin))
            {
                return false;
            }
            const NodeDefinition& def = *FindDefinition(node.Key);
            const PinType resolved = WildcardFor(def, pin, other);
            return resolved != PinType::Wildcard && IsWildcardAllowed(def, resolved) &&
                   !HasOtherWildcardLinks(graph, node, def, pin.Id);
        };
        // 両方とも合わせられるときは、線の流れに沿って出力の型を優先する
        if (adapts(*toNode, *to, fromType))
        {
            toType = fromType;
        }
        else if (adapts(*fromNode, *from, toType))
        {
            fromType = toType;
        }
        if ((fromType == PinType::Exec) != (toType == PinType::Exec) && fromType != PinType::Wildcard &&
            toType != PinType::Wildcard)
        {
            outReason = "実行ピンとデータピンはつなげません";
            return false;
        }
        if (!CanConvert(fromType, toType))
        {
            outReason = std::string(PinTypeDisplayName(fromType)) + " は " + PinTypeDisplayName(toType) +
                        " と互換性がありません";
            return false;
        }
        if (fromType != toType && fromType != PinType::Wildcard && toType != PinType::Wildcard)
        {
            outReason = std::string(PinTypeDisplayName(fromType)) + " を " + PinTypeDisplayName(toType) + " に変換します";
        }
        else
        {
            outReason.clear();
        }
        return true;
    }

    bool Connect(Asset& asset, Graph& graph, uint32_t outputPin, uint32_t inputPin, std::string& outReason)
    {
        if (!CanConnect(graph, outputPin, inputPin, outReason))
        {
            return false;
        }
        // ワイルドカードの型を決める
        for (int pass = 1; pass >= 0; --pass) // 入力側を先に。揃えば出力側はそのまま
        {
            Pin* from = nullptr;
            Pin* to = nullptr;
            Node* fromNode = graph.FindPinOwner(outputPin, &from);
            Node* toNode = graph.FindPinOwner(inputPin, &to);
            if (!fromNode || !toNode)
            {
                return false;
            }
            Node* wildNode = pass == 0 ? fromNode : toNode;
            Pin* wildPin = pass == 0 ? from : to;
            const PinType otherType = pass == 0 ? to->Type : from->Type;
            const NodeDefinition* def = FindDefinition(wildNode->Key);
            if (!def || !IsWildcardPin(*wildNode, *wildPin) || otherType == PinType::Wildcard ||
                otherType == PinType::WildcardArray || wildPin->Type == otherType ||
                HasOtherWildcardLinks(graph, *wildNode, *def, wildPin->Id))
            {
                continue;
            }
            const PinType resolved = WildcardFor(*def, *wildPin, otherType);
            if (resolved == PinType::Wildcard || !IsWildcardAllowed(*def, resolved))
            {
                continue;
            }
            // UE と同じく、最初につないだ相手の型になる
            wildNode->ValueType = resolved;
            ReconstructNode(asset, graph, *wildNode);
        }
        Pin* from = nullptr;
        Pin* to = nullptr;
        graph.FindPinOwner(outputPin, &from);
        graph.FindPinOwner(inputPin, &to);
        if (!from || !to || !CanConvert(from->Type, to->Type))
        {
            outReason = "型が合いません";
            return false;
        }
        // データ入力・実行出力は 1 本だけ
        graph.Links.erase(std::remove_if(graph.Links.begin(), graph.Links.end(),
                                         [&](const Link& link) {
                                             if (to->Type != PinType::Exec && link.To == inputPin)
                                             {
                                                 return true;
                                             }
                                             return from->Type == PinType::Exec && link.From == outputPin;
                                         }),
                          graph.Links.end());
        graph.Links.push_back({asset.AllocateId(), outputPin, inputPin});
        return true;
    }

    std::string CollapseToFunction(Asset& asset, std::string graphName, const std::vector<uint32_t>& nodeIds,
                                   const std::string& name, std::string& outReason)
    {
        const Graph* original = asset.FindGraph(graphName);
        if (!original)
        {
            outReason = "グラフが見つかりません";
            return {};
        }
        std::vector<Node> moved;
        for (const auto& node : original->Nodes)
        {
            if (std::find(nodeIds.begin(), nodeIds.end(), node.Id) == nodeIds.end())
            {
                continue;
            }
            const NodeDefinition* def = FindDefinition(node.Key);
            if (!def || def->EventGraphOnly || def->Style == NodeStyle::Event || def->Op == NodeOp::FunctionEntry ||
                def->Op == NodeOp::FunctionResult)
            {
                outReason = "「" + NodeTitle(asset, node) + "」は関数の中へ移せません（イベントや時間を待つノードは対象外です）";
                return {};
            }
            moved.push_back(node);
        }
        const bool hasContent = std::any_of(moved.begin(), moved.end(), [](const Node& node) {
            return !node.Inputs.empty() || !node.Outputs.empty(); // コメントだけではない
        });
        if (!hasContent)
        {
            outReason = "関数にまとめるノードを選んでください";
            return {};
        }

        const auto owns = [&moved](uint32_t pinId, const Pin** outPin) {
            for (const auto& node : moved)
            {
                for (const auto* pins : {&node.Inputs, &node.Outputs})
                {
                    for (const auto& pin : *pins)
                    {
                        if (pin.Id == pinId)
                        {
                            *outPin = &pin;
                            return true;
                        }
                    }
                }
            }
            return false;
        };

        // 境界をまたぐ線を、実行の入口と出口、引数、戻り値に分ける
        struct Argument
        {
            uint32_t Source = 0; // 外側の出力ピン
            std::string Name;
            PinType Type = PinType::Float;
            std::vector<uint32_t> Targets;
        };
        std::vector<Link> inner;
        std::vector<uint32_t> callers;  // 外側の実行出力
        std::vector<uint32_t> exits;    // 内側の実行出力
        uint32_t entryPin = 0, nextPin = 0, resultPin = 0;
        PinType resultType = PinType::Float;
        std::vector<uint32_t> readers;  // 戻り値を使う外側の入力
        std::vector<Argument> arguments;
        for (const auto& link : original->Links)
        {
            const Pin* from = nullptr;
            const Pin* to = nullptr;
            const bool fromInside = owns(link.From, &from);
            const bool toInside = owns(link.To, &to);
            if (fromInside && toInside)
            {
                inner.push_back(link);
            }
            else if (toInside && to->Type == PinType::Exec)
            {
                if (entryPin != 0 && entryPin != link.To)
                {
                    outReason = "外から実行する入口が2つ以上あります。1つになるように選んでください";
                    return {};
                }
                entryPin = link.To;
                callers.push_back(link.From);
            }
            else if (fromInside && from->Type == PinType::Exec)
            {
                if (nextPin != 0 && nextPin != link.To)
                {
                    outReason = "外へ続く実行の出口が2つ以上あります。1つになるように選んでください";
                    return {};
                }
                nextPin = link.To;
                exits.push_back(link.From);
            }
            else if (toInside)
            {
                auto found = std::find_if(arguments.begin(), arguments.end(),
                                          [&](const Argument& a) { return a.Source == link.From; });
                if (found == arguments.end())
                {
                    Argument argument;
                    argument.Source = link.From;
                    const Pin* source = nullptr;
                    const Node* sourceNode = original->FindPinOwner(link.From, &source);
                    argument.Type = source ? source->Type : to->Type;
                    argument.Name = sourceNode && sourceNode->Key == "Variable.Get" ? sourceNode->Name : to->Name;
                    std::erase_if(argument.Name,
                                  [](unsigned char c) { return !(c < 128 && (std::isalnum(c) || c == '_')); });
                    if (argument.Name.empty() || std::isdigit(static_cast<unsigned char>(argument.Name[0])))
                    {
                        argument.Name = "Value" + argument.Name;
                    }
                    const std::string base = argument.Name;
                    for (int number = 2; std::any_of(arguments.begin(), arguments.end(),
                                                     [&](const Argument& a) { return a.Name == argument.Name; });
                         ++number)
                    {
                        argument.Name = base + std::to_string(number);
                    }
                    arguments.push_back(std::move(argument));
                    found = arguments.end() - 1;
                }
                found->Targets.push_back(link.To);
            }
            else if (fromInside)
            {
                if (resultPin != 0 && resultPin != link.From)
                {
                    outReason = "外で使われる値が2つ以上あります。関数が返せる値は1つなので、選び直すか変数に入れてください";
                    return {};
                }
                resultPin = link.From;
                resultType = from->Type;
                readers.push_back(link.To);
            }
        }
        const bool impure = std::any_of(moved.begin(), moved.end(), [](const Node& node) {
            return FindDefinition(node.Key)->Op != NodeOp::Comment && !IsPureNode(node);
        });
        if (impure && entryPin == 0)
        {
            outReason = "実行ピンのあるノードが、外のどこからも実行されていません";
            return {};
        }
        if (impure && resultPin != 0 && exits.empty())
        {
            // 値を返す場所を決めるため、つながっていない then を探す
            for (const auto& node : moved)
            {
                for (const auto& pin : node.Outputs)
                {
                    const bool used = std::any_of(inner.begin(), inner.end(),
                                                  [&](const Link& link) { return link.From == pin.Id; });
                    if (pin.Type == PinType::Exec && pin.Name == "then" && !used)
                    {
                        exits.push_back(pin.Id);
                    }
                }
            }
        }

        float minX = moved[0].X, minY = moved[0].Y, maxX = moved[0].X, centerX = 0, centerY = 0;
        for (const auto& node : moved)
        {
            minX = (std::min)(minX, node.X);
            minY = (std::min)(minY, node.Y);
            maxX = (std::max)(maxX, node.X);
            centerX += node.X / static_cast<float>(moved.size());
            centerY += node.Y / static_cast<float>(moved.size());
        }

        const int index = AddFunctionGraph(asset, name); // これ以降 original は無効
        Graph& function = asset.Graphs[static_cast<size_t>(index)];
        const std::string functionName = function.Name;
        function.Pure = !impure;
        function.HasOutput = resultPin != 0;
        function.OutputType = resultType;
        for (const auto& argument : arguments)
        {
            function.Inputs.push_back({argument.Name, argument.Type});
        }
        const uint32_t entryId = function.Nodes[0].Id;
        const uint32_t returnId = function.Nodes[1].Id;
        for (auto& node : moved)
        {
            node.X -= minX - 320.0f;
            node.Y -= minY;
            function.Nodes.push_back(std::move(node));
        }
        function.Links = std::move(inner);
        function.FindNode(returnId)->X = maxX - minX + 700.0f;
        ReconstructNode(asset, function, *function.FindNode(entryId));
        ReconstructNode(asset, function, *function.FindNode(returnId));
        const auto pinOf = [](const Node& node, const std::string& pinName, bool input) -> uint32_t {
            for (const auto& pin : input ? node.Inputs : node.Outputs)
            {
                if (pin.Name == pinName)
                {
                    return pin.Id;
                }
            }
            return 0;
        };
        // 型はすでに確かめてあるので、Wildcard の解決をやり直さずに直接つなぐ
        const auto connect = [&asset](Graph& graph, uint32_t from, uint32_t to) {
            if (from != 0 && to != 0)
            {
                graph.Links.push_back({asset.AllocateId(), from, to});
            }
        };
        const uint32_t entryOut = pinOf(*function.FindNode(entryId), "then", false);
        const uint32_t returnIn = pinOf(*function.FindNode(returnId), "exec", true);
        connect(function, entryOut, impure ? entryPin : returnIn);
        for (const uint32_t exit : exits)
        {
            connect(function, exit, returnIn);
        }
        for (const auto& argument : arguments)
        {
            for (const uint32_t target : argument.Targets)
            {
                connect(function, pinOf(*function.FindNode(entryId), argument.Name, false), target);
            }
        }
        if (resultPin != 0)
        {
            connect(function, resultPin, pinOf(*function.FindNode(returnId), "ReturnValue", true));
        }

        Graph& source = *asset.FindGraph(graphName);
        for (const uint32_t id : nodeIds)
        {
            source.RemoveNode(id);
        }
        const uint32_t callId = AddNode(asset, source, "Function.Call", centerX, centerY, functionName).Id;
        const Node& call = *source.FindNode(callId);
        for (const uint32_t caller : callers)
        {
            connect(source, caller, pinOf(call, "exec", true));
        }
        if (nextPin != 0)
        {
            connect(source, pinOf(call, "then", false), nextPin);
        }
        for (const auto& argument : arguments)
        {
            connect(source, argument.Source, pinOf(call, argument.Name, true));
        }
        for (const uint32_t reader : readers)
        {
            connect(source, pinOf(call, "ReturnValue", false), reader);
        }
        outReason.clear();
        return functionName;
    }

    // ======================================================================== JSON（保存形式）
    namespace
    {
        struct Json
        {
            enum class Kind : uint8_t
            {
                Null,
                Bool,
                Number,
                String,
                Array,
                Object,
            };
            Kind Type = Kind::Null;
            bool BoolValue = false;
            double Number = 0.0;
            std::string Text;
            std::vector<Json> Items;
            std::vector<std::pair<std::string, Json>> Members;

            const Json* Get(const std::string& key) const
            {
                for (const auto& member : Members)
                {
                    if (member.first == key)
                    {
                        return &member.second;
                    }
                }
                return nullptr;
            }
            std::string GetString(const std::string& key, const std::string& fallback = {}) const
            {
                const Json* value = Get(key);
                return value && value->Type == Kind::String ? value->Text : fallback;
            }
            double GetNumber(const std::string& key, double fallback = 0.0) const
            {
                const Json* value = Get(key);
                return value && value->Type == Kind::Number ? value->Number : fallback;
            }
            bool GetBool(const std::string& key, bool fallback = false) const
            {
                const Json* value = Get(key);
                return value && value->Type == Kind::Bool ? value->BoolValue : fallback;
            }
            const std::vector<Json>& GetArray(const std::string& key) const
            {
                static const std::vector<Json> empty;
                const Json* value = Get(key);
                return value && value->Type == Kind::Array ? value->Items : empty;
            }
        };

        class JsonParser
        {
          public:
            explicit JsonParser(const std::string& text) : m_Text(text) {}

            bool Parse(Json& out, std::string& error)
            {
                SkipSpace();
                if (!ParseValue(out))
                {
                    error = "JSON の読み込みに失敗しました（" + std::to_string(m_Position) + " 文字目付近）";
                    return false;
                }
                return true;
            }

          private:
            const std::string& m_Text;
            size_t m_Position = 0;

            void SkipSpace()
            {
                while (m_Position < m_Text.size() && std::isspace(static_cast<unsigned char>(m_Text[m_Position])))
                {
                    ++m_Position;
                }
            }

            bool Consume(char c)
            {
                SkipSpace();
                if (m_Position < m_Text.size() && m_Text[m_Position] == c)
                {
                    ++m_Position;
                    return true;
                }
                return false;
            }

            bool ParseString(std::string& out)
            {
                if (!Consume('"'))
                {
                    return false;
                }
                out.clear();
                while (m_Position < m_Text.size())
                {
                    const char c = m_Text[m_Position++];
                    if (c == '"')
                    {
                        return true;
                    }
                    if (c != '\\')
                    {
                        out += c;
                        continue;
                    }
                    if (m_Position >= m_Text.size())
                    {
                        return false;
                    }
                    const char escaped = m_Text[m_Position++];
                    switch (escaped)
                    {
                        case 'n':
                            out += '\n';
                            break;
                        case 't':
                            out += '\t';
                            break;
                        case 'r':
                            out += '\r';
                            break;
                        case 'u':
                        {
                            if (m_Position + 4 > m_Text.size())
                            {
                                return false;
                            }
                            const unsigned code = static_cast<unsigned>(std::strtoul(m_Text.substr(m_Position, 4).c_str(), nullptr, 16));
                            m_Position += 4;
                            if (code < 0x80)
                            {
                                out += static_cast<char>(code);
                            }
                            else if (code < 0x800)
                            {
                                out += static_cast<char>(0xC0 | (code >> 6));
                                out += static_cast<char>(0x80 | (code & 0x3F));
                            }
                            else
                            {
                                out += static_cast<char>(0xE0 | (code >> 12));
                                out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                                out += static_cast<char>(0x80 | (code & 0x3F));
                            }
                            break;
                        }
                        default:
                            out += escaped;
                            break;
                    }
                }
                return false;
            }

            bool ParseValue(Json& out)
            {
                SkipSpace();
                if (m_Position >= m_Text.size())
                {
                    return false;
                }
                const char c = m_Text[m_Position];
                if (c == '{')
                {
                    ++m_Position;
                    out.Type = Json::Kind::Object;
                    if (Consume('}'))
                    {
                        return true;
                    }
                    do
                    {
                        std::string key;
                        if (!ParseString(key) || !Consume(':'))
                        {
                            return false;
                        }
                        Json value;
                        if (!ParseValue(value))
                        {
                            return false;
                        }
                        out.Members.emplace_back(std::move(key), std::move(value));
                    } while (Consume(','));
                    return Consume('}');
                }
                if (c == '[')
                {
                    ++m_Position;
                    out.Type = Json::Kind::Array;
                    if (Consume(']'))
                    {
                        return true;
                    }
                    do
                    {
                        Json value;
                        if (!ParseValue(value))
                        {
                            return false;
                        }
                        out.Items.push_back(std::move(value));
                    } while (Consume(','));
                    return Consume(']');
                }
                if (c == '"')
                {
                    out.Type = Json::Kind::String;
                    return ParseString(out.Text);
                }
                if (m_Text.compare(m_Position, 4, "true") == 0)
                {
                    m_Position += 4;
                    out.Type = Json::Kind::Bool;
                    out.BoolValue = true;
                    return true;
                }
                if (m_Text.compare(m_Position, 5, "false") == 0)
                {
                    m_Position += 5;
                    out.Type = Json::Kind::Bool;
                    return true;
                }
                if (m_Text.compare(m_Position, 4, "null") == 0)
                {
                    m_Position += 4;
                    return true;
                }
                char* end = nullptr;
                out.Number = std::strtod(m_Text.c_str() + m_Position, &end);
                if (end == m_Text.c_str() + m_Position)
                {
                    return false;
                }
                out.Type = Json::Kind::Number;
                m_Position = static_cast<size_t>(end - m_Text.c_str());
                return true;
            }
        };

        std::string Quote(const std::string& text)
        {
            std::string out = "\"";
            for (const char c : text)
            {
                switch (c)
                {
                    case '"':
                        out += "\\\"";
                        break;
                    case '\\':
                        out += "\\\\";
                        break;
                    case '\n':
                        out += "\\n";
                        break;
                    case '\r':
                        out += "\\r";
                        break;
                    case '\t':
                        out += "\\t";
                        break;
                    default:
                        out += c;
                        break;
                }
            }
            return out + "\"";
        }

        std::string Number(double value)
        {
            if (!std::isfinite(value))
            {
                return "0";
            }
            char buffer[64];
            snprintf(buffer, sizeof(buffer), "%.9g", value);
            return buffer;
        }

        void WritePins(std::ostringstream& out, const std::vector<Pin>& pins)
        {
            out << "[";
            for (size_t i = 0; i < pins.size(); ++i)
            {
                const auto& pin = pins[i];
                out << (i ? ", " : "") << "{\"id\": " << pin.Id << ", \"name\": " << Quote(pin.Name)
                    << ", \"type\": " << Quote(PinTypeCodeName(pin.Type));
                if (pin.IsInput && !pin.Default.empty())
                {
                    out << ", \"default\": " << Quote(pin.Default);
                }
                out << "}";
            }
            out << "]";
        }

        void WriteNode(std::ostringstream& out, const Node& node, const char* indent)
        {
            out << indent << "{\"id\": " << node.Id << ", \"key\": " << Quote(node.Key) << ", \"x\": " << Number(node.X)
                << ", \"y\": " << Number(node.Y);
            if (!node.Name.empty())
            {
                out << ", \"name\": " << Quote(node.Name);
            }
            if (node.ValueType != PinType::Wildcard)
            {
                out << ", \"valueType\": " << Quote(PinTypeCodeName(node.ValueType));
            }
            if (node.Count != 0)
            {
                out << ", \"count\": " << node.Count;
            }
            if (!node.Cases.empty())
            {
                out << ", \"cases\": [";
                for (size_t i = 0; i < node.Cases.size(); ++i)
                {
                    out << (i ? ", " : "") << Quote(node.Cases[i]);
                }
                out << "]";
            }
            if (!node.Comment.empty())
            {
                out << ", \"comment\": " << Quote(node.Comment);
            }
            if (node.Width > 0.0f || node.Height > 0.0f)
            {
                out << ", \"width\": " << Number(node.Width) << ", \"height\": " << Number(node.Height)
                    << ", \"color\": " << node.Color;
            }
            out << ",\n" << indent << "  \"inputs\": ";
            WritePins(out, node.Inputs);
            out << ",\n" << indent << "  \"outputs\": ";
            WritePins(out, node.Outputs);
            out << "}";
        }

        void WriteLinks(std::ostringstream& out, const std::vector<Link>& links, const char* indent)
        {
            for (size_t i = 0; i < links.size(); ++i)
            {
                out << (i ? ",\n" : "") << indent << "{\"id\": " << links[i].Id << ", \"from\": " << links[i].From
                    << ", \"to\": " << links[i].To << "}";
            }
        }

        PinType ReadType(const Json& json, const std::string& key, PinType fallback)
        {
            PinType type = fallback;
            const std::string name = json.GetString(key);
            if (!name.empty() && !TryParsePinType(name, type))
            {
                type = fallback;
            }
            return type;
        }

        std::vector<Pin> ReadPins(const std::vector<Json>& items, bool isInput)
        {
            std::vector<Pin> pins;
            for (const auto& item : items)
            {
                Pin pin;
                pin.Id = static_cast<uint32_t>(item.GetNumber("id"));
                pin.Name = item.GetString("name");
                pin.Type = ReadType(item, "type", PinType::Float);
                pin.IsInput = isInput;
                pin.Default = item.GetString("default");
                pin.Label = pin.Name;
                pins.push_back(std::move(pin));
            }
            return pins;
        }

        Node ReadNode(const Json& item)
        {
            Node node;
            node.Id = static_cast<uint32_t>(item.GetNumber("id"));
            node.Key = item.GetString("key");
            node.X = static_cast<float>(item.GetNumber("x"));
            node.Y = static_cast<float>(item.GetNumber("y"));
            node.Name = item.GetString("name");
            node.ValueType = ReadType(item, "valueType", PinType::Wildcard);
            node.Count = static_cast<int>(item.GetNumber("count"));
            for (const auto& value : item.GetArray("cases"))
            {
                node.Cases.push_back(value.Text);
            }
            node.Comment = item.GetString("comment");
            node.Width = static_cast<float>(item.GetNumber("width"));
            node.Height = static_cast<float>(item.GetNumber("height"));
            node.Color = static_cast<uint32_t>(item.GetNumber("color", 4294967295.0));
            node.Inputs = ReadPins(item.GetArray("inputs"), true);
            node.Outputs = ReadPins(item.GetArray("outputs"), false);
            return node;
        }

        // 読み込んだ ID の最大値（次に振る ID を決める）
        uint32_t MaxId(const Graph& graph)
        {
            uint32_t maximum = 0;
            for (const auto& node : graph.Nodes)
            {
                maximum = (std::max)(maximum, node.Id);
                for (const auto* pins : {&node.Inputs, &node.Outputs})
                {
                    for (const auto& pin : *pins)
                    {
                        maximum = (std::max)(maximum, pin.Id);
                    }
                }
            }
            for (const auto& link : graph.Links)
            {
                maximum = (std::max)(maximum, link.Id);
            }
            return maximum;
        }
    }

    std::string Serialize(const Asset& asset)
    {
        std::ostringstream out;
        out << "{\n  \"format\": \"una-blueprint\",\n  \"version\": 1,\n  \"nextId\": " << asset.NextId << ",\n";
        out << "  \"description\": " << Quote(asset.Description) << ",\n";
        out << "  \"variables\": [";
        for (size_t i = 0; i < asset.Variables.size(); ++i)
        {
            const auto& variable = asset.Variables[i];
            out << (i ? ",\n" : "\n") << "    {\"name\": " << Quote(variable.Name)
                << ", \"type\": " << Quote(PinTypeCodeName(variable.Type)) << ", \"default\": " << Quote(variable.Default)
                << ", \"editable\": " << (variable.Editable ? "true" : "false");
            if (variable.HasRange)
            {
                out << ", \"min\": " << Number(variable.Min) << ", \"max\": " << Number(variable.Max);
            }
            if (variable.IsColor)
            {
                out << ", \"color\": true";
            }
            if (!variable.Tooltip.empty())
            {
                out << ", \"tooltip\": " << Quote(variable.Tooltip);
            }
            if (!variable.Category.empty())
            {
                out << ", \"category\": " << Quote(variable.Category);
            }
            out << "}";
        }
        out << (asset.Variables.empty() ? "" : "\n  ") << "],\n";
        out << "  \"graphs\": [";
        for (size_t g = 0; g < asset.Graphs.size(); ++g)
        {
            const auto& graph = asset.Graphs[g];
            out << (g ? "," : "") << "\n    {\"name\": " << Quote(graph.Name)
                << ", \"kind\": " << Quote(graph.Kind == GraphKind::Event ? "event" : "function");
            if (graph.Kind == GraphKind::Function)
            {
                out << ", \"pure\": " << (graph.Pure ? "true" : "false") << ", \"description\": " << Quote(graph.Description)
                    << ", \"output\": " << Quote(graph.HasOutput ? PinTypeCodeName(graph.OutputType) : "") << ", \"inputs\": [";
                for (size_t i = 0; i < graph.Inputs.size(); ++i)
                {
                    out << (i ? ", " : "") << "{\"name\": " << Quote(graph.Inputs[i].Name)
                        << ", \"type\": " << Quote(PinTypeCodeName(graph.Inputs[i].Type)) << "}";
                }
                out << "]";
            }
            out << ",\n     \"nodes\": [\n";
            for (size_t n = 0; n < graph.Nodes.size(); ++n)
            {
                if (n)
                {
                    out << ",\n";
                }
                WriteNode(out, graph.Nodes[n], "      ");
            }
            out << "\n     ],\n     \"links\": [\n";
            WriteLinks(out, graph.Links, "      ");
            out << "\n     ]}";
        }
        out << "\n  ]\n}\n";
        return out.str();
    }

    bool Deserialize(const std::string& text, Asset& outAsset, std::string& outError)
    {
        Json root;
        if (!JsonParser(text).Parse(root, outError))
        {
            return false;
        }
        if (root.Type != Json::Kind::Object || root.GetString("format") != "una-blueprint")
        {
            outError = "UNA ブループリントのファイルではありません";
            return false;
        }
        Asset asset;
        asset.Description = root.GetString("description");
        asset.NextId = static_cast<uint32_t>(root.GetNumber("nextId", 1.0));
        for (const auto& item : root.GetArray("variables"))
        {
            Variable variable;
            variable.Name = item.GetString("name");
            variable.Type = ReadType(item, "type", PinType::Float);
            variable.Default = item.GetString("default");
            variable.Editable = item.GetBool("editable");
            variable.HasRange = item.Get("min") != nullptr;
            variable.Min = static_cast<float>(item.GetNumber("min", 0.0));
            variable.Max = static_cast<float>(item.GetNumber("max", 1.0));
            variable.IsColor = item.GetBool("color");
            variable.Tooltip = item.GetString("tooltip");
            variable.Category = item.GetString("category");
            asset.Variables.push_back(std::move(variable));
        }
        uint32_t maximum = 0;
        for (const auto& item : root.GetArray("graphs"))
        {
            Graph graph;
            graph.Name = item.GetString("name");
            graph.Kind = item.GetString("kind") == "function" ? GraphKind::Function : GraphKind::Event;
            graph.Pure = item.GetBool("pure");
            graph.Description = item.GetString("description");
            const std::string output = item.GetString("output");
            graph.HasOutput = !output.empty() && TryParsePinType(output, graph.OutputType);
            for (const auto& parameter : item.GetArray("inputs"))
            {
                graph.Inputs.push_back({parameter.GetString("name"), ReadType(parameter, "type", PinType::Float)});
            }
            for (const auto& node : item.GetArray("nodes"))
            {
                graph.Nodes.push_back(ReadNode(node));
            }
            for (const auto& link : item.GetArray("links"))
            {
                graph.Links.push_back({static_cast<uint32_t>(link.GetNumber("id")),
                                       static_cast<uint32_t>(link.GetNumber("from")),
                                       static_cast<uint32_t>(link.GetNumber("to"))});
            }
            maximum = (std::max)(maximum, MaxId(graph));
            asset.Graphs.push_back(std::move(graph));
        }
        if (asset.Graphs.empty() || asset.Graphs[0].Kind != GraphKind::Event)
        {
            Graph eventGraph;
            eventGraph.Name = "EventGraph";
            asset.Graphs.insert(asset.Graphs.begin(), std::move(eventGraph));
        }
        asset.NextId = (std::max)(asset.NextId, maximum + 1);
        ReconstructAll(asset);
        outAsset = std::move(asset);
        return true;
    }

    bool LoadFromFile(const std::filesystem::path& path, Asset& outAsset, std::string& outError)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file.is_open())
        {
            outError = "UNA ブループリントを開けません: " + path.generic_string();
            return false;
        }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        std::string text = buffer.str();
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF)
        {
            text.erase(0, 3);
        }
        return Deserialize(text, outAsset, outError);
    }

    bool SaveToFile(const std::filesystem::path& path, const Asset& asset, std::string& outError)
    {
        outError.clear();
        std::error_code error;
        const auto target = std::filesystem::absolute(path, error);
        if (path.empty() || error || target.filename().empty())
        {
            outError = "UNA ブループリントの保存先が不正です";
            return false;
        }
        const auto directory = target.parent_path();
        std::filesystem::create_directories(directory, error);
        if (error)
        {
            outError = "UNA ブループリントの保存先フォルダを作成できません";
            return false;
        }
        const std::string contents = Serialize(asset);

        // Stage a complete save beside the target. Never truncate another writer's staging file.
        static std::atomic<uint64_t> nextTemporary{0};
        const auto prefix = L".unabp-save-" + std::to_wstring(GetCurrentProcessId()) + L"-";
        std::filesystem::path temporary;
        HANDLE file = INVALID_HANDLE_VALUE;
        for (unsigned attempt = 0; attempt < 16; ++attempt)
        {
            const auto serial = nextTemporary.fetch_add(1, std::memory_order_relaxed);
            temporary = directory / (prefix + std::to_wstring(serial) + L".tmp");
            file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS)
            {
                break;
            }
        }
        if (file == INVALID_HANDLE_VALUE)
        {
            outError = "UNA ブループリントの一時ファイルを作成できません";
            return false;
        }

        size_t offset = 0;
        constexpr size_t chunkBytes = 1u << 20;
        while (offset < contents.size())
        {
            const auto count = static_cast<DWORD>((std::min)(chunkBytes, contents.size() - offset));
            DWORD bytesWritten = 0;
            if (!WriteFile(file, contents.data() + offset, count, &bytesWritten, nullptr) || bytesWritten != count)
            {
                break;
            }
            offset += count;
        }
        const bool flushed = offset == contents.size() && FlushFileBuffers(file);
        const bool closed = CloseHandle(file);
        if (!flushed || !closed)
        {
            DeleteFileW(temporary.c_str());
            outError = "UNA ブループリントの書き込みに失敗しました。元のファイルは置き換えていません";
            return false;
        }
        // Only replace the destination atomically. A failed rename must never remove it.
        if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(temporary.c_str());
            outError = "UNA ブループリントを置き換えできません。保存先の種類、使用状況、書き込み権限を確認してください";
            return false;
        }
        return true;
    }

    std::string SerializeNodes(const Graph& graph, const std::vector<uint32_t>& nodeIds)
    {
        std::ostringstream out;
        out << "{\"unabpClipboard\": 1, \"nodes\": [\n";
        std::vector<uint32_t> pins;
        bool first = true;
        for (const auto& node : graph.Nodes)
        {
            if (std::find(nodeIds.begin(), nodeIds.end(), node.Id) == nodeIds.end())
            {
                continue;
            }
            if (!first)
            {
                out << ",\n";
            }
            first = false;
            WriteNode(out, node, "  ");
            for (const auto* list : {&node.Inputs, &node.Outputs})
            {
                for (const auto& pin : *list)
                {
                    pins.push_back(pin.Id);
                }
            }
        }
        out << "],\n\"links\": [\n";
        std::vector<Link> links;
        for (const auto& link : graph.Links)
        {
            if (std::find(pins.begin(), pins.end(), link.From) != pins.end() &&
                std::find(pins.begin(), pins.end(), link.To) != pins.end())
            {
                links.push_back(link);
            }
        }
        WriteLinks(out, links, "  ");
        out << "]}\n";
        return out.str();
    }

    bool IsClipboardText(const std::string& text)
    {
        return text.find("\"unabpClipboard\"") != std::string::npos;
    }

    std::vector<uint32_t> PasteNodes(Asset& asset, Graph& graph, const std::string& text, float offsetX, float offsetY)
    {
        std::vector<uint32_t> added;
        Json root;
        std::string error;
        if (!IsClipboardText(text) || !JsonParser(text).Parse(root, error))
        {
            return added;
        }
        std::unordered_map<uint32_t, uint32_t> remap;
        std::vector<Node> nodes;
        for (const auto& item : root.GetArray("nodes"))
        {
            Node node = ReadNode(item);
            const NodeDefinition* def = FindDefinition(node.Key);
            if (!def || def->Op == NodeOp::FunctionEntry)
            {
                continue; // 関数の入口は 1 つだけ
            }
            if (graph.Kind == GraphKind::Function && def->EventGraphOnly)
            {
                continue;
            }
            if (IsSingletonEvent(def->Op))
            {
                const bool exists = std::any_of(graph.Nodes.begin(), graph.Nodes.end(),
                                                [&](const Node& n) { return n.Key == node.Key; });
                if (exists)
                {
                    continue; // 同じイベントは 1 つだけ（UE と同じ）
                }
            }
            if (def->Op == NodeOp::CustomEvent)
            {
                node.Name = asset.MakeUniqueName(node.Name);
            }
            node.Id = remap[node.Id] = asset.AllocateId();
            for (auto* pins : {&node.Inputs, &node.Outputs})
            {
                for (auto& pin : *pins)
                {
                    const uint32_t newId = asset.AllocateId();
                    // 旧 Camera.Target の重複 ID は先頭の Camera ピンのリンクとして扱う。
                    remap.try_emplace(pin.Id, newId);
                    pin.Id = newId;
                }
            }
            node.X += offsetX;
            node.Y += offsetY;
            nodes.push_back(std::move(node));
        }
        for (auto& node : nodes)
        {
            added.push_back(node.Id);
            graph.Nodes.push_back(std::move(node));
        }
        for (const auto& item : root.GetArray("links"))
        {
            const auto from = remap.find(static_cast<uint32_t>(item.GetNumber("from")));
            const auto to = remap.find(static_cast<uint32_t>(item.GetNumber("to")));
            if (from != remap.end() && to != remap.end())
            {
                graph.Links.push_back({asset.AllocateId(), from->second, to->second});
            }
        }
        for (const uint32_t id : added)
        {
            if (Node* node = graph.FindNode(id))
            {
                ReconstructNode(asset, graph, *node);
            }
        }
        return added;
    }

    bool GeneratedSource::HasErrors() const
    {
        return std::any_of(Diagnostics.begin(), Diagnostics.end(), [](const GraphDiagnostic& d) { return !d.IsWarning; });
    }

    std::string ExecCounterName(uint32_t nodeId)
    {
        return "__bx" + std::to_string(nodeId);
    }

    std::string OutputVariableName(uint32_t nodeId, const std::string& pinName)
    {
        std::string safe;
        for (const char c : pinName)
        {
            safe += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
        }
        return "__bo" + std::to_string(nodeId) + "_" + safe;
    }

    bool IsBlueprintPath(const std::filesystem::path& path)
    {
        std::string extension = path.extension().string();
        for (char& c : extension)
        {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return extension == ".unabp";
    }
}

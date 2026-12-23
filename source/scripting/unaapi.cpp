#include "pch.h"
#include "unaapi.h"
#include <cctype>

namespace Una
{
    namespace
    {
        std::string ToLowerAscii(const std::string& input)
        {
            std::string lowered = input;
            for (size_t i = 0; i < lowered.size(); ++i)
            {
                lowered[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(lowered[i])));
            }
            return lowered;
        }
    }

    const char* GetValueTypeName(ValueType type)
    {
        switch (type)
        {
            case ValueType::Void:
                return "void";

            case ValueType::Bool:
                return "bool";

            case ValueType::Int:
                return "int";

            case ValueType::Float:
                return "float";

            case ValueType::Float2:
                return "float2";

            case ValueType::Float3:
                return "float3";

            case ValueType::Float4:
                return "float4";

            case ValueType::String:
                return "string";

            case ValueType::Entity:
                return "Entity";

            case ValueType::Transform:
                return "Transform";

            case ValueType::Physics:
                return "Physics";

            case ValueType::Light:
                return "Light";

            case ValueType::Material:
                return "Material";

            case ValueType::Camera:
                return "Camera";

            case ValueType::Move:
                return "Move";

            case ValueType::AnimationModel:
                return "AnimationModel";

            case ValueType::BoolArray:
                return "bool[]";

            case ValueType::IntArray:
                return "int[]";

            case ValueType::FloatArray:
                return "float[]";

            case ValueType::Float2Array:
                return "float2[]";

            case ValueType::Float3Array:
                return "float3[]";

            case ValueType::Float4Array:
                return "float4[]";

            case ValueType::StringArray:
                return "string[]";

            case ValueType::EntityArray:
                return "Entity[]";

            default:
                return "unknown";
        }
    }

    bool TryParseComponentType(const std::string& typeName, ValueType& outComponentType)
    {
        if (typeName == "Transform" || typeName == "TransformComponent")
        {
            outComponentType = ValueType::Transform;
            return true;
        }
        if (typeName == "Physics" || typeName == "PhysicsComponent")
        {
            outComponentType = ValueType::Physics;
            return true;
        }
        if (typeName == "Light" || typeName == "LightComponent")
        {
            outComponentType = ValueType::Light;
            return true;
        }
        if (typeName == "Material" || typeName == "MaterialComponent")
        {
            outComponentType = ValueType::Material;
            return true;
        }
        if (typeName == "Camera" || typeName == "CameraComponent")
        {
            outComponentType = ValueType::Camera;
            return true;
        }
        if (typeName == "Move" || typeName == "MoveComponent")
        {
            outComponentType = ValueType::Move;
            return true;
        }
        if (typeName == "AnimationModel" || typeName == "AnimationModelComponent")
        {
            outComponentType = ValueType::AnimationModel;
            return true;
        }
        return false;
    }

    bool TryParseValueType(const std::string& typeName, ValueType& outType)
    {
        if (typeName == "void")
        {
            outType = ValueType::Void;
            return true;
        }
        if (typeName == "bool")
        {
            outType = ValueType::Bool;
            return true;
        }
        if (typeName == "int" || typeName == "int32_t")
        {
            outType = ValueType::Int;
            return true;
        }
        if (typeName == "float")
        {
            outType = ValueType::Float;
            return true;
        }
        if (typeName == "float2" || typeName == "Vector2" || typeName == "XMFLOAT2")
        {
            outType = ValueType::Float2;
            return true;
        }
        if (typeName == "float3" || typeName == "Vector3" || typeName == "XMFLOAT3")
        {
            outType = ValueType::Float3;
            return true;
        }
        if (typeName == "float4" || typeName == "Vector4" || typeName == "XMFLOAT4")
        {
            outType = ValueType::Float4;
            return true;
        }
        if (typeName == "string")
        {
            outType = ValueType::String;
            return true;
        }
        if (typeName == "Entity")
        {
            outType = ValueType::Entity;
            return true;
        }
        if (typeName.ends_with("[]")) // Saved Blueprint types. Source code has separate bracket tokens.
        {
            ValueType element = ValueType::Void;
            if (TryParseValueType(typeName.substr(0, typeName.size() - 2), element) &&
                ArrayTypeOf(element) != ValueType::Void)
            {
                outType = ArrayTypeOf(element);
                return true;
            }
            return false;
        }
        return TryParseComponentType(typeName, outType);
    }

    const std::vector<StaticFunctionSignature>& ApiCatalog::GetStaticFunctions()
    {
        static const std::vector<StaticFunctionSignature> functions = {
            // Input::
            {BuiltinFunctionId::Input_IsKeyHeld_Name,
             "Input",
             "IsKeyHeld",
             ValueType::Bool,
             {ValueType::String},
             false,
             "bool Input::IsKeyHeld(string keyName)",
             "指定キーが押され続けている間 true を返します（例: \"W\", \"Space\"）"},
            {BuiltinFunctionId::Input_IsKeyHeld_Code,
             "Input",
             "IsKeyHeld",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsKeyHeld(int keyCode)",
             "仮想キーコード（Key::W など）が押され続けている間 true を返します"},
            {BuiltinFunctionId::Input_IsKeyPress_Name,
             "Input",
             "IsKeyPress",
             ValueType::Bool,
             {ValueType::String},
             false,
             "bool Input::IsKeyPress(string keyName)",
             "指定キーが押された瞬間だけ true を返します"},
            {BuiltinFunctionId::Input_IsKeyPress_Code,
             "Input",
             "IsKeyPress",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsKeyPress(int keyCode)",
             "仮想キーコードが押された瞬間だけ true を返します"},
            {BuiltinFunctionId::Input_GetAxis,
             "Input",
             "GetAxis",
             ValueType::Float,
             {ValueType::String, ValueType::String},
             false,
             "float Input::GetAxis(string negativeKey, string positiveKey)",
             "負方向キーと正方向キーから -1.0 〜 +1.0 の入力軸を返します"},
            {BuiltinFunctionId::Input_GetMoveInput,
             "Input",
             "GetMoveInput",
             ValueType::Float2,
             {},
             false,
             "float2 Input::GetMoveInput()",
             "WASD / 矢印キーの2次元移動入力ベクトル（正規化済み）を返します"},
            {BuiltinFunctionId::Input_GetMouseDelta,
             "Input",
             "GetMouseDelta",
             ValueType::Float2,
             {},
             false,
             "float2 Input::GetMouseDelta()",
             "今フレームのマウス移動量 (dx, dy) を返します"},

            // World::
            {BuiltinFunctionId::World_GetDeltaTime,
             "World",
             "GetDeltaTime",
             ValueType::Float,
             {},
             false,
             "float World::GetDeltaTime()",
             "前フレームからの経過時間（秒・平滑化済み）を返します"},
            {BuiltinFunctionId::World_GetRawDeltaTime,
             "World",
             "GetRawDeltaTime",
             ValueType::Float,
             {},
             false,
             "float World::GetRawDeltaTime()",
             "前フレームからの生デルタ時間（秒）を返します"},
            {BuiltinFunctionId::World_GetTime,
             "World",
             "GetTime",
             ValueType::Float,
             {},
             false,
             "float World::GetTime()",
             "再生開始からの累計経過時間（秒）を返します"},
            {BuiltinFunctionId::World_GetFrameRate,
             "World",
             "GetFrameRate",
             ValueType::Float,
             {},
             false,
             "float World::GetFrameRate()",
             "現在のフレームレート (FPS) を返します"},
            {BuiltinFunctionId::World_FindEntity,
             "World",
             "FindEntity",
             ValueType::Entity,
             {ValueType::String},
             false,
             "Entity World::FindEntity(string name)",
             "名前からシーン内のエンティティを検索します（見つからない場合は無効Entity）"},
            {BuiltinFunctionId::World_CreateEntity,
             "World",
             "CreateEntity",
             ValueType::Entity,
             {ValueType::String},
             false,
             "Entity World::CreateEntity(string name)",
             "Transform と Name を持つ新しいエンティティを実行時に生成します"},
            {BuiltinFunctionId::Camera_GetMainCamera,
             "Camera",
             "GetMainCamera",
             ValueType::Camera,
             {},
             false,
             "Camera Camera::GetMainCamera()",
             "現在のメインカメラを取得します。position などのプロパティを読み書きできます"},
            {BuiltinFunctionId::World_DestroyEntity,
             "World",
             "DestroyEntity",
             ValueType::Void,
             {ValueType::Entity},
             false,
             "void World::DestroyEntity(Entity target)",
             "指定エンティティをシーンから破棄します"},

            // Math::
            {BuiltinFunctionId::Math_Sin,
             "Math",
             "Sin",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Sin(float radians)",
             "正弦（サイン・ラジアン）を計算します"},
            {BuiltinFunctionId::Math_Cos,
             "Math",
             "Cos",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Cos(float radians)",
             "余弦（コサイン・ラジアン）を計算します"},
            {BuiltinFunctionId::Math_Tan,
             "Math",
             "Tan",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Tan(float radians)",
             "正接（タンジェント・ラジアン）を計算します"},
            {BuiltinFunctionId::Math_Asin,
             "Math",
             "Asin",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Asin(float value)",
             "逆正弦（アークサイン）を返します"},
            {BuiltinFunctionId::Math_Acos,
             "Math",
             "Acos",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Acos(float value)",
             "逆余弦（アークコサイン）を返します"},
            {BuiltinFunctionId::Math_Atan2,
             "Math",
             "Atan2",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Atan2(float y, float x)",
             "y と x から角度（ラジアン）を計算します"},
            {BuiltinFunctionId::Math_Sqrt,
             "Math",
             "Sqrt",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Sqrt(float value)",
             "平方根を計算します"},
            {BuiltinFunctionId::Math_Abs,
             "Math",
             "Abs",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Abs(float value)",
             "絶対値を返します"},
            {BuiltinFunctionId::Math_Min,
             "Math",
             "Min",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Min(float a, float b)",
             "2つの値の小さい方を返します"},
            {BuiltinFunctionId::Math_Max,
             "Math",
             "Max",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Max(float a, float b)",
             "2つの値の大きい方を返します"},
            {BuiltinFunctionId::Math_Clamp,
             "Math",
             "Clamp",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::Clamp(float value, float minVal, float maxVal)",
             "値を [minVal, maxVal] の範囲に制限します"},
            {BuiltinFunctionId::Math_Lerp,
             "Math",
             "Lerp",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::Lerp(float a, float b, float t)",
             "a と b の間を t で線形補間します"},
            {BuiltinFunctionId::Math_Lerp3,
             "Math",
             "Lerp",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3, ValueType::Float},
             false,
             "float3 Math::Lerp(float3 a, float3 b, float t)",
             "2つの float3 ベクトルを t で線形補間します"},
            {BuiltinFunctionId::Math_Lerp3,
             "Math",
             "Lerp3",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3, ValueType::Float},
             false,
             "float3 Math::Lerp3(float3 a, float3 b, float t)",
             "2つの float3 ベクトルを t で線形補間します"},
            {BuiltinFunctionId::Math_SmoothStep,
             "Math",
             "SmoothStep",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::SmoothStep(float edge0, float edge1, float x)",
             "エルミート補間による滑らかな 0..1 遷移を返します"},
            {BuiltinFunctionId::Math_Floor,
             "Math",
             "Floor",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Floor(float value)",
             "小数点以下を切り捨てます"},
            {BuiltinFunctionId::Math_Ceil,
             "Math",
             "Ceil",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Ceil(float value)",
             "小数点以下を切り上げます"},
            {BuiltinFunctionId::Math_Round,
             "Math",
             "Round",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Round(float value)",
             "最も近い整数に丸めます"},
            {BuiltinFunctionId::Math_Pow,
             "Math",
             "Pow",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Pow(float base, float exponent)",
             "べき乗を計算します"},
            {BuiltinFunctionId::Math_Fmod,
             "Math",
             "Fmod",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Fmod(float x, float y)",
             "浮動小数点の剰余を計算します"},
            {BuiltinFunctionId::Math_Dot,
             "Math",
             "Dot",
             ValueType::Float,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float Math::Dot(float3 a, float3 b)",
             "3次元ベクトルの内積を計算します"},
            {BuiltinFunctionId::Math_Cross,
             "Math",
             "Cross",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float3 Math::Cross(float3 a, float3 b)",
             "3次元ベクトルの外積を計算します"},
            {BuiltinFunctionId::Math_Length,
             "Math",
             "Length",
             ValueType::Float,
             {ValueType::Float3},
             false,
             "float Math::Length(float3 v)",
             "ベクトルの長さを返します"},
            {BuiltinFunctionId::Math_Distance,
             "Math",
             "Distance",
             ValueType::Float,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float Math::Distance(float3 a, float3 b)",
             "2点間の距離を返します"},
            {BuiltinFunctionId::Math_Normalize,
             "Math",
             "Normalize",
             ValueType::Float3,
             {ValueType::Float3},
             false,
             "float3 Math::Normalize(float3 v)",
             "単位ベクトル（長さ1）に正規化して返します"},

            // Debug::
            {BuiltinFunctionId::Debug_Log,
             "Debug",
             "Log",
             ValueType::Void,
             {},
             true,
             "void Debug::Log(any value)",
             "エディターの出力ログおよび UNA コンソールへメッセージを出力します"},
            {BuiltinFunctionId::Debug_Warning,
             "Debug",
             "Warning",
             ValueType::Void,
             {},
             true,
             "void Debug::Warning(any value)",
             "警告メッセージをログへ出力します"},
            {BuiltinFunctionId::Debug_Error,
             "Debug",
             "Error",
             ValueType::Void,
             {},
             true,
             "void Debug::Error(any value)",
             "エラーメッセージをログへ出力します"},

            // Input::（追加）
            {BuiltinFunctionId::Input_IsKeyRelease_Name,
             "Input",
             "IsKeyRelease",
             ValueType::Bool,
             {ValueType::String},
             false,
             "bool Input::IsKeyRelease(string keyName)",
             "指定キーが離された瞬間だけ true を返します（Unity の GetKeyUp）"},
            {BuiltinFunctionId::Input_IsKeyRelease_Code,
             "Input",
             "IsKeyRelease",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsKeyRelease(int keyCode)",
             "仮想キーコードが離された瞬間だけ true を返します"},
            {BuiltinFunctionId::Input_IsMouseButtonHeld,
             "Input",
             "IsMouseButtonHeld",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsMouseButtonHeld(int button)",
             "マウスボタン（0=左, 1=右, 2=中）が押され続けている間 true を返します"},
            {BuiltinFunctionId::Input_IsMouseButtonDown,
             "Input",
             "IsMouseButtonDown",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsMouseButtonDown(int button)",
             "マウスボタン（0=左, 1=右, 2=中）が押された瞬間だけ true を返します"},
            {BuiltinFunctionId::Input_IsMouseButtonUp,
             "Input",
             "IsMouseButtonUp",
             ValueType::Bool,
             {ValueType::Int},
             false,
             "bool Input::IsMouseButtonUp(int button)",
             "マウスボタン（0=左, 1=右, 2=中）が離された瞬間だけ true を返します"},

            // World::（追加）
            {BuiltinFunctionId::World_DestroyEntityDelayed,
             "World",
             "DestroyEntity",
             ValueType::Void,
             {ValueType::Entity, ValueType::Float},
             false,
             "void World::DestroyEntity(Entity target, float delaySeconds)",
             "指定秒数後にエンティティを破棄します（Unity の Destroy(obj, t)）"},

            // Time::
            {BuiltinFunctionId::Time_GetDeltaTime,
             "Time",
             "GetDeltaTime",
             ValueType::Float,
             {},
             false,
             "float Time::GetDeltaTime()",
             "前フレームからの経過秒数を返します（Unity の Time.deltaTime）"},
            {BuiltinFunctionId::Time_GetUnscaledDeltaTime,
             "Time",
             "GetUnscaledDeltaTime",
             ValueType::Float,
             {},
             false,
             "float Time::GetUnscaledDeltaTime()",
             "フレーム制限・平滑化を通さない実測の経過秒数を返します"},
            {BuiltinFunctionId::Time_GetTime,
             "Time",
             "GetTime",
             ValueType::Float,
             {},
             false,
             "float Time::GetTime()",
             "再生開始からの経過秒数を返します（一時停止中は進みません）"},
            {BuiltinFunctionId::Time_GetRealtimeSinceStartup,
             "Time",
             "GetRealtimeSinceStartup",
             ValueType::Float,
             {},
             false,
             "float Time::GetRealtimeSinceStartup()",
             "エンジン起動からの実時間（秒）を返します"},
            {BuiltinFunctionId::Time_GetFrameCount,
             "Time",
             "GetFrameCount",
             ValueType::Int,
             {},
             false,
             "int Time::GetFrameCount()",
             "再生開始からの更新フレーム数を返します"},

            // Math::（追加）
            {BuiltinFunctionId::Math_Sign,
             "Math",
             "Sign",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Sign(float x)",
             "x が 0 以上なら 1、負なら -1 を返します（Unity の Mathf.Sign）"},
            {BuiltinFunctionId::Math_InverseLerp,
             "Math",
             "InverseLerp",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::InverseLerp(float a, float b, float value)",
             "value が a〜b のどこにあるかを 0〜1 で返します"},
            {BuiltinFunctionId::Math_MoveTowards,
             "Math",
             "MoveTowards",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::MoveTowards(float current, float target, float maxDelta)",
             "current を target へ最大 maxDelta だけ近づけた値を返します"},
            {BuiltinFunctionId::Math_MoveTowards3,
             "Math",
             "MoveTowards3",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3, ValueType::Float},
             false,
             "float3 Math::MoveTowards3(float3 current, float3 target, float maxDistance)",
             "current を target へ最大 maxDistance だけ近づけた位置を返します（Vector3.MoveTowards）"},
            {BuiltinFunctionId::Math_Repeat,
             "Math",
             "Repeat",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::Repeat(float t, float length)",
             "t を 0〜length の範囲で繰り返します（負の値も正しく折り返す）"},
            {BuiltinFunctionId::Math_PingPong,
             "Math",
             "PingPong",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::PingPong(float t, float length)",
             "t に応じて 0〜length を往復する値を返します"},
            {BuiltinFunctionId::Math_Exp,
             "Math",
             "Exp",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Exp(float x)",
             "e の x 乗を返します"},
            {BuiltinFunctionId::Math_Log,
             "Math",
             "Log",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Log(float x)",
             "自然対数を返します（x <= 0 のときは 0）"},
            {BuiltinFunctionId::Math_Atan,
             "Math",
             "Atan",
             ValueType::Float,
             {ValueType::Float},
             false,
             "float Math::Atan(float x)",
             "逆正接（ラジアン）を返します"},
            {BuiltinFunctionId::Math_DeltaAngle,
             "Math",
             "DeltaAngle",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::DeltaAngle(float currentDeg, float targetDeg)",
             "2つの角度（度）の最短差分を -180〜180 で返します"},
            {BuiltinFunctionId::Math_LerpAngle,
             "Math",
             "LerpAngle",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::LerpAngle(float aDeg, float bDeg, float t)",
             "角度（度）を 360 度の折り返しを考慮して補間します"},
            {BuiltinFunctionId::Math_Reflect,
             "Math",
             "Reflect",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float3 Math::Reflect(float3 direction, float3 normal)",
             "法線 normal の面で反射したベクトルを返します"},
            {BuiltinFunctionId::Math_Angle,
             "Math",
             "Angle",
             ValueType::Float,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float Math::Angle(float3 from, float3 to)",
             "2つのベクトルのなす角（度、0〜180）を返します"},
            {BuiltinFunctionId::Math_ClampMagnitude,
             "Math",
             "ClampMagnitude",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float},
             false,
             "float3 Math::ClampMagnitude(float3 v, float maxLength)",
             "ベクトルの長さを maxLength 以下に抑えて返します"},
            {BuiltinFunctionId::Math_ProjectOnPlane,
             "Math",
             "ProjectOnPlane",
             ValueType::Float3,
             {ValueType::Float3, ValueType::Float3},
             false,
             "float3 Math::ProjectOnPlane(float3 v, float3 planeNormal)",
             "法線 planeNormal の平面へベクトルを投影します（斜面に沿った移動などに使用）"},

            // Random::
            {BuiltinFunctionId::Random_Value,
             "Random",
             "Value",
             ValueType::Float,
             {},
             false,
             "float Random::Value()",
             "0.0〜1.0 の一様乱数を返します"},
            {BuiltinFunctionId::Random_Range,
             "Random",
             "Range",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Random::Range(float min, float max)",
             "min〜max の一様乱数（float）を返します"},
            {BuiltinFunctionId::Random_RangeInt,
             "Random",
             "RangeInt",
             ValueType::Int,
             {ValueType::Int, ValueType::Int},
             false,
             "int Random::RangeInt(int min, int max)",
             "min 以上 max 未満の整数乱数を返します（Unity の Random.Range(int, int) と同じ）"},
            {BuiltinFunctionId::Random_InsideUnitSphere,
             "Random",
             "InsideUnitSphere",
             ValueType::Float3,
             {},
             false,
             "float3 Random::InsideUnitSphere()",
             "半径1の球の内部の一様なランダム位置を返します"},
            {BuiltinFunctionId::Random_OnUnitSphere,
             "Random",
             "OnUnitSphere",
             ValueType::Float3,
             {},
             false,
             "float3 Random::OnUnitSphere()",
             "ランダムな方向の単位ベクトルを返します"},
            {BuiltinFunctionId::Random_InsideUnitCircle,
             "Random",
             "InsideUnitCircle",
             ValueType::Float2,
             {},
             false,
             "float2 Random::InsideUnitCircle()",
             "半径1の円の内部の一様なランダム位置を返します"},
            {BuiltinFunctionId::Random_SetSeed,
             "Random",
             "SetSeed",
             ValueType::Void,
             {ValueType::Int},
             false,
             "void Random::SetSeed(int seed)",
             "乱数のシードを設定し、同じ乱数列を再現できるようにします"},

            // Physics::
            {BuiltinFunctionId::Physics_Raycast,
             "Physics",
             "Raycast",
             ValueType::Entity,
             {ValueType::Float3, ValueType::Float3, ValueType::Float},
             false,
             "Entity Physics::Raycast(float3 origin, float3 direction, float maxDistance)",
             "コライダーへレイを飛ばし、最初に当たった Entity を返します（なければ null。自身は除外）。"
             "当たり位置などは GetHitPoint / GetHitNormal / GetHitDistance で取得します"},
            {BuiltinFunctionId::Physics_RaycastMasked,
             "Physics",
             "Raycast",
             ValueType::Entity,
             {ValueType::Float3, ValueType::Float3, ValueType::Float, ValueType::Int},
             false,
             "Entity Physics::Raycast(float3 origin, float3 direction, float maxDistance, int layerMask)",
             "layerMask のビット（1 << レイヤー番号）に含まれるコライダーだけを対象にレイキャストします"},
            {BuiltinFunctionId::Physics_GetHitPoint,
             "Physics",
             "GetHitPoint",
             ValueType::Float3,
             {},
             false,
             "float3 Physics::GetHitPoint()",
             "直前の Raycast が当たったワールド座標を返します"},
            {BuiltinFunctionId::Physics_GetHitNormal,
             "Physics",
             "GetHitNormal",
             ValueType::Float3,
             {},
             false,
             "float3 Physics::GetHitNormal()",
             "直前の Raycast が当たった面の法線を返します"},
            {BuiltinFunctionId::Physics_GetHitDistance,
             "Physics",
             "GetHitDistance",
             ValueType::Float,
             {},
             false,
             "float Physics::GetHitDistance()",
             "直前の Raycast の始点から当たり位置までの距離を返します"},
            {BuiltinFunctionId::Physics_GetHitEntity,
             "Physics",
             "GetHitEntity",
             ValueType::Entity,
             {},
             false,
             "Entity Physics::GetHitEntity()",
             "直前の Raycast が当たった Entity を返します"},
            {BuiltinFunctionId::Physics_OverlapSphere,
             "Physics",
             "OverlapSphere",
             ValueType::Entity,
             {ValueType::Float3, ValueType::Float},
             false,
             "Entity Physics::OverlapSphere(float3 center, float radius)",
             "球と重なるコライダーのうち最も近い Entity を返します（なければ null。自身は除外）"},
            {BuiltinFunctionId::Physics_LayerMask,
             "Physics",
             "LayerMask",
             ValueType::Int,
             {ValueType::Int},
             false,
             "int Physics::LayerMask(int layer)",
             "レイヤー番号（0〜15）を Raycast 用のマスク値に変換します。複数レイヤーは足し算で組み合わせます"},
            {BuiltinFunctionId::Physics_GetGravity,
             "Physics",
             "GetGravity",
             ValueType::Float3,
             {},
             false,
             "float3 Physics::GetGravity()",
             "物理シミュレーションの重力加速度を返します"},
            {BuiltinFunctionId::Physics_SetGravity,
             "Physics",
             "SetGravity",
             ValueType::Void,
             {ValueType::Float3},
             false,
             "void Physics::SetGravity(float3 gravity)",
             "重力加速度を変更します（再生停止で元に戻ります）"},

            // Matter::
            {BuiltinFunctionId::Matter_Sample,
             "Matter",
             "Sample",
             ValueType::Float4,
             {ValueType::Entity},
             false,
             "float4 Matter::Sample(Entity target)",
             "直近の物質状態を (温度[K], 液相質量比[0–1], 熱流[W], 有効なら1) で返します。取得できない場合は全て0"},

            // Audio::
            {BuiltinFunctionId::Audio_PlayOneShot,
             "Audio",
             "PlayOneShot",
             ValueType::Bool,
             {ValueType::String},
             false,
             "bool Audio::PlayOneShot(string wavPath)",
             "WAV ファイルを効果音として1回再生します（例: \"Sounds/jump.wav\"、同時16音まで）"},
            {BuiltinFunctionId::Audio_PlayOneShotVolume,
             "Audio",
             "PlayOneShot",
             ValueType::Bool,
             {ValueType::String, ValueType::Float},
             false,
             "bool Audio::PlayOneShot(string wavPath, float volume)",
             "WAV ファイルを音量 volume（0〜1）で1回再生します"},
            {BuiltinFunctionId::Audio_PlayMusic,
             "Audio",
             "PlayMusic",
             ValueType::Bool,
             {ValueType::String, ValueType::Bool},
             false,
             "bool Audio::PlayMusic(string wavPath, bool loop)",
             "BGM を再生します（前の BGM は止まります）"},
            {BuiltinFunctionId::Audio_StopMusic,
             "Audio",
             "StopMusic",
             ValueType::Void,
             {},
             false,
             "void Audio::StopMusic()",
             "BGM を停止します"},
            {BuiltinFunctionId::Audio_SetMusicVolume,
             "Audio",
             "SetMusicVolume",
             ValueType::Void,
             {ValueType::Float},
             false,
             "void Audio::SetMusicVolume(float volume)",
             "BGM の音量（0〜1）を設定します"},
            {BuiltinFunctionId::Audio_StopAll,
             "Audio",
             "StopAll",
             ValueType::Void,
             {},
             false,
             "void Audio::StopAll()",
             "BGM と効果音をすべて停止します"},

            // String:: と Math:: の追加
            {BuiltinFunctionId::String_FromFloat,
             "String",
             "FromFloat",
             ValueType::String,
             {ValueType::Float, ValueType::Int},
             false,
             "string String::FromFloat(float value, int digits)",
             "小数点以下の桁数を指定して文字列にします（$\"{value:2}\" と同じ）"},
            {BuiltinFunctionId::Math_MinInt,
             "Math",
             "MinInt",
             ValueType::Int,
             {ValueType::Int, ValueType::Int},
             false,
             "int Math::MinInt(int a, int b)",
             "小さい方の整数を返します"},
            {BuiltinFunctionId::Math_MaxInt,
             "Math",
             "MaxInt",
             ValueType::Int,
             {ValueType::Int, ValueType::Int},
             false,
             "int Math::MaxInt(int a, int b)",
             "大きい方の整数を返します"},
            {BuiltinFunctionId::Math_ClampInt,
             "Math",
             "ClampInt",
             ValueType::Int,
             {ValueType::Int, ValueType::Int, ValueType::Int},
             false,
             "int Math::ClampInt(int value, int minVal, int maxVal)",
             "整数を minVal〜maxVal に収めます"},
            {BuiltinFunctionId::Math_AbsInt,
             "Math",
             "AbsInt",
             ValueType::Int,
             {ValueType::Int},
             false,
             "int Math::AbsInt(int value)",
             "整数の絶対値を返します"},
            {BuiltinFunctionId::Math_Damp,
             "Math",
             "Damp",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::Damp(float current, float target, float rate, float dt)",
             "フレームレートに左右されずに目標へ滑らかに近づけます（rate が大きいほど速い）"},
            {BuiltinFunctionId::Math_Remap,
             "Math",
             "Remap",
             ValueType::Float,
             {ValueType::Float, ValueType::Float, ValueType::Float, ValueType::Float, ValueType::Float},
             false,
             "float Math::Remap(float value, float fromMin, float fromMax, float toMin, float toMax)",
             "値の範囲を別の範囲へ移します（範囲外は端の値）"},
            {BuiltinFunctionId::Math_PerlinNoise,
             "Math",
             "PerlinNoise",
             ValueType::Float,
             {ValueType::Float, ValueType::Float},
             false,
             "float Math::PerlinNoise(float x, float y)",
             "滑らかに変わる 2D ノイズ（-1〜1）を返します"},
        };
        return functions;
    }

    const std::vector<StaticConstantSignature>& ApiCatalog::GetStaticConstants()
    {
        static const std::vector<StaticConstantSignature> constants = {
            {"Math", "PI", Value::MakeFloat(3.1415926535f), "const float Math::PI = 3.14159265", "円周率 π"},
            {"Math", "TAU", Value::MakeFloat(6.2831853071f), "const float Math::TAU = 6.28318530",
             "2π（1回転ラジアン）"},
            {"Math", "Deg2Rad", Value::MakeFloat(0.0174532925f), "const float Math::Deg2Rad",
             "度数法からラジアンへの変換係数"},
            {"Math", "Rad2Deg", Value::MakeFloat(57.295779513f), "const float Math::Rad2Deg",
             "ラジアンから度数法への変換係数"},
            {"Math", "Zero", Value::MakeFloat3(0.0f, 0.0f, 0.0f), "const float3 Math::Zero", "(0, 0, 0)"},
            {"Math", "One", Value::MakeFloat3(1.0f, 1.0f, 1.0f), "const float3 Math::One", "(1, 1, 1)"},
            {"Math", "Up", Value::MakeFloat3(0.0f, 1.0f, 0.0f), "const float3 Math::Up", "上方向 (0, 1, 0)"},
            {"Math", "Down", Value::MakeFloat3(0.0f, -1.0f, 0.0f), "const float3 Math::Down", "下方向 (0, -1, 0)"},
            {"Math", "Forward", Value::MakeFloat3(0.0f, 0.0f, 1.0f), "const float3 Math::Forward",
             "前方向 (0, 0, 1)"},
            {"Math", "Back", Value::MakeFloat3(0.0f, 0.0f, -1.0f), "const float3 Math::Back", "後方向 (0, 0, -1)"},
            {"Math", "Right", Value::MakeFloat3(1.0f, 0.0f, 0.0f), "const float3 Math::Right", "右方向 (1, 0, 0)"},
            {"Math", "Left", Value::MakeFloat3(-1.0f, 0.0f, 0.0f), "const float3 Math::Left", "左方向 (-1, 0, 0)"},
            {"Math", "Infinity", Value::MakeFloat(3.402823466e+38f), "const float Math::Infinity",
             "float の最大値（距離の初期値などに使用）"},

            {"Key", "W", Value::MakeInt('W'), "const int Key::W", "W キー"},
            {"Key", "A", Value::MakeInt('A'), "const int Key::A", "A キー"},
            {"Key", "S", Value::MakeInt('S'), "const int Key::S", "S キー"},
            {"Key", "D", Value::MakeInt('D'), "const int Key::D", "D キー"},
            {"Key", "Q", Value::MakeInt('Q'), "const int Key::Q", "Q キー"},
            {"Key", "E", Value::MakeInt('E'), "const int Key::E", "E キー"},
            {"Key", "R", Value::MakeInt('R'), "const int Key::R", "R キー"},
            {"Key", "F", Value::MakeInt('F'), "const int Key::F", "F キー"},
            {"Key", "Space", Value::MakeInt(VK_SPACE), "const int Key::Space", "スペースキー"},
            {"Key", "Shift", Value::MakeInt(VK_SHIFT), "const int Key::Shift", "Shift キー"},
            {"Key", "Ctrl", Value::MakeInt(VK_CONTROL), "const int Key::Ctrl", "Ctrl キー"},
            {"Key", "Alt", Value::MakeInt(VK_MENU), "const int Key::Alt", "Alt キー"},
            {"Key", "Up", Value::MakeInt(VK_UP), "const int Key::Up", "上矢印キー"},
            {"Key", "Down", Value::MakeInt(VK_DOWN), "const int Key::Down", "下矢印キー"},
            {"Key", "Left", Value::MakeInt(VK_LEFT), "const int Key::Left", "左矢印キー"},
            {"Key", "Right", Value::MakeInt(VK_RIGHT), "const int Key::Right", "右矢印キー"},
            {"Key", "Enter", Value::MakeInt(VK_RETURN), "const int Key::Enter", "Enter キー"},
            {"Key", "Tab", Value::MakeInt(VK_TAB), "const int Key::Tab", "Tab キー"},
            {"Key", "MouseLeft", Value::MakeInt(VK_LBUTTON), "const int Key::MouseLeft", "マウス左ボタン"},
            {"Key", "MouseRight", Value::MakeInt(VK_RBUTTON), "const int Key::MouseRight", "マウス右ボタン"},
            {"Key", "MouseMiddle", Value::MakeInt(VK_MBUTTON), "const int Key::MouseMiddle", "マウス中ボタン"},
            {"Key", "Escape", Value::MakeInt(VK_ESCAPE), "const int Key::Escape", "Esc キー"},
            {"Key", "Backspace", Value::MakeInt(VK_BACK), "const int Key::Backspace", "Backspace キー"},
        };
        return constants;
    }

    const std::vector<MemberFieldSignature>& ApiCatalog::GetMemberFields()
    {
        static const std::vector<MemberFieldSignature> fields = [] {
        std::vector<MemberFieldSignature> list = {
            // float2
            {BuiltinFieldId::Vector_X, ValueType::Float2, "x", ValueType::Float, false, "X 成分"},
            {BuiltinFieldId::Vector_Y, ValueType::Float2, "y", ValueType::Float, false, "Y 成分"},

            // float3
            {BuiltinFieldId::Vector_X, ValueType::Float3, "x", ValueType::Float, false, "X 成分"},
            {BuiltinFieldId::Vector_Y, ValueType::Float3, "y", ValueType::Float, false, "Y 成分"},
            {BuiltinFieldId::Vector_Z, ValueType::Float3, "z", ValueType::Float, false, "Z 成分"},
            {BuiltinFieldId::Vector_X, ValueType::Float3, "r", ValueType::Float, false, "R（赤）成分"},
            {BuiltinFieldId::Vector_Y, ValueType::Float3, "g", ValueType::Float, false, "G（緑）成分"},
            {BuiltinFieldId::Vector_Z, ValueType::Float3, "b", ValueType::Float, false, "B（青）成分"},

            // float4
            {BuiltinFieldId::Vector_X, ValueType::Float4, "x", ValueType::Float, false, "X 成分"},
            {BuiltinFieldId::Vector_Y, ValueType::Float4, "y", ValueType::Float, false, "Y 成分"},
            {BuiltinFieldId::Vector_Z, ValueType::Float4, "z", ValueType::Float, false, "Z 成分"},
            {BuiltinFieldId::Vector_W, ValueType::Float4, "w", ValueType::Float, false, "W 成分"},
            {BuiltinFieldId::Vector_X, ValueType::Float4, "r", ValueType::Float, false, "R（赤）成分"},
            {BuiltinFieldId::Vector_Y, ValueType::Float4, "g", ValueType::Float, false, "G（緑）成分"},
            {BuiltinFieldId::Vector_Z, ValueType::Float4, "b", ValueType::Float, false, "B（青）成分"},
            {BuiltinFieldId::Vector_W, ValueType::Float4, "a", ValueType::Float, false, "A（アルファ）成分"},

            // Transform
            {BuiltinFieldId::Transform_Position, ValueType::Transform, "Position", ValueType::Float3, false,
             "ワールド座標 (float3)"},
            {BuiltinFieldId::Transform_Rotation, ValueType::Transform, "Rotation", ValueType::Float3, false,
             "回転角・ラジアン (float3: Pitch, Yaw, Roll)"},
            {BuiltinFieldId::Transform_EulerDegrees, ValueType::Transform, "EulerDegrees", ValueType::Float3, false,
             "回転角・度数法 (float3: Pitch, Yaw, Roll [deg])"},
            {BuiltinFieldId::Transform_Scale, ValueType::Transform, "Scale", ValueType::Float3, false,
             "スケール (float3)"},

            // Physics
            {BuiltinFieldId::Physics_UsePhysics, ValueType::Physics, "UsePhysics", ValueType::Bool, false,
             "物理シミュレーションの有効状態"},
            {BuiltinFieldId::Physics_Velocity, ValueType::Physics, "Velocity", ValueType::Float3, false,
             "線速度ベクトル (m/s)"},
            {BuiltinFieldId::Physics_AngularVelocity, ValueType::Physics, "AngularVelocity", ValueType::Float3, false,
             "角速度ベクトル (rad/s)"},
            {BuiltinFieldId::Physics_Mass, ValueType::Physics, "Mass", ValueType::Float, false, "質量 (kg)"},
            {BuiltinFieldId::Physics_Friction, ValueType::Physics, "Friction", ValueType::Float, false, "摩擦係数"},
            {BuiltinFieldId::Physics_Restitution, ValueType::Physics, "Restitution", ValueType::Float, false,
             "反発係数"},
            {BuiltinFieldId::Physics_UseGravity, ValueType::Physics, "UseGravity", ValueType::Bool, false,
             "重力を適用するか"},
            {BuiltinFieldId::Physics_GravityFactor, ValueType::Physics, "GravityFactor", ValueType::Float, false,
             "重力倍率"},

            // Light
            {BuiltinFieldId::Light_Color, ValueType::Light, "Color", ValueType::Float4, false, "ライトカラー (RGBA)"},
            {BuiltinFieldId::Light_Intensity, ValueType::Light, "Intensity", ValueType::Float, false, "ライト強度"},
            {BuiltinFieldId::Light_Range, ValueType::Light, "Range", ValueType::Float, false, "到達距離 (m)"},
            {BuiltinFieldId::Light_Direction, ValueType::Light, "Direction", ValueType::Float3, false,
             "照射方向ベクトル"},
            {BuiltinFieldId::Light_IsActive, ValueType::Light, "IsActive", ValueType::Bool, false, "ライトの有効状態"},
            {BuiltinFieldId::Light_InnerAngle, ValueType::Light, "InnerAngle", ValueType::Float, false,
             "スポットライト内側角度 (deg)"},
            {BuiltinFieldId::Light_OuterAngle, ValueType::Light, "OuterAngle", ValueType::Float, false,
             "スポットライト外側角度 (deg)"},

            // Material
            {BuiltinFieldId::Material_BaseColor, ValueType::Material, "BaseColor", ValueType::Float4, false,
             "ベースカラー (RGBA)"},
            {BuiltinFieldId::Material_EmissiveColor, ValueType::Material, "EmissiveColor", ValueType::Float3, false,
             "発光色 (RGB)"},
            {BuiltinFieldId::Material_EmissiveIntensity, ValueType::Material, "EmissiveIntensity", ValueType::Float,
             false, "発光強度"},
            {BuiltinFieldId::Material_Metallic, ValueType::Material, "Metallic", ValueType::Float, false,
             "メタリック (0..1)"},
            {BuiltinFieldId::Material_Roughness, ValueType::Material, "Roughness", ValueType::Float, false,
             "ラフネス (0..1)"},
            {BuiltinFieldId::Material_Alpha, ValueType::Material, "Alpha", ValueType::Float, false, "不透明度 (0..1)"},
            {BuiltinFieldId::Material_ToonOutlineWidth, ValueType::Material, "ToonOutlineWidth", ValueType::Float,
             false, "トゥーンアウトライン幅"},
            {BuiltinFieldId::Material_ToonOutlineColor, ValueType::Material, "ToonOutlineColor", ValueType::Float3,
             false, "トゥーンアウトライン色"},

            // Camera
            {BuiltinFieldId::Camera_Position, ValueType::Camera, "Position", ValueType::Float3, false, "カメラ位置"},
            {BuiltinFieldId::Camera_Position, ValueType::Camera, "position", ValueType::Float3, false,
             "カメラのワールド座標（読み書き可能）"},
            {BuiltinFieldId::Camera_Target, ValueType::Camera, "Target", ValueType::Float3, false, "注視点"},
            {BuiltinFieldId::Camera_Up, ValueType::Camera, "Up", ValueType::Float3, false, "上方向ベクトル"},
            {BuiltinFieldId::Camera_Fov, ValueType::Camera, "Fov", ValueType::Float, false, "視野角 (ラジアン)"},
            {BuiltinFieldId::Camera_NearClip, ValueType::Camera, "NearClip", ValueType::Float, false,
             "ニアクリップ距離"},
            {BuiltinFieldId::Camera_FarClip, ValueType::Camera, "FarClip", ValueType::Float, false,
             "ファークリップ距離"},
            {BuiltinFieldId::Camera_Priority, ValueType::Camera, "Priority", ValueType::Int, false, "カメラ優先度"},

            // Move
            {BuiltinFieldId::Move_Direction, ValueType::Move, "Direction", ValueType::Float3, false, "移動方向"},
            {BuiltinFieldId::Move_Speed, ValueType::Move, "Speed", ValueType::Float, false, "移動速度"},
            {BuiltinFieldId::Move_RotationSpeed, ValueType::Move, "RotationSpeed", ValueType::Float, false, "回転速度"},
            {BuiltinFieldId::Move_CanMove, ValueType::Move, "CanMove", ValueType::Bool, false, "移動許可フラグ"},

            // AnimationModel
            {BuiltinFieldId::Animation_Speed, ValueType::AnimationModel, "Speed", ValueType::Float, false,
             "アニメーション再生速度"},
            {BuiltinFieldId::Animation_IsPlaying, ValueType::AnimationModel, "IsPlaying", ValueType::Bool, false,
             "再生中かどうか"},
            {BuiltinFieldId::Animation_CurrentTime, ValueType::AnimationModel, "CurrentTime", ValueType::Float, false,
             "現在の再生時刻 (秒)"},
            {BuiltinFieldId::Animation_BlendRate, ValueType::AnimationModel, "BlendRate", ValueType::Float, false,
             "アニメーションブレンド率"},
            {BuiltinFieldId::Animation_CurrentAnimation, ValueType::AnimationModel, "CurrentAnimation",
             ValueType::String, false, "現在再生中のアニメーション名"},
            {BuiltinFieldId::String_Length, ValueType::String, "Length", ValueType::Int, true, "文字数"},
        };
        for (int type = static_cast<int>(ValueType::BoolArray); type <= static_cast<int>(ValueType::EntityArray); ++type)
        {
            list.push_back({BuiltinFieldId::Array_Length, static_cast<ValueType>(type), "Length", ValueType::Int, true,
                            "要素の数"});
        }
        return list;
        }();
        return fields;
    }

    const std::vector<MemberMethodSignature>& ApiCatalog::GetMemberMethods()
    {
        static const std::vector<MemberMethodSignature> methods = [] {
        std::vector<MemberMethodSignature> list = {
            // Vector methods
            {BuiltinMethodId::Vector_Length,
             ValueType::Float2,
             "Length",
             ValueType::Float,
             {},
             "float float2::Length()",
             "ベクトルの長さを返します"},
            {BuiltinMethodId::Vector_LengthSquared,
             ValueType::Float2,
             "LengthSquared",
             ValueType::Float,
             {},
             "float float2::LengthSquared()",
             "ベクトルの長さの2乗を返します"},
            {BuiltinMethodId::Vector_Normalized,
             ValueType::Float2,
             "Normalized",
             ValueType::Float2,
             {},
             "float2 float2::Normalized()",
             "正規化された単位ベクトルを返します"},

            {BuiltinMethodId::Vector_Length,
             ValueType::Float3,
             "Length",
             ValueType::Float,
             {},
             "float float3::Length()",
             "ベクトルの長さを返します"},
            {BuiltinMethodId::Vector_LengthSquared,
             ValueType::Float3,
             "LengthSquared",
             ValueType::Float,
             {},
             "float float3::LengthSquared()",
             "ベクトルの長さの2乗を返します"},
            {BuiltinMethodId::Vector_Normalized,
             ValueType::Float3,
             "Normalized",
             ValueType::Float3,
             {},
             "float3 float3::Normalized()",
             "正規化された単位ベクトルを返します"},

            {BuiltinMethodId::Vector_Length,
             ValueType::Float4,
             "Length",
             ValueType::Float,
             {},
             "float float4::Length()",
             "ベクトルの長さを返します"},
            {BuiltinMethodId::Vector_LengthSquared,
             ValueType::Float4,
             "LengthSquared",
             ValueType::Float,
             {},
             "float float4::LengthSquared()",
             "ベクトルの長さの2乗を返します"},
            {BuiltinMethodId::Vector_Normalized,
             ValueType::Float4,
             "Normalized",
             ValueType::Float4,
             {},
             "float4 float4::Normalized()",
             "正規化された単位ベクトルを返します"},

            // Entity methods
            {BuiltinMethodId::Entity_IsValid,
             ValueType::Entity,
             "IsValid",
             ValueType::Bool,
             {},
             "bool Entity::IsValid()",
             "このエンティティが生存しているか判定します"},
            {BuiltinMethodId::Entity_GetID,
             ValueType::Entity,
             "GetID",
             ValueType::Int,
             {},
             "int Entity::GetID()",
             "エンティティIDを取得します"},
            {BuiltinMethodId::Entity_GetName,
             ValueType::Entity,
             "GetName",
             ValueType::String,
             {},
             "string Entity::GetName()",
             "エンティティの名前を取得します"},
            {BuiltinMethodId::Entity_SetName,
             ValueType::Entity,
             "SetName",
             ValueType::Void,
             {ValueType::String},
             "void Entity::SetName(string name)",
             "エンティティの名前を設定し World に登録します"},

            // Entity methods（追加）
            {BuiltinMethodId::Entity_GetParent,
             ValueType::Entity,
             "GetParent",
             ValueType::Entity,
             {},
             "Entity Entity::GetParent()",
             "親の Entity を返します（なければ null）"},
            {BuiltinMethodId::Entity_SetParent,
             ValueType::Entity,
             "SetParent",
             ValueType::Bool,
             {ValueType::Entity},
             "bool Entity::SetParent(Entity parent)",
             "親を設定します（null で親子付けを解除）。循環する親子関係は拒否され false を返します"},
            {BuiltinMethodId::Entity_GetChildCount,
             ValueType::Entity,
             "GetChildCount",
             ValueType::Int,
             {},
             "int Entity::GetChildCount()",
             "直接の子の数を返します"},
            {BuiltinMethodId::Entity_GetChild,
             ValueType::Entity,
             "GetChild",
             ValueType::Entity,
             {ValueType::Int},
             "Entity Entity::GetChild(int index)",
             "index 番目の子を返します（範囲外なら null）"},
            {BuiltinMethodId::Entity_FindChild,
             ValueType::Entity,
             "FindChild",
             ValueType::Entity,
             {ValueType::String},
             "Entity Entity::FindChild(string name)",
             "指定した名前の直接の子を返します（なければ null）"},
            {BuiltinMethodId::Entity_Destroy,
             ValueType::Entity,
             "Destroy",
             ValueType::Void,
             {},
             "void Entity::Destroy()",
             "このエンティティを破棄します"},
            {BuiltinMethodId::Entity_DestroyDelayed,
             ValueType::Entity,
             "Destroy",
             ValueType::Void,
             {ValueType::Float},
             "void Entity::Destroy(float delaySeconds)",
             "指定秒数後にこのエンティティを破棄します"},

            // Transform methods
            {BuiltinMethodId::Transform_Translate,
             ValueType::Transform,
             "Translate",
             ValueType::Void,
             {ValueType::Float3},
             "void Transform::Translate(float3 delta)",
             "ワールド座標にオフセットを加算します"},
            {BuiltinMethodId::Transform_Rotate,
             ValueType::Transform,
             "Rotate",
             ValueType::Void,
             {ValueType::Float3},
             "void Transform::Rotate(float3 deltaRadians)",
             "回転角（ラジアン）を加算します"},
            {BuiltinMethodId::Transform_RotateDegrees,
             ValueType::Transform,
             "RotateDegrees",
             ValueType::Void,
             {ValueType::Float3},
             "void Transform::RotateDegrees(float3 deltaDegrees)",
             "回転角（度数法）を加算します"},
            {BuiltinMethodId::Transform_LookAt,
             ValueType::Transform,
             "LookAt",
             ValueType::Void,
             {ValueType::Float3},
             "void Transform::LookAt(float3 targetPos)",
             "指定ワールド座標の方向を向くように回転を設定します"},
            {BuiltinMethodId::Transform_Forward,
             ValueType::Transform,
             "Forward",
             ValueType::Float3,
             {},
             "float3 Transform::Forward()",
             "現在の回転に基づく前方単位ベクトル (+Z基準) を返します"},
            {BuiltinMethodId::Transform_Right,
             ValueType::Transform,
             "Right",
             ValueType::Float3,
             {},
             "float3 Transform::Right()",
             "現在の回転に基づく右方向単位ベクトル (+X基準) を返します"},
            {BuiltinMethodId::Transform_Up,
             ValueType::Transform,
             "Up",
             ValueType::Float3,
             {},
             "float3 Transform::Up()",
             "現在の回転に基づく上方向単位ベクトル (+Y基準) を返します"},
            {BuiltinMethodId::Transform_TransformPoint,
             ValueType::Transform,
             "TransformPoint",
             ValueType::Float3,
             {ValueType::Float3},
             "float3 Transform::TransformPoint(float3 localPoint)",
             "ローカル座標をワールド座標へ変換します（位置・回転・スケールを適用）"},
            {BuiltinMethodId::Transform_TransformDirection,
             ValueType::Transform,
             "TransformDirection",
             ValueType::Float3,
             {ValueType::Float3},
             "float3 Transform::TransformDirection(float3 localDirection)",
             "ローカルの向きをワールドの向きへ変換します（回転のみ適用）"},
            {BuiltinMethodId::Transform_InverseTransformPoint,
             ValueType::Transform,
             "InverseTransformPoint",
             ValueType::Float3,
             {ValueType::Float3},
             "float3 Transform::InverseTransformPoint(float3 worldPoint)",
             "ワールド座標をこのオブジェクトのローカル座標へ変換します"},
            {BuiltinMethodId::Transform_InverseTransformDirection,
             ValueType::Transform,
             "InverseTransformDirection",
             ValueType::Float3,
             {ValueType::Float3},
             "float3 Transform::InverseTransformDirection(float3 worldDirection)",
             "ワールドの向きをこのオブジェクトのローカルの向きへ変換します（回転のみ）"},

            // Physics methods
            {BuiltinMethodId::Physics_SetVelocity,
             ValueType::Physics,
             "SetVelocity",
             ValueType::Void,
             {ValueType::Float3},
             "void Physics::SetVelocity(float3 velocity)",
             "物理ボディの線速度を即座に設定します"},
            {BuiltinMethodId::Physics_SetAngularVelocity,
             ValueType::Physics,
             "SetAngularVelocity",
             ValueType::Void,
             {ValueType::Float3},
             "void Physics::SetAngularVelocity(float3 angularVelocity)",
             "物理ボディの角速度を即座に設定します"},
            {BuiltinMethodId::Physics_AddImpulse,
             ValueType::Physics,
             "AddImpulse",
             ValueType::Void,
             {ValueType::Float3},
             "void Physics::AddImpulse(float3 impulse)",
             "質量を考慮した瞬間的な衝撃（インパルス）を加えます"},
            {BuiltinMethodId::Physics_AddForce,
             ValueType::Physics,
             "AddForce",
             ValueType::Void,
             {ValueType::Float3},
             "void Physics::AddForce(float3 force)",
             "継続的な力（Force * dt / Mass）を加えます"},

            // AnimationModel methods
            {BuiltinMethodId::Animation_Play,
             ValueType::AnimationModel,
             "Play",
             ValueType::Void,
             {ValueType::String},
             "void AnimationModel::Play(string clipName)",
             "指定した名前のアニメーションを先頭から再生します"},
            {BuiltinMethodId::Animation_Stop,
             ValueType::AnimationModel,
             "Stop",
             ValueType::Void,
             {},
             "void AnimationModel::Stop()",
             "アニメーションの再生を停止します"},

            // string
            {BuiltinMethodId::String_Contains, ValueType::String, "Contains", ValueType::Bool, {ValueType::String},
             "bool string::Contains(string part)", "指定した文字列を含むかを返します"},
            {BuiltinMethodId::String_StartsWith, ValueType::String, "StartsWith", ValueType::Bool, {ValueType::String},
             "bool string::StartsWith(string part)", "指定した文字列で始まるかを返します"},
            {BuiltinMethodId::String_EndsWith, ValueType::String, "EndsWith", ValueType::Bool, {ValueType::String},
             "bool string::EndsWith(string part)", "指定した文字列で終わるかを返します"},
            {BuiltinMethodId::String_IndexOf, ValueType::String, "IndexOf", ValueType::Int, {ValueType::String},
             "int string::IndexOf(string part)", "最初に見つかった位置を返します（無ければ -1）"},
            {BuiltinMethodId::String_Substring, ValueType::String, "Substring", ValueType::String, {ValueType::Int},
             "string string::Substring(int start)", "指定した位置から最後までを取り出します"},
            {BuiltinMethodId::String_SubstringLength, ValueType::String, "Substring", ValueType::String, {ValueType::Int, ValueType::Int},
             "string string::Substring(int start, int length)", "指定した位置から length 文字を取り出します"},
            {BuiltinMethodId::String_ToUpper, ValueType::String, "ToUpper", ValueType::String, {},
             "string string::ToUpper()", "英字を大文字にします"},
            {BuiltinMethodId::String_ToLower, ValueType::String, "ToLower", ValueType::String, {},
             "string string::ToLower()", "英字を小文字にします"},
            {BuiltinMethodId::String_Trim, ValueType::String, "Trim", ValueType::String, {},
             "string string::Trim()", "前後の空白と改行を取り除きます"},
            {BuiltinMethodId::String_Replace, ValueType::String, "Replace", ValueType::String, {ValueType::String, ValueType::String},
             "string string::Replace(string from, string to)", "文字列をすべて置き換えます"},
            {BuiltinMethodId::String_Split, ValueType::String, "Split", ValueType::StringArray, {ValueType::String},
             "string[] string::Split(string separator)", "区切り文字で分けた配列を返します"},
            {BuiltinMethodId::String_ToInt, ValueType::String, "ToInt", ValueType::Int, {},
             "int string::ToInt()", "先頭の整数を読み取ります（読めなければ 0）"},
            {BuiltinMethodId::String_ToFloat, ValueType::String, "ToFloat", ValueType::Float, {},
             "float string::ToFloat()", "先頭の数値を読み取ります（読めなければ 0）"},
        };

        // The same methods for every element type.
        for (int type = static_cast<int>(ValueType::BoolArray); type <= static_cast<int>(ValueType::EntityArray); ++type)
        {
            const auto array = static_cast<ValueType>(type);
            const ValueType element = ArrayElementType(array);
            const std::string item = GetValueTypeName(element);
            const std::string owner = std::string(GetValueTypeName(array)) + "::";
            list.push_back({BuiltinMethodId::Array_Add, array, "Add", ValueType::Void, {element},
                            "void " + owner + "Add(" + item + " item)", "末尾に要素を追加します"});
            list.push_back({BuiltinMethodId::Array_Insert, array, "Insert", ValueType::Void, {ValueType::Int, element},
                            "void " + owner + "Insert(int index, " + item + " item)", "指定した位置に要素を挿入します"});
            list.push_back({BuiltinMethodId::Array_RemoveAt, array, "RemoveAt", ValueType::Void, {ValueType::Int},
                            "void " + owner + "RemoveAt(int index)", "指定した位置の要素を取り除きます"});
            list.push_back({BuiltinMethodId::Array_Remove, array, "Remove", ValueType::Bool, {element},
                            "bool " + owner + "Remove(" + item + " item)", "最初に見つかった要素を取り除き、あったかを返します"});
            list.push_back({BuiltinMethodId::Array_Pop, array, "Pop", element, {}, item + " " + owner + "Pop()",
                            "末尾の要素を取り出します"});
            list.push_back({BuiltinMethodId::Array_Clear, array, "Clear", ValueType::Void, {}, "void " + owner + "Clear()",
                            "すべての要素を取り除きます"});
            list.push_back({BuiltinMethodId::Array_Resize, array, "Resize", ValueType::Void, {ValueType::Int},
                            "void " + owner + "Resize(int length)", "要素数を変えます（増えた分は 0 や空になります）"});
            list.push_back({BuiltinMethodId::Array_Contains, array, "Contains", ValueType::Bool, {element},
                            "bool " + owner + "Contains(" + item + " item)", "要素が含まれるかを返します"});
            list.push_back({BuiltinMethodId::Array_IndexOf, array, "IndexOf", ValueType::Int, {element},
                            "int " + owner + "IndexOf(" + item + " item)", "最初に見つかった位置を返します（無ければ -1）"});
            list.push_back({BuiltinMethodId::Array_Reverse, array, "Reverse", ValueType::Void, {},
                            "void " + owner + "Reverse()", "並びを逆にします"});
            if (element == ValueType::Int || element == ValueType::Float || element == ValueType::String)
            {
                list.push_back({BuiltinMethodId::Array_Sort, array, "Sort", ValueType::Void, {}, "void " + owner + "Sort()",
                                "小さい順（文字列は辞書順）に並べます"});
            }
            list.push_back({BuiltinMethodId::Array_Copy, array, "Copy", array, {},
                            std::string(GetValueTypeName(array)) + " " + owner + "Copy()",
                            "中身を複製した新しい配列を返します（代入だけでは同じ配列を共有します）"});
            list.push_back({BuiltinMethodId::Array_Join, array, "Join", ValueType::String, {ValueType::String},
                            "string " + owner + "Join(string separator)", "要素を文字列にしてつなぎます"});
        }
        return list;
        }();
        return methods;
    }

    const std::vector<CompletionItem>& ApiCatalog::GetComponentTypeCompletions()
    {
        static const std::vector<CompletionItem> components = {
            {CompletionKind::Component, "Transform", "Transform", "Component",
             "座標・回転・スケールを管理するトランスフォームコンポーネント"},
            {CompletionKind::Component, "Physics", "Physics", "Component",
             "剛体物理（Bullet / Jolt / PhysX）の速度・質量・インパルス操作"},
            {CompletionKind::Component, "Light", "Light", "Component", "ライトの色・強度・距離・照射方向の制御"},
            {CompletionKind::Component, "Material", "Material", "Component",
             "ベースカラー・発光・メタリック・ラフネス等のマテリアル制御"},
            {CompletionKind::Component, "Camera", "Camera", "Component", "カメラ位置・注視点・FOV・優先度の制御"},
            {CompletionKind::Component, "Move", "Move", "Component", "移動方向・移動速度・回転速度の制御"},
            {CompletionKind::Component, "AnimationModel", "AnimationModel", "Component",
             "スケルタルアニメーションのクリップ再生・速度制御"},
        };
        return components;
    }

    const std::vector<CompletionItem>& ApiCatalog::GetGlobalCompletions()
    {
        static const std::vector<CompletionItem> items = {
            // Attributes & Visibility
            {CompletionKind::Attribute, "@header", "@header(\"設定\")", "Attribute",
             "公開変数の上に見出しを表示します"},
            {CompletionKind::Keyword, "coroutine", "coroutine Action()\n{\n    wait(0.5f);\n}", "Coroutine",
             "関数のように呼ぶと、OnUpdate の後に実行を開始します。再コンパイル時に終了します"},
            {CompletionKind::Function, "wait", "wait(0.5f);", "Coroutine",
             "coroutine を指定秒数だけ中断します。0 なら次の更新まで待ちます"},
            {CompletionKind::Attribute, "@editable", "@editable", "Attribute",
             "変数をインスペクターGUIに公開します（@editable(min, max) でスライダー範囲指定も可）"},
            {CompletionKind::Attribute, "@color", "@color", "Attribute",
             "float3 / float4 公開変数をインスペクター上でカラーピッカーとして表示します"},
            {CompletionKind::Keyword, "public", "public ", "Keyword",
             "変数をインスペクターGUIに公開します（Unity C# スタイル）"},

            // Lifecycle callbacks
            {CompletionKind::Function, "OnStart", "void OnStart()\n{\n    \n}", "Lifecycle",
             "再生開始時（または初回有効化時）に1度だけ呼ばれるライフサイクル関数"},
            {CompletionKind::Function, "OnUpdate", "void OnUpdate(float dt)\n{\n    \n}", "Lifecycle",
             "再生中に毎フレーム呼ばれる更新関数（dt は経過秒数）"},
            {CompletionKind::Function, "OnDestroy", "void OnDestroy()\n{\n    \n}", "Lifecycle",
             "再生停止時またはエンティティ破棄時に呼ばれる終了関数"},
            {CompletionKind::Function, "OnFixedUpdate", "void OnFixedUpdate(float dt)\n{\n    \n}", "Physics",
             "物理の固定ステップごとに呼ばれる（Unity の FixedUpdate）。力を加える処理はここに書きます"},

            // Physics contact callbacks（Unity と同じ名前。normal は相手から自分へ向かう向き）
            {CompletionKind::Function, "OnCollisionEnter",
             "void OnCollisionEnter(Entity other, float3 point, float3 normal)\n{\n    \n}", "Physics",
             "他のコライダーとぶつかり始めたときに呼ばれます（引数は ()、(Entity other) も可）"},
            {CompletionKind::Function, "OnCollisionStay", "void OnCollisionStay(Entity other)\n{\n    \n}", "Physics",
             "ぶつかっている間、物理の固定ステップごとに呼ばれます"},
            {CompletionKind::Function, "OnCollisionExit", "void OnCollisionExit(Entity other)\n{\n    \n}", "Physics",
             "ぶつかっていたコライダーと離れたときに呼ばれます（相手が消えたときも）"},
            {CompletionKind::Function, "OnTriggerEnter", "void OnTriggerEnter(Entity other)\n{\n    \n}", "Physics",
             "Is Trigger のコライダーと重なり始めたときに呼ばれます"},
            {CompletionKind::Function, "OnTriggerStay", "void OnTriggerStay(Entity other)\n{\n    \n}", "Physics",
             "Is Trigger のコライダーと重なっている間、物理の固定ステップごとに呼ばれます"},
            {CompletionKind::Function, "OnTriggerExit", "void OnTriggerExit(Entity other)\n{\n    \n}", "Physics",
             "Is Trigger のコライダーとの重なりが終わったときに呼ばれます"},

            // Component manager queries
            {CompletionKind::Function, "GetComponent<T>", "GetComponent<", "T GetComponent<T>()",
             "このオブジェクトから指定コンポーネントを取得します（Verse風 if (auto c = GetComponent<T>()) 対応）"},
            {CompletionKind::Function, "HasComponent<T>", "HasComponent<", "bool HasComponent<T>()",
             "このオブジェクトが指定コンポーネントを持っているか判定します"},
            {CompletionKind::Function, "AddComponent<T>", "AddComponent<", "T AddComponent<T>()",
             "このオブジェクトに指定コンポーネントを追加して返します"},

            // Built-in variables
            {CompletionKind::Variable, "self", "self", "Entity", "このスクリプトがアタッチされている自身の Entity"},
            {CompletionKind::Variable, "transform", "transform", "Transform",
             "このオブジェクト自身の Transform コンポーネントへの高速ショートカット"},

            // Built-in namespaces
            {CompletionKind::Namespace, "Input", "Input::", "Namespace",
             "キーボード・マウス・移動軸などの入力判定 API"},
            {CompletionKind::Namespace, "World", "World::", "Namespace",
             "時間取得・エンティティ検索・動的生成・破棄 API"},
            {CompletionKind::Namespace, "Math", "Math::", "Namespace", "三角関数・補間・ベクトル演算・数学定数 API"},
            {CompletionKind::Namespace, "Debug", "Debug::", "Namespace", "エディターログ・UNAコンソール出力 API"},
            {CompletionKind::Namespace, "Key", "Key::", "Namespace", "仮想キー定数（Key::W, Key::Space など）"},
            {CompletionKind::Namespace, "Time", "Time::", "Namespace", "経過時間・フレーム数 API（Unity の Time）"},
            {CompletionKind::Namespace, "Random", "Random::", "Namespace", "乱数・ランダムな位置と方向 API"},
            {CompletionKind::Namespace, "Physics", "Physics::", "Namespace",
             "レイキャスト・重なり判定・重力 API（Unity の Physics）"},
            {CompletionKind::Namespace, "Matter", "Matter::", "Namespace", "自然科学シミュレーションの物質状態"},
            {CompletionKind::Namespace, "Audio", "Audio::", "Namespace", "WAV の効果音・BGM 再生 API"},
            {CompletionKind::Namespace, "String", "String::", "Namespace", "桁数を指定した数値の文字列化"},

            // Primitive & Vector types
            {CompletionKind::Type, "void", "void ", "Type", "戻り値なし"},
            {CompletionKind::Type, "bool", "bool ", "Type", "真偽値型 (true / false)"},
            {CompletionKind::Type, "int", "int ", "Type", "32ビット符号付き整数型"},
            {CompletionKind::Type, "float", "float ", "Type", "32ビット単精度浮動小数点型"},
            {CompletionKind::Type, "float2", "float2", "Type / Constructor", "2次元ベクトル型 float2(x, y)"},
            {CompletionKind::Type, "float3", "float3", "Type / Constructor", "3次元ベクトル型 float3(x, y, z)"},
            {CompletionKind::Type, "float4", "float4", "Type / Constructor", "4次元ベクトル型 float4(x, y, z, w)"},
            {CompletionKind::Type, "string", "string ", "Type", "UTF-8 文字列型"},
            {CompletionKind::Type, "Entity", "Entity ", "Type", "シーン内のオブジェクトハンドル型"},
            {CompletionKind::Keyword, "auto", "auto ", "Keyword", "右辺の式から型を自動推論します"},
            {CompletionKind::Keyword, "const", "const ", "Keyword", "変更不可の定数変数を宣言します"},

            // Component types
            {CompletionKind::Component, "Transform", "Transform", "Component Type", "トランスフォームコンポーネント型"},
            {CompletionKind::Component, "Physics", "Physics", "Component Type", "物理コンポーネント型"},
            {CompletionKind::Component, "Light", "Light", "Component Type", "ライトコンポーネント型"},
            {CompletionKind::Component, "Material", "Material", "Component Type", "マテリアルコンポーネント型"},
            {CompletionKind::Component, "Camera", "Camera", "Component Type", "カメラコンポーネント型"},
            {CompletionKind::Component, "Move", "Move", "Component Type", "移動コンポーネント型"},
            {CompletionKind::Component, "AnimationModel", "AnimationModel", "Component Type",
             "アニメーションモデルコンポーネント型"},

            // Control flow keywords
            {CompletionKind::Keyword, "if", "if (", "Keyword", "条件分岐（if (auto c = GetComponent<T>()) も可）"},
            {CompletionKind::Keyword, "else", "else", "Keyword", "条件不成立時の分岐"},
            {CompletionKind::Keyword, "for", "for (int i = 0; i < count; ++i)", "Keyword", "for ループ"},
            {CompletionKind::Keyword, "foreach", "foreach (auto item in ", "Keyword", "配列の要素を順に取り出します"},
            {CompletionKind::Keyword, "while", "while (", "Keyword", "while ループ"},
            {CompletionKind::Keyword, "do", "do\n{\n    \n} while ();", "Keyword", "最初に1回実行してから条件を調べるループ"},
            {CompletionKind::Keyword, "enum", "enum ", "Keyword", "名前付きの整数をまとめます（enum State { Idle, Run }）"},
            {CompletionKind::Keyword, "coroutine", "coroutine ", "Keyword", "wait(秒) で途中休止できる関数"},
            {CompletionKind::Keyword, "wait", "wait(", "Keyword", "coroutine の中で指定秒数だけ待ちます"},
            {CompletionKind::Keyword, "switch", "switch (", "Keyword", "switch 分岐"},
            {CompletionKind::Keyword, "case", "case ", "Keyword", "switch のケースラベル"},
            {CompletionKind::Keyword, "default", "default:", "Keyword", "switch の既定ラベル"},
            {CompletionKind::Keyword, "return", "return", "Keyword", "関数から値を返して終了します"},
            {CompletionKind::Keyword, "break", "break;", "Keyword", "ループまたは switch を抜けます"},
            {CompletionKind::Keyword, "continue", "continue;", "Keyword", "ループの次の反復へ進みます"},
            {CompletionKind::Keyword, "true", "true", "Keyword", "真"},
            {CompletionKind::Keyword, "false", "false", "Keyword", "偽"},
            {CompletionKind::Keyword, "null", "null", "Keyword", "無効なハンドル（存在しない Entity / Component）"},
        };
        return items;
    }

    const StaticConstantSignature* ApiCatalog::FindStaticConstant(const std::string& namespaceName,
                                                                  const std::string& constantName)
    {
        const auto& constants = GetStaticConstants();
        for (const auto& entry : constants)
        {
            if (entry.NamespaceName == namespaceName && entry.ConstantName == constantName)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    std::vector<const StaticFunctionSignature*> ApiCatalog::FindStaticFunctions(const std::string& namespaceName,
                                                                                const std::string& functionName)
    {
        std::vector<const StaticFunctionSignature*> matches;
        const auto& functions = GetStaticFunctions();
        for (const auto& entry : functions)
        {
            if (entry.NamespaceName == namespaceName && entry.FunctionName == functionName)
            {
                matches.push_back(&entry);
            }
        }
        return matches;
    }

    const MemberFieldSignature* ApiCatalog::FindMemberField(ValueType ownerType, const std::string& fieldName)
    {
        const auto& fields = GetMemberFields();
        for (const auto& entry : fields)
        {
            if (entry.OwnerType == ownerType && entry.FieldName == fieldName)
            {
                return &entry;
            }
        }
        return nullptr;
    }

    std::vector<const MemberMethodSignature*> ApiCatalog::FindMemberMethods(ValueType ownerType,
                                                                            const std::string& methodName)
    {
        std::vector<const MemberMethodSignature*> matches;
        const auto& methods = GetMemberMethods();
        for (const auto& entry : methods)
        {
            if (entry.OwnerType == ownerType && entry.MethodName == methodName)
            {
                matches.push_back(&entry);
            }
        }
        return matches;
    }

    std::vector<CompletionItem> ApiCatalog::GetNamespaceCompletions(const std::string& namespaceName)
    {
        std::vector<CompletionItem> results;
        for (const auto& constant : GetStaticConstants())
        {
            if (constant.NamespaceName == namespaceName)
            {
                CompletionItem item{};
                item.Kind = CompletionKind::Constant;
                item.Label = constant.ConstantName;
                item.InsertText = constant.ConstantName;
                item.Detail = constant.DisplaySignature;
                item.Description = constant.Description;
                results.push_back(std::move(item));
            }
        }

        for (const auto& func : GetStaticFunctions())
        {
            if (func.NamespaceName != namespaceName)
            {
                continue;
            }
            bool alreadyAdded = false;
            for (const auto& existing : results)
            {
                if (existing.Label == func.FunctionName && existing.Kind == CompletionKind::Function)
                {
                    alreadyAdded = true;
                    break;
                }
            }
            if (alreadyAdded)
            {
                continue;
            }

            CompletionItem item{};
            item.Kind = CompletionKind::Function;
            item.Label = func.FunctionName;
            if (func.ParameterTypes.empty() && !func.AcceptsAnySingleArgument)
            {
                item.InsertText = func.FunctionName + "()";
            }
            else
            {
                item.InsertText = func.FunctionName + "(";
            }
            item.Detail = func.DisplaySignature;
            item.Description = func.Description;
            results.push_back(std::move(item));
        }
        return results;
    }

    std::vector<CompletionItem> ApiCatalog::GetMemberCompletions(ValueType ownerType)
    {
        std::vector<CompletionItem> results;
        for (const auto& field : GetMemberFields())
        {
            if (field.OwnerType == ownerType)
            {
                CompletionItem item{};
                item.Kind = CompletionKind::Field;
                item.Label = field.FieldName;
                item.InsertText = field.FieldName;
                item.Detail = std::string(GetValueTypeName(field.FieldType)) + " " + field.FieldName;
                item.Description = field.Description;
                results.push_back(std::move(item));
            }
        }

        if (ownerType == ValueType::Entity)
        {
            results.push_back({CompletionKind::Method, "GetComponent<T>", "GetComponent<",
                               "T Entity::GetComponent<T>()", "指定したコンポーネントをこの Entity から取得します"});
            results.push_back({CompletionKind::Method, "HasComponent<T>", "HasComponent<",
                               "bool Entity::HasComponent<T>()", "指定したコンポーネントを持っているか判定します"});
            results.push_back({CompletionKind::Method, "AddComponent<T>", "AddComponent<",
                               "T Entity::AddComponent<T>()", "指定したコンポーネントを追加します"});
        }

        for (const auto& method : GetMemberMethods())
        {
            if (method.OwnerType == ownerType)
            {
                CompletionItem item{};
                item.Kind = CompletionKind::Method;
                item.Label = method.MethodName;
                if (method.ParameterTypes.empty())
                {
                    item.InsertText = method.MethodName + "()";
                }
                else
                {
                    item.InsertText = method.MethodName + "(";
                }
                item.Detail = method.DisplaySignature;
                item.Description = method.Description;
                results.push_back(std::move(item));
            }
        }
        return results;
    }

    bool ApiCatalog::IsKnownNamespace(const std::string& name)
    {
        return name == "Input" || name == "World" || name == "Math" || name == "Debug" || name == "Key" ||
               name == "Time" || name == "Random" || name == "Physics" || name == "Matter" || name == "Audio" ||
               name == "String";
    }

    int ApiCatalog::ResolveVirtualKeyFromName(const std::string& keyName)
    {
        if (keyName.empty())
        {
            return 0;
        }
        if (keyName.size() == 1)
        {
            const unsigned char ch = static_cast<unsigned char>(keyName[0]);
            if (std::isalpha(ch))
            {
                return std::toupper(ch);
            }
            if (std::isdigit(ch))
            {
                return ch;
            }
        }

        const std::string lowered = ToLowerAscii(keyName);
        if (lowered == "space" || lowered == "spacebar")
        {
            return VK_SPACE;
        }
        if (lowered == "shift" || lowered == "lshift" || lowered == "leftshift")
        {
            return VK_SHIFT;
        }
        if (lowered == "ctrl" || lowered == "control" || lowered == "lctrl")
        {
            return VK_CONTROL;
        }
        if (lowered == "alt" || lowered == "menu")
        {
            return VK_MENU;
        }
        if (lowered == "up" || lowered == "uparrow")
        {
            return VK_UP;
        }
        if (lowered == "down" || lowered == "downarrow")
        {
            return VK_DOWN;
        }
        if (lowered == "left" || lowered == "leftarrow")
        {
            return VK_LEFT;
        }
        if (lowered == "right" || lowered == "rightarrow")
        {
            return VK_RIGHT;
        }
        if (lowered == "enter" || lowered == "return")
        {
            return VK_RETURN;
        }
        if (lowered == "tab")
        {
            return VK_TAB;
        }
        if (lowered == "esc" || lowered == "escape")
        {
            return VK_ESCAPE;
        }
        if (lowered == "mouseleft" || lowered == "mouse0" || lowered == "lbutton")
        {
            return VK_LBUTTON;
        }
        if (lowered == "mouseright" || lowered == "mouse1" || lowered == "rbutton")
        {
            return VK_RBUTTON;
        }
        if (lowered == "mousemiddle" || lowered == "mouse2" || lowered == "mbutton")
        {
            return VK_MBUTTON;
        }
        if (lowered.size() >= 2 && lowered[0] == 'f')
        {
            int functionNumber = 0;
            for (size_t i = 1; i < lowered.size(); ++i)
            {
                if (!std::isdigit(static_cast<unsigned char>(lowered[i])))
                {
                    functionNumber = 0;
                    break;
                }
                functionNumber = functionNumber * 10 + (lowered[i] - '0');
            }
            if (functionNumber >= 1 && functionNumber <= 12)
            {
                return VK_F1 + (functionNumber - 1);
            }
        }
        return 0;
    }

    // 新規スクリプトの既定内容。Unity の新規 C# スクリプトと同じく、空の OnStart / OnUpdate だけを置く。
    std::string ApiCatalog::MakeDefaultScriptCode()
    {
        return "// UNA Script\n"
               "\n"
               "// 再生開始時に1度だけ呼ばれる\n"
               "void OnStart()\n"
               "{\n"
               "}\n"
               "\n"
               "// 毎フレーム呼ばれる（dt: 前フレームからの経過秒）\n"
               "void OnUpdate(float dt)\n"
               "{\n"
               "}\n";
    }

    // テンプレート「回転＆フローティング」の内容（以前の既定スクリプト）
    static std::string MakeRotateAndBobScriptCode()
    {
        return "// UNA Script - High-Speed Modern C++ / Game Scripting\n"
               "@editable(0.0f, 360.0f)\n"
               "float RotateSpeedDeg = 90.0f;\n"
               "\n"
               "@editable(0.0f, 5.0f)\n"
               "float BobAmplitude = 0.25f;\n"
               "\n"
               "@editable(0.1f, 10.0f)\n"
               "float BobFrequency = 2.0f;\n"
               "\n"
               "float3 m_InitialPosition = float3(0.0f, 0.0f, 0.0f);\n"
               "\n"
               "void OnStart()\n"
               "{\n"
               "    if (auto tr = GetComponent<Transform>())\n"
               "    {\n"
               "        m_InitialPosition = tr.Position;\n"
               "    }\n"
               "    Debug::Log(\"UNA Script Started: \" + self.GetName());\n"
               "}\n"
               "\n"
               "void OnUpdate(float dt)\n"
               "{\n"
               "    if (auto tr = GetComponent<Transform>())\n"
               "    {\n"
               "        tr.RotateDegrees(float3(0.0f, RotateSpeedDeg * dt, 0.0f));\n"
               "        float wave = Math::Sin(World::GetTime() * BobFrequency) * BobAmplitude;\n"
               "        tr.Position = m_InitialPosition + float3(0.0f, wave, 0.0f);\n"
               "    }\n"
               "}\n";
    }

    const std::vector<ScriptTemplate>& ApiCatalog::GetTemplates()
    {
        static const std::vector<ScriptTemplate> templates = {
            {"空のスクリプト（既定）", "空の OnStart / OnUpdate だけを持つ最小構成です", MakeDefaultScriptCode()},

            {"回転＆フローティング", "Y軸回転とサイン波による上下浮遊アニメーションを行います",
             MakeRotateAndBobScriptCode()},

            {"WASD キャラクター移動＆ジャンプ", "キーボード入力（WASD / Space）で移動と物理ジャンプを行います",
             "// UNA WASD + Physics Controller\n"
             "@editable(1.0f, 30.0f)\n"
             "float MoveSpeed = 6.0f;\n"
             "\n"
             "@editable(1.0f, 25.0f)\n"
             "float JumpImpulse = 6.5f;\n"
             "\n"
             "void OnStart()\n"
             "{\n"
             "    Debug::Log(\"Controller active on \" + self.GetName());\n"
             "}\n"
             "\n"
             "void OnUpdate(float dt)\n"
             "{\n"
             "    float2 move = Input::GetMoveInput();\n"
             "    float3 delta = float3(move.x, 0.0f, move.y) * (MoveSpeed * dt);\n"
             "    transform.Translate(delta);\n"
             "\n"
             "    if (Input::IsKeyPress(\"Space\"))\n"
             "    {\n"
             "        if (auto rb = GetComponent<Physics>())\n"
             "        {\n"
             "            rb.AddImpulse(float3(0.0f, JumpImpulse, 0.0f));\n"
             "        }\n"
             "    }\n"
             "}\n"},

            {"ライト＆マテリアル発光パルス", "Light や Material コンポーネントの強度・発光色を時間変化させます",
             "// UNA Light & Emissive Pulse\n"
             "@editable(0.1f, 20.0f)\n"
             "float PulseSpeed = 3.0f;\n"
             "\n"
             "@editable(0.0f, 50.0f)\n"
             "float BaseIntensity = 5.0f;\n"
             "\n"
             "@color\n"
             "public float4 PulseColor = float4(0.25f, 0.75f, 1.0f, 1.0f);\n"
             "\n"
             "void OnUpdate(float dt)\n"
             "{\n"
             "    float factor = 0.5f + 0.5f * Math::Sin(World::GetTime() * PulseSpeed);\n"
             "    if (auto light = GetComponent<Light>())\n"
             "    {\n"
             "        light.Color = PulseColor;\n"
             "        light.Intensity = BaseIntensity * (0.4f + factor * 1.2f);\n"
             "    }\n"
             "    if (auto mat = GetComponent<Material>())\n"
             "    {\n"
             "        mat.EmissiveColor = float3(PulseColor.r, PulseColor.g, PulseColor.b);\n"
             "        mat.EmissiveIntensity = BaseIntensity * factor;\n"
             "    }\n"
             "}\n"},

            {"ターゲット追従・周回オービット", "名前で検索した別オブジェクトの周囲を公転しながら注視します",
             "// UNA Target Orbit & LookAt\n"
             "@editable\n"
             "string TargetEntityName = \"Target\";\n"
             "\n"
             "@editable(0.5f, 50.0f)\n"
             "float OrbitRadius = 4.0f;\n"
             "\n"
             "@editable(-10.0f, 10.0f)\n"
             "float OrbitSpeed = 1.5f;\n"
             "\n"
             "@editable(-10.0f, 20.0f)\n"
             "float HeightOffset = 1.5f;\n"
             "\n"
             "float m_Angle = 0.0f;\n"
             "\n"
             "void OnUpdate(float dt)\n"
             "{\n"
             "    m_Angle += OrbitSpeed * dt;\n"
             "    float3 center = float3(0.0f, 0.0f, 0.0f);\n"
             "\n"
             "    Entity target = World::FindEntity(TargetEntityName);\n"
             "    if (target.IsValid())\n"
             "    {\n"
             "        if (auto targetTr = target.GetComponent<Transform>())\n"
             "        {\n"
             "            center = targetTr.Position;\n"
             "        }\n"
             "    }\n"
             "\n"
             "    float3 offset = float3(Math::Cos(m_Angle) * OrbitRadius, HeightOffset, Math::Sin(m_Angle) * OrbitRadius);\n"
             "    transform.Position = center + offset;\n"
             "    transform.LookAt(center);\n"
             "}\n"},
        };
        return templates;
    }
}

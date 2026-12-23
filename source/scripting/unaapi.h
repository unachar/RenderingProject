#pragma once

#include "unatypes.h"
#include <string>
#include <vector>

namespace Una
{
    enum class BuiltinFunctionId : uint16_t
    {
        None = 0,

        // Input::
        Input_IsKeyHeld_Name,
        Input_IsKeyHeld_Code,
        Input_IsKeyPress_Name,
        Input_IsKeyPress_Code,
        Input_GetAxis,
        Input_GetMoveInput,
        Input_GetMouseDelta,
        Input_IsKeyRelease_Name,
        Input_IsKeyRelease_Code,
        Input_IsMouseButtonHeld,
        Input_IsMouseButtonDown,
        Input_IsMouseButtonUp,

        // World::
        World_GetDeltaTime,
        World_GetRawDeltaTime,
        World_GetTime,
        World_GetFrameRate,
        World_FindEntity,
        World_CreateEntity,
        World_DestroyEntity,
        World_DestroyEntityDelayed,
        Camera_GetMainCamera,
        // Time::
        Time_GetDeltaTime,
        Time_GetUnscaledDeltaTime,
        Time_GetTime,
        Time_GetRealtimeSinceStartup,
        Time_GetFrameCount,

        // Math::
        Math_Sin,
        Math_Cos,
        Math_Tan,
        Math_Asin,
        Math_Acos,
        Math_Atan2,
        Math_Sqrt,
        Math_Abs,
        Math_Min,
        Math_Max,
        Math_Clamp,
        Math_Lerp,
        Math_Lerp3,
        Math_SmoothStep,
        Math_Floor,
        Math_Ceil,
        Math_Round,
        Math_Pow,
        Math_Fmod,
        Math_Dot,
        Math_Cross,
        Math_Length,
        Math_Distance,
        Math_Normalize,
        Math_Sign,
        Math_InverseLerp,
        Math_MoveTowards,
        Math_MoveTowards3,
        Math_Repeat,
        Math_PingPong,
        Math_Exp,
        Math_Log,
        Math_Atan,
        Math_DeltaAngle,
        Math_LerpAngle,
        Math_Reflect,
        Math_Angle,
        Math_ClampMagnitude,
        Math_ProjectOnPlane,
        // Random::
        Random_Value,
        Random_Range,
        Random_RangeInt,
        Random_InsideUnitSphere,
        Random_OnUnitSphere,
        Random_InsideUnitCircle,
        Random_SetSeed,
        // Physics::
        Physics_Raycast,
        Physics_RaycastMasked,
        Physics_GetHitPoint,
        Physics_GetHitNormal,
        Physics_GetHitDistance,
        Physics_GetHitEntity,
        Physics_OverlapSphere,
        Physics_LayerMask,
        Physics_GetGravity,
        Physics_SetGravity,
        // Audio::
        Audio_PlayOneShot,
        Audio_PlayOneShotVolume,
        Audio_PlayMusic,
        Audio_StopMusic,
        Audio_SetMusicVolume,
        Audio_StopAll,

        // Debug::
        Debug_Log,
        Debug_Warning,
        Debug_Error,
        Matter_Sample,

        String_FromFloat,
        Math_MinInt,
        Math_MaxInt,
        Math_ClampInt,
        Math_AbsInt,
        Math_Damp,
        Math_Remap,
        Math_PerlinNoise,
    };

    enum class BuiltinFieldId : uint16_t
    {
        None = 0,

        // Vector swizzle / components (.x .y .z .w / .r .g .b .a)
        Vector_X,
        Vector_Y,
        Vector_Z,
        Vector_W,

        // Transform
        Transform_Position,
        Transform_Rotation,
        Transform_EulerDegrees,
        Transform_Scale,

        // Physics
        Physics_UsePhysics,
        Physics_Velocity,
        Physics_AngularVelocity,
        Physics_Mass,
        Physics_Friction,
        Physics_Restitution,
        Physics_UseGravity,
        Physics_GravityFactor,

        // Light
        Light_Color,
        Light_Intensity,
        Light_Range,
        Light_Direction,
        Light_IsActive,
        Light_InnerAngle,
        Light_OuterAngle,

        // Material
        Material_BaseColor,
        Material_EmissiveColor,
        Material_EmissiveIntensity,
        Material_Metallic,
        Material_Roughness,
        Material_Alpha,
        Material_ToonOutlineWidth,
        Material_ToonOutlineColor,

        // Camera
        Camera_Position,
        Camera_Target,
        Camera_Up,
        Camera_Fov,
        Camera_NearClip,
        Camera_FarClip,
        Camera_Priority,

        // Move
        Move_Direction,
        Move_Speed,
        Move_RotationSpeed,
        Move_CanMove,

        // AnimationModel
        Animation_Speed,
        Animation_IsPlaying,
        Animation_CurrentTime,
        Animation_BlendRate,
        Animation_CurrentAnimation,

        String_Length,
        Array_Length,
    };

    enum class BuiltinMethodId : uint16_t
    {
        None = 0,

        // Vector methods
        Vector_Length,
        Vector_LengthSquared,
        Vector_Normalized,

        // Entity methods
        Entity_IsValid,
        Entity_GetID,
        Entity_GetName,
        Entity_SetName,
        Entity_GetParent,
        Entity_SetParent,
        Entity_GetChildCount,
        Entity_GetChild,
        Entity_FindChild,
        Entity_Destroy,
        Entity_DestroyDelayed,

        // Transform methods
        Transform_Translate,
        Transform_Rotate,
        Transform_RotateDegrees,
        Transform_LookAt,
        Transform_Forward,
        Transform_Right,
        Transform_Up,
        Transform_TransformPoint,
        Transform_TransformDirection,
        Transform_InverseTransformPoint,
        Transform_InverseTransformDirection,

        // Physics methods
        Physics_SetVelocity,
        Physics_SetAngularVelocity,
        Physics_AddImpulse,
        Physics_AddForce,

        // AnimationModel methods
        Animation_Play,
        Animation_Stop,

        // String methods. Positions and lengths count characters, not UTF-8 bytes.
        String_Contains,
        String_StartsWith,
        String_EndsWith,
        String_IndexOf,
        String_Substring,
        String_SubstringLength,
        String_ToUpper,
        String_ToLower,
        String_Trim,
        String_Replace,
        String_Split,
        String_ToInt,
        String_ToFloat,

        // Array methods, shared by every element type
        Array_Add,
        Array_Insert,
        Array_RemoveAt,
        Array_Remove,
        Array_Pop,
        Array_Clear,
        Array_Resize,
        Array_Contains,
        Array_IndexOf,
        Array_Reverse,
        Array_Sort,
        Array_Copy,
        Array_Join,
    };

    struct StaticFunctionSignature
    {
        BuiltinFunctionId Id = BuiltinFunctionId::None;
        std::string NamespaceName;
        std::string FunctionName;
        ValueType ReturnType = ValueType::Void;
        std::vector<ValueType> ParameterTypes;
        bool AcceptsAnySingleArgument = false;
        std::string DisplaySignature;
        std::string Description;
    };

    struct StaticConstantSignature
    {
        std::string NamespaceName;
        std::string ConstantName;
        Value ValueData{};
        std::string DisplaySignature;
        std::string Description;
    };

    struct MemberFieldSignature
    {
        BuiltinFieldId Id = BuiltinFieldId::None;
        ValueType OwnerType = ValueType::Void;
        std::string FieldName;
        ValueType FieldType = ValueType::Float;
        bool IsReadOnly = false;
        std::string Description;
    };

    struct MemberMethodSignature
    {
        BuiltinMethodId Id = BuiltinMethodId::None;
        ValueType OwnerType = ValueType::Void;
        std::string MethodName;
        ValueType ReturnType = ValueType::Void;
        std::vector<ValueType> ParameterTypes;
        std::string DisplaySignature;
        std::string Description;
    };

    enum class CompletionKind : uint8_t
    {
        Keyword = 0,
        Type,
        Component,
        Namespace,
        Function,
        Method,
        Field,
        Constant,
        Variable,
        Attribute,
    };

    struct CompletionItem
    {
        CompletionKind Kind = CompletionKind::Keyword;
        std::string Label;
        std::string InsertText;
        std::string Detail;
        std::string Description;
    };

    struct ScriptTemplate
    {
        std::string Title;
        std::string Description;
        std::string Code;
    };

    class ApiCatalog
    {
      public:
        static const std::vector<StaticFunctionSignature>& GetStaticFunctions();
        static const std::vector<StaticConstantSignature>& GetStaticConstants();
        static const std::vector<MemberFieldSignature>& GetMemberFields();
        static const std::vector<MemberMethodSignature>& GetMemberMethods();
        static const std::vector<CompletionItem>& GetGlobalCompletions();
        static const std::vector<CompletionItem>& GetComponentTypeCompletions();
        static const std::vector<ScriptTemplate>& GetTemplates();

        static const StaticConstantSignature* FindStaticConstant(const std::string& namespaceName,
                                                                 const std::string& constantName);

        static std::vector<const StaticFunctionSignature*> FindStaticFunctions(const std::string& namespaceName,
                                                                               const std::string& functionName);

        static const MemberFieldSignature* FindMemberField(ValueType ownerType, const std::string& fieldName);

        static std::vector<const MemberMethodSignature*> FindMemberMethods(ValueType ownerType,
                                                                           const std::string& methodName);

        static std::vector<CompletionItem> GetNamespaceCompletions(const std::string& namespaceName);
        static std::vector<CompletionItem> GetMemberCompletions(ValueType ownerType);
        static bool IsKnownNamespace(const std::string& name);

        static int ResolveVirtualKeyFromName(const std::string& keyName);
        static std::string MakeDefaultScriptCode();
    };
}

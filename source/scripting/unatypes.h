#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <DirectXMath.h>

namespace Una
{
    enum class ValueType : uint8_t
    {
        Void = 0,
        Bool,
        Int,
        Float,
        Float2,
        Float3,
        Float4,
        String,
        Entity,
        Transform,
        Physics,
        Light,
        Material,
        Camera,
        Move,
        AnimationModel,

        // Arrays keep the order of Bool..Entity: element type = array type - BoolArray + Bool.
        BoolArray,
        IntArray,
        FloatArray,
        Float2Array,
        Float3Array,
        Float4Array,
        StringArray,
        EntityArray,
    };

    inline bool IsArrayType(ValueType type)
    {
        return type >= ValueType::BoolArray && type <= ValueType::EntityArray;
    }

    inline ValueType ArrayElementType(ValueType arrayType)
    {
        return static_cast<ValueType>(static_cast<int>(arrayType) - static_cast<int>(ValueType::BoolArray) +
                                      static_cast<int>(ValueType::Bool));
    }

    // Void if the element type cannot be stored in an array (component handles, nested arrays).
    inline ValueType ArrayTypeOf(ValueType elementType)
    {
        if (elementType < ValueType::Bool || elementType > ValueType::Entity)
        {
            return ValueType::Void;
        }
        return static_cast<ValueType>(static_cast<int>(elementType) - static_cast<int>(ValueType::Bool) +
                                      static_cast<int>(ValueType::BoolArray));
    }

    struct Value
    {
        ValueType Type = ValueType::Void;
        bool BoolValue = false;
        int32_t IntValue = 0;
        uint32_t EntityValue = UINT32_MAX;
        float VectorValue[4] = {0.0f, 0.0f, 0.0f, 0.0f};

        static Value MakeVoid()
        {
            Value result{};
            result.Type = ValueType::Void;
            return result;
        }

        static Value MakeBool(bool value)
        {
            Value result{};
            result.Type = ValueType::Bool;
            result.BoolValue = value;
            return result;
        }

        static Value MakeInt(int32_t value)
        {
            Value result{};
            result.Type = ValueType::Int;
            result.IntValue = value;
            return result;
        }

        static Value MakeFloat(float value)
        {
            Value result{};
            result.Type = ValueType::Float;
            result.VectorValue[0] = value;
            return result;
        }

        static Value MakeFloat2(float x, float y)
        {
            Value result{};
            result.Type = ValueType::Float2;
            result.VectorValue[0] = x;
            result.VectorValue[1] = y;
            return result;
        }

        static Value MakeFloat3(float x, float y, float z)
        {
            Value result{};
            result.Type = ValueType::Float3;
            result.VectorValue[0] = x;
            result.VectorValue[1] = y;
            result.VectorValue[2] = z;
            return result;
        }

        static Value MakeFloat4(float x, float y, float z, float w)
        {
            Value result{};
            result.Type = ValueType::Float4;
            result.VectorValue[0] = x;
            result.VectorValue[1] = y;
            result.VectorValue[2] = z;
            result.VectorValue[3] = w;
            return result;
        }

        static Value MakeStringIndex(int32_t poolIndex)
        {
            Value result{};
            result.Type = ValueType::String;
            result.IntValue = poolIndex;
            return result;
        }

        // Arrays are references. Handles are 1-based; 0 is an array that was never created.
        static Value MakeArray(ValueType arrayType, int32_t handle)
        {
            Value result{};
            result.Type = arrayType;
            result.IntValue = handle;
            return result;
        }

        static Value MakeEntity(uint32_t entityId)
        {
            Value result{};
            result.Type = ValueType::Entity;
            result.EntityValue = entityId;
            if (entityId != UINT32_MAX)
            {
                result.IntValue = 1;
            }
            return result;
        }

        static Value MakeComponentHandle(ValueType componentType, uint32_t entityId, bool isValid)
        {
            Value result{};
            result.Type = componentType;
            result.EntityValue = entityId;
            if (isValid && entityId != UINT32_MAX)
            {
                result.IntValue = 1;
            }
            else
            {
                result.IntValue = 0;
            }
            return result;
        }
    };

    struct Diagnostic
    {
        int Line = 1;
        int Column = 1;
        bool IsWarning = false;
        std::string Message;
    };

    struct EditablePropertyInfo
    {
        std::string Header;
        std::string Name;
        ValueType Type = ValueType::Float;
        uint16_t GlobalSlot = 0;
        Value DefaultValue{};
        std::string DefaultString;
        bool HasRange = false;
        float MinValue = 0.0f;
        float MaxValue = 1.0f;
        bool IsColor = false;
        // Set for a variable declared with an enum type: names and values for a drop-down list.
        std::vector<std::pair<std::string, int32_t>> EnumMembers;
    };

    struct SerializedPropertyValue
    {
        std::string Name;
        ValueType Type = ValueType::Float;
        bool BoolValue = false;
        int32_t IntValue = 0;
        uint32_t EntityValue = UINT32_MAX;
        DirectX::XMFLOAT4 VectorValue = {0.0f, 0.0f, 0.0f, 0.0f};
        std::string StringValue;
    };

    inline bool IsVectorType(ValueType type)
    {
        return type == ValueType::Float2 || type == ValueType::Float3 || type == ValueType::Float4;
    }

    inline int GetVectorDimension(ValueType type)
    {
        switch (type)
        {
            case ValueType::Float2:
                return 2;

            case ValueType::Float3:
                return 3;

            case ValueType::Float4:
                return 4;

            default:
                return 0;
        }
    }

    inline bool IsNumericType(ValueType type)
    {
        return type == ValueType::Int || type == ValueType::Float;
    }

    inline bool IsComponentHandleType(ValueType type)
    {
        switch (type)
        {
            case ValueType::Transform:
            case ValueType::Physics:
            case ValueType::Light:
            case ValueType::Material:
            case ValueType::Camera:
            case ValueType::Move:
            case ValueType::AnimationModel:
                return true;

            default:
                return false;
        }
    }

    inline bool IsHandleType(ValueType type)
    {
        return type == ValueType::Entity || IsComponentHandleType(type);
    }

    const char* GetValueTypeName(ValueType type);
    bool TryParseValueType(const std::string& typeName, ValueType& outType);
    bool TryParseComponentType(const std::string& typeName, ValueType& outComponentType);
}

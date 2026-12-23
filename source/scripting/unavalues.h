#pragma once
// Strings and arrays for the UNA VM. Does not depend on the ECS or any engine system.
#include "unavm.h"

namespace Una::Values
{
    constexpr size_t kMaxArrayElements = 1000000; // One array
    constexpr size_t kMaxTotalElements = 4000000; // All arrays created by one script instance

    // The value before a global variable is initialized: 0, "", null or an empty array.
    Value DefaultValue(ValueType type);

    // Returns 0 and sets `error` when the limits are exceeded.
    int32_t NewArray(ScriptRuntimeInstance& instance, ValueType arrayType, const Value* items, size_t count,
                     std::string& error);
    int32_t NewSizedArray(ScriptRuntimeInstance& instance, ValueType arrayType, int32_t count, std::string& error);
    ScriptArray* FindArray(ScriptRuntimeInstance& instance, const Value& array);
    const ScriptArray* FindArray(const ScriptRuntimeInstance& instance, const Value& array);
    // Null and `error` when the array does not exist or the index is outside it.
    Value* Element(ScriptRuntimeInstance& instance, const Value& array, const Value& index, std::string& error);

    // Drops arrays that no global, coroutine or paused frame refers to. Only call between script calls:
    // the running stack is not searched.
    void CollectArrays(ScriptRuntimeInstance& instance);

    // String_* and Array_* methods. args points at the first argument.
    bool IsValueMethod(BuiltinMethodId id);
    bool CallMethod(ScriptRuntimeInstance& instance, BuiltinMethodId id, const Value& receiver, const Value* args,
                    Value& result, bool& hasResult, std::string& error);
    bool ReadLength(const ScriptRuntimeInstance& instance, const Value& owner, Value& result);

    // Carries values over to a recompiled script. Variables that shared an array still share it afterwards.
    class Transfer
    {
      public:
        Transfer(std::vector<std::string> strings, std::vector<ScriptArray> arrays)
            : m_Strings(std::move(strings)), m_Arrays(std::move(arrays)), m_Moved(m_Arrays.size(), 0)
        {
        }
        // False if the value cannot be kept.
        bool Move(Value& value, ScriptRuntimeInstance& target);

      private:
        std::vector<std::string> m_Strings;
        std::vector<ScriptArray> m_Arrays;
        std::vector<int32_t> m_Moved;
    };

    std::string FormatFloat(float value, int32_t digits);
    // Smooth 2D gradient noise in -1..1, repeating every 256 units.
    float PerlinNoise(float x, float y);
}

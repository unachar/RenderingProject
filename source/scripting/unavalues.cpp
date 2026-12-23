#include "pch.h"
#include "unavalues.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace Una::Values
{
    namespace
    {
        const std::string& Text(const ScriptRuntimeInstance& instance, const Value& value)
        {
            static const std::string empty;
            const auto index = static_cast<size_t>(value.IntValue);
            return value.IntValue >= 0 && index < instance.StringPool.size() ? instance.StringPool[index] : empty;
        }

        Value MakeText(ScriptRuntimeInstance& instance, std::string text)
        {
            instance.StringPool.push_back(std::move(text));
            return Value::MakeStringIndex(static_cast<int32_t>(instance.StringPool.size() - 1));
        }

        bool IsContinuation(char byte)
        {
            return (static_cast<unsigned char>(byte) & 0xc0) == 0x80;
        }

        int32_t CountCharacters(std::string_view text)
        {
            return static_cast<int32_t>(std::count_if(text.begin(), text.end(), [](char c) { return !IsContinuation(c); }));
        }

        // Byte offset of a character, clamped to the text.
        size_t CharacterOffset(std::string_view text, int32_t character)
        {
            size_t offset = 0;
            while (offset < text.size() && character > 0)
            {
                ++offset;
                while (offset < text.size() && IsContinuation(text[offset]))
                {
                    ++offset;
                }
                --character;
            }
            return offset;
        }

        std::string MapAscii(std::string text, char first, char last, int shift)
        {
            for (char& c : text)
            {
                if (c >= first && c <= last)
                {
                    c = static_cast<char>(c + shift);
                }
            }
            return text;
        }

        std::string_view Trimmed(std::string_view text)
        {
            constexpr std::string_view spaces = " \t\r\n";
            const size_t begin = text.find_first_not_of(spaces);
            return begin == std::string_view::npos ? std::string_view()
                                                   : text.substr(begin, text.find_last_not_of(spaces) - begin + 1);
        }

        bool Same(const ScriptRuntimeInstance& instance, const Value& a, const Value& b)
        {
            switch (a.Type)
            {
                case ValueType::Bool:
                    return a.BoolValue == b.BoolValue;
                case ValueType::Int:
                    return a.IntValue == b.IntValue;
                case ValueType::String:
                    return Text(instance, a) == Text(instance, b);
                case ValueType::Entity:
                    return a.EntityValue == b.EntityValue;
                default: {
                    const int count = IsVectorType(a.Type) ? GetVectorDimension(a.Type) : 1;
                    return std::equal(a.VectorValue, a.VectorValue + count, b.VectorValue);
                }
            }
        }

        int32_t IndexOf(const ScriptRuntimeInstance& instance, const std::vector<Value>& items, const Value& wanted)
        {
            const auto found = std::find_if(items.begin(), items.end(),
                                            [&](const Value& item) { return Same(instance, item, wanted); });
            return found == items.end() ? -1 : static_cast<int32_t>(found - items.begin());
        }

        bool Reserve(ScriptRuntimeInstance& instance, size_t current, size_t wanted, std::string& error)
        {
            const size_t added = wanted > current ? wanted - current : 0;
            if (wanted > kMaxArrayElements || instance.ArrayElements + added > kMaxTotalElements)
            {
                error = "配列が大きすぎます（1つの配列は " + std::to_string(kMaxArrayElements) + " 要素まで）";
                return false;
            }
            instance.ArrayElements += added;
            instance.ArrayElements -= current > wanted ? current - wanted : 0;
            return true;
        }

        std::string OutOfRange(int32_t index, size_t size)
        {
            return "配列の範囲外です（添字: " + std::to_string(index) + ", 要素数: " + std::to_string(size) + "）";
        }

        bool CallStringMethod(ScriptRuntimeInstance& instance, BuiltinMethodId id, const Value& receiver,
                              const Value* args, Value& result, std::string& error)
        {
            const std::string text = Text(instance, receiver); // The pool may grow below.
            switch (id)
            {
                case BuiltinMethodId::String_Contains:
                    result = Value::MakeBool(text.find(Text(instance, args[0])) != std::string::npos);
                    return true;
                case BuiltinMethodId::String_StartsWith:
                    result = Value::MakeBool(text.starts_with(Text(instance, args[0])));
                    return true;
                case BuiltinMethodId::String_EndsWith:
                    result = Value::MakeBool(text.ends_with(Text(instance, args[0])));
                    return true;
                case BuiltinMethodId::String_IndexOf: {
                    const size_t found = text.find(Text(instance, args[0]));
                    result = Value::MakeInt(found == std::string::npos
                                                ? -1
                                                : CountCharacters(std::string_view(text).substr(0, found)));
                    return true;
                }
                case BuiltinMethodId::String_Substring:
                case BuiltinMethodId::String_SubstringLength: {
                    const int32_t start = args[0].IntValue;
                    const int32_t length = id == BuiltinMethodId::String_Substring ? INT32_MAX : args[1].IntValue;
                    if (start < 0 || length < 0)
                    {
                        error = "Substring の位置と長さには 0 以上を指定してください";
                        return false;
                    }
                    const size_t begin = CharacterOffset(text, start);
                    const std::string_view rest = std::string_view(text).substr(begin);
                    result = MakeText(instance, std::string(rest.substr(0, CharacterOffset(rest, length))));
                    return true;
                }
                case BuiltinMethodId::String_ToUpper:
                    result = MakeText(instance, MapAscii(text, 'a', 'z', 'A' - 'a'));
                    return true;
                case BuiltinMethodId::String_ToLower:
                    result = MakeText(instance, MapAscii(text, 'A', 'Z', 'a' - 'A'));
                    return true;
                case BuiltinMethodId::String_Trim:
                    result = MakeText(instance, std::string(Trimmed(text)));
                    return true;
                case BuiltinMethodId::String_Replace: {
                    const std::string from = Text(instance, args[0]);
                    const std::string to = Text(instance, args[1]);
                    std::string replaced;
                    size_t position = 0;
                    while (!from.empty())
                    {
                        const size_t found = text.find(from, position);
                        if (found == std::string::npos)
                        {
                            break;
                        }
                        replaced.append(text, position, found - position).append(to);
                        position = found + from.size();
                    }
                    result = MakeText(instance, replaced.append(text, position));
                    return true;
                }
                case BuiltinMethodId::String_Split: {
                    const std::string separator = Text(instance, args[0]);
                    std::vector<Value> parts;
                    size_t position = 0;
                    while (true)
                    {
                        const size_t found = separator.empty() ? std::string::npos : text.find(separator, position);
                        parts.push_back(MakeText(instance, text.substr(position, found - position)));
                        if (found == std::string::npos)
                        {
                            break;
                        }
                        position = found + separator.size();
                    }
                    const int32_t handle =
                        NewArray(instance, ValueType::StringArray, parts.data(), parts.size(), error);
                    result = Value::MakeArray(ValueType::StringArray, handle);
                    return handle != 0;
                }
                case BuiltinMethodId::String_ToInt: {
                    std::string_view digits = Trimmed(text);
                    digits.remove_prefix(digits.starts_with('+') ? 1 : 0);
                    int32_t number = 0;
                    std::from_chars(digits.data(), digits.data() + digits.size(), number);
                    result = Value::MakeInt(number);
                    return true;
                }
                case BuiltinMethodId::String_ToFloat: {
                    std::string_view digits = Trimmed(text);
                    digits.remove_prefix(digits.starts_with('+') ? 1 : 0);
                    float number = 0.0f;
                    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), number);
                    result = Value::MakeFloat(parsed.ec == std::errc{} && std::isfinite(number) ? number : 0.0f);
                    return true;
                }
                default:
                    return false;
            }
        }
    }

    Value DefaultValue(ValueType type)
    {
        Value value{};
        value.Type = type; // Zero, string 0 (always ""), an invalid entity or handle, array 0.
        return value;
    }

    int32_t NewArray(ScriptRuntimeInstance& instance, ValueType arrayType, const Value* items, size_t count,
                     std::string& error)
    {
        if (!Reserve(instance, 0, count, error))
        {
            return 0;
        }
        instance.Arrays.push_back({arrayType, std::vector<Value>(items, items + count)});
        return static_cast<int32_t>(instance.Arrays.size());
    }

    int32_t NewSizedArray(ScriptRuntimeInstance& instance, ValueType arrayType, int32_t count, std::string& error)
    {
        if (count < 0)
        {
            error = "配列の長さには 0 以上を指定してください（指定値: " + std::to_string(count) + "）";
            return 0;
        }
        if (!Reserve(instance, 0, static_cast<size_t>(count), error))
        {
            return 0;
        }
        instance.Arrays.push_back(
            {arrayType, std::vector<Value>(static_cast<size_t>(count), DefaultValue(ArrayElementType(arrayType)))});
        return static_cast<int32_t>(instance.Arrays.size());
    }

    ScriptArray* FindArray(ScriptRuntimeInstance& instance, const Value& array)
    {
        const auto index = static_cast<size_t>(array.IntValue) - 1;
        return array.IntValue > 0 && index < instance.Arrays.size() ? &instance.Arrays[index] : nullptr;
    }

    const ScriptArray* FindArray(const ScriptRuntimeInstance& instance, const Value& array)
    {
        return FindArray(const_cast<ScriptRuntimeInstance&>(instance), array);
    }

    Value* Element(ScriptRuntimeInstance& instance, const Value& array, const Value& index, std::string& error)
    {
        ScriptArray* target = FindArray(instance, array);
        const size_t size = target ? target->Items.size() : 0;
        if (index.IntValue < 0 || static_cast<size_t>(index.IntValue) >= size)
        {
            error = OutOfRange(index.IntValue, size);
            return nullptr;
        }
        return &target->Items[static_cast<size_t>(index.IntValue)];
    }

    void CollectArrays(ScriptRuntimeInstance& instance)
    {
        if (instance.Arrays.size() <= instance.ArrayCollectThreshold && instance.ArrayElements <= kMaxTotalElements / 4)
        {
            return;
        }
        std::vector<int32_t> moved(instance.Arrays.size(), 0);
        std::vector<ScriptArray> kept;
        const auto keep = [&](std::vector<Value>& values) {
            for (Value& value : values)
            {
                if (!IsArrayType(value.Type) || !FindArray(instance, value))
                {
                    continue;
                }
                int32_t& handle = moved[static_cast<size_t>(value.IntValue) - 1];
                if (handle == 0)
                {
                    kept.push_back(std::move(instance.Arrays[static_cast<size_t>(value.IntValue) - 1]));
                    handle = static_cast<int32_t>(kept.size());
                }
                value.IntValue = handle;
            }
        };
        keep(instance.Globals);
        keep(instance.DebugFrame.Values);
        for (auto& task : instance.Tasks)
        {
            keep(task.Values);
        }
        instance.Arrays = std::move(kept);
        instance.ArrayElements = 0;
        for (const auto& array : instance.Arrays)
        {
            instance.ArrayElements += array.Items.size();
        }
        instance.ArrayCollectThreshold = (std::max)(size_t{64}, instance.Arrays.size() * 2);
    }

    bool IsValueMethod(BuiltinMethodId id)
    {
        return id >= BuiltinMethodId::String_Contains && id <= BuiltinMethodId::Array_Join;
    }

    bool CallMethod(ScriptRuntimeInstance& instance, BuiltinMethodId id, const Value& receiver, const Value* args,
                    Value& result, bool& hasResult, std::string& error)
    {
        if (id < BuiltinMethodId::Array_Add)
        {
            hasResult = true;
            return CallStringMethod(instance, id, receiver, args, result, error);
        }

        ScriptArray* array = FindArray(instance, receiver);
        if (!array)
        {
            error = "初期化されていない配列です";
            return false;
        }
        auto& items = array->Items;
        const auto inRange = [&](int32_t index, size_t limit) {
            if (index >= 0 && static_cast<size_t>(index) < limit)
            {
                return true;
            }
            error = OutOfRange(index, items.size());
            return false;
        };
        hasResult = false;
        switch (id)
        {
            case BuiltinMethodId::Array_Add:
                if (!Reserve(instance, items.size(), items.size() + 1, error))
                {
                    return false;
                }
                items.push_back(args[0]);
                return true;
            case BuiltinMethodId::Array_Insert:
                if (!inRange(args[0].IntValue, items.size() + 1) ||
                    !Reserve(instance, items.size(), items.size() + 1, error))
                {
                    return false;
                }
                items.insert(items.begin() + args[0].IntValue, args[1]);
                return true;
            case BuiltinMethodId::Array_RemoveAt:
                if (!inRange(args[0].IntValue, items.size()))
                {
                    return false;
                }
                items.erase(items.begin() + args[0].IntValue);
                --instance.ArrayElements;
                return true;
            case BuiltinMethodId::Array_Remove: {
                const int32_t index = IndexOf(instance, items, args[0]);
                if (index >= 0)
                {
                    items.erase(items.begin() + index);
                    --instance.ArrayElements;
                }
                result = Value::MakeBool(index >= 0);
                hasResult = true;
                return true;
            }
            case BuiltinMethodId::Array_Pop:
                if (items.empty())
                {
                    error = "空の配列から Pop() はできません";
                    return false;
                }
                result = items.back();
                hasResult = true;
                items.pop_back();
                --instance.ArrayElements;
                return true;
            case BuiltinMethodId::Array_Clear:
                instance.ArrayElements -= items.size();
                items.clear();
                return true;
            case BuiltinMethodId::Array_Resize:
                if (args[0].IntValue < 0)
                {
                    error = "Resize の長さには 0 以上を指定してください";
                    return false;
                }
                if (!Reserve(instance, items.size(), static_cast<size_t>(args[0].IntValue), error))
                {
                    return false;
                }
                items.resize(static_cast<size_t>(args[0].IntValue), DefaultValue(ArrayElementType(array->Type)));
                return true;
            case BuiltinMethodId::Array_Contains:
                result = Value::MakeBool(IndexOf(instance, items, args[0]) >= 0);
                hasResult = true;
                return true;
            case BuiltinMethodId::Array_IndexOf:
                result = Value::MakeInt(IndexOf(instance, items, args[0]));
                hasResult = true;
                return true;
            case BuiltinMethodId::Array_Reverse:
                std::reverse(items.begin(), items.end());
                return true;
            case BuiltinMethodId::Array_Sort:
                std::stable_sort(items.begin(), items.end(), [&](const Value& a, const Value& b) {
                    if (a.Type == ValueType::Int)
                    {
                        return a.IntValue < b.IntValue;
                    }
                    if (a.Type == ValueType::String)
                    {
                        return Text(instance, a) < Text(instance, b);
                    }
                    // NaN goes last so that the comparison stays a strict weak ordering.
                    const float x = a.VectorValue[0], y = b.VectorValue[0];
                    return std::isnan(x) ? false : std::isnan(y) || x < y;
                });
                return true;
            case BuiltinMethodId::Array_Copy: {
                const ValueType type = array->Type;
                const std::vector<Value> copy = items; // NewArray may move the array list.
                const int32_t handle = NewArray(instance, type, copy.data(), copy.size(), error);
                result = Value::MakeArray(type, handle);
                hasResult = true;
                return handle != 0;
            }
            case BuiltinMethodId::Array_Join: {
                const std::string separator = Text(instance, args[0]);
                std::string joined;
                for (size_t i = 0; i < items.size(); ++i)
                {
                    joined += (i ? separator : std::string()) +
                              (items[i].Type == ValueType::String
                                   ? Text(instance, items[i])
                                   : VirtualMachine::FormatValueToString(instance, items[i]));
                }
                result = MakeText(instance, std::move(joined));
                hasResult = true;
                return true;
            }
            default:
                error = "未対応の配列操作です";
                return false;
        }
    }

    bool ReadLength(const ScriptRuntimeInstance& instance, const Value& owner, Value& result)
    {
        if (owner.Type == ValueType::String)
        {
            result = Value::MakeInt(CountCharacters(Text(instance, owner)));
            return true;
        }
        if (IsArrayType(owner.Type))
        {
            const ScriptArray* array = FindArray(instance, owner);
            result = Value::MakeInt(array ? static_cast<int32_t>(array->Items.size()) : 0);
            return true;
        }
        return false;
    }

    bool Transfer::Move(Value& value, ScriptRuntimeInstance& target)
    {
        if (value.Type == ValueType::String)
        {
            const auto index = static_cast<size_t>(value.IntValue);
            if (index >= m_Strings.size())
            {
                return false;
            }
            value = MakeText(target, m_Strings[index]);
        }
        else if (IsArrayType(value.Type))
        {
            const auto index = static_cast<size_t>(value.IntValue) - 1;
            if (value.IntValue <= 0 || index >= m_Arrays.size())
            {
                return false;
            }
            if (m_Moved[index] == 0)
            {
                std::vector<Value> items = std::move(m_Arrays[index].Items);
                std::erase_if(items, [&](Value& item) { return !Move(item, target); });
                std::string error;
                const int32_t handle = NewArray(target, value.Type, items.data(), items.size(), error);
                if (handle == 0)
                {
                    return false;
                }
                m_Moved[index] = handle;
            }
            value.IntValue = m_Moved[index];
        }
        return true;
    }

    std::string FormatFloat(float value, int32_t digits)
    {
        char buffer[64]{};
        std::snprintf(buffer, sizeof(buffer), "%.*f", std::clamp(digits, 0, 9), static_cast<double>(value));
        return buffer;
    }

    float PerlinNoise(float x, float y)
    {
        if (!std::isfinite(x) || !std::isfinite(y))
        {
            return 0.0f;
        }
        const float cellX = std::floor(x), cellY = std::floor(y);
        const float fx = x - cellX, fy = y - cellY;
        const auto lattice = [](float value) { return static_cast<uint32_t>(static_cast<int32_t>(std::fmod(value, 256.0f)) & 255); };
        const uint32_t ix = lattice(cellX), iy = lattice(cellY);
        const auto gradient = [](uint32_t cx, uint32_t cy, float dx, float dy) {
            uint32_t hash = ((cx & 255u) * 374761393u + (cy & 255u) * 668265263u) ^ 0x5bd1e995u;
            hash = (hash ^ (hash >> 13)) * 1274126177u;
            hash ^= hash >> 16;
            constexpr float diagonal = 0.70710678f;
            constexpr float directions[8][2] = {{1, 0},        {-1, 0},        {0, 1},         {0, -1},
                                                {diagonal, diagonal},  {-diagonal, diagonal},
                                                {diagonal, -diagonal}, {-diagonal, -diagonal}};
            const auto& direction = directions[hash & 7u];
            return direction[0] * dx + direction[1] * dy;
        };
        const auto fade = [](float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); };
        const float u = fade(fx), v = fade(fy);
        const float bottom = std::lerp(gradient(ix, iy, fx, fy), gradient(ix + 1, iy, fx - 1.0f, fy), u);
        const float top = std::lerp(gradient(ix, iy + 1, fx, fy - 1.0f), gradient(ix + 1, iy + 1, fx - 1.0f, fy - 1.0f), u);
        return std::clamp(std::lerp(bottom, top, v) * 1.41421356f, -1.0f, 1.0f);
    }
}

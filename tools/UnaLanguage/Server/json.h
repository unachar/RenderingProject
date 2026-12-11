#pragma once
// LSP（JSON-RPC）の読み書きに必要な分だけを持つ、小さな JSON 値クラス。
// 文字列は UTF-8 のまま保持する。
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Json
{
    class Value
    {
      public:
        enum class Kind
        {
            Null,
            Bool,
            Number,
            String,
            Array,
            Object,
        };

        Value() = default;
        Value(std::nullptr_t) {}
        Value(bool value) : m_Kind(Kind::Bool), m_Bool(value) {}
        Value(int value) : m_Kind(Kind::Number), m_Number(value) {}
        Value(int64_t value) : m_Kind(Kind::Number), m_Number(static_cast<double>(value)) {}
        Value(size_t value) : m_Kind(Kind::Number), m_Number(static_cast<double>(value)) {}
        Value(double value) : m_Kind(Kind::Number), m_Number(value) {}
        Value(const char* value) : m_Kind(Kind::String), m_String(value) {}
        Value(std::string value) : m_Kind(Kind::String), m_String(std::move(value)) {}

        static Value MakeArray();
        static Value MakeObject();

        Kind GetKind() const { return m_Kind; }
        bool IsNull() const { return m_Kind == Kind::Null; }
        bool IsString() const { return m_Kind == Kind::String; }
        bool IsNumber() const { return m_Kind == Kind::Number; }
        bool IsObject() const { return m_Kind == Kind::Object; }
        bool IsArray() const { return m_Kind == Kind::Array; }

        // 型が違うときは既定値を返す（LSP の省略可能フィールドを扱いやすくするため）
        bool AsBool(bool fallback = false) const;
        double AsNumber(double fallback = 0.0) const;
        int AsInt(int fallback = 0) const;
        const std::string& AsString() const;

        // オブジェクト：存在しないキーは Null を返す
        const Value& operator[](const std::string& key) const;
        bool Has(const std::string& key) const;
        Value& Set(const std::string& key, Value value);

        // 配列
        const std::vector<Value>& Items() const { return m_Array; }
        Value& Push(Value value);

        std::string Serialize() const;

        // 解析に失敗したら false（outValue は不定）
        static bool Parse(const std::string& text, Value& outValue);

      private:
        void SerializeTo(std::string& out) const;

        Kind m_Kind = Kind::Null;
        bool m_Bool = false;
        double m_Number = 0.0;
        std::string m_String;
        std::vector<Value> m_Array;
        // 出力順を安定させるため std::map を使う（LSP ではキー順は意味を持たない）
        std::map<std::string, Value> m_Object;
    };
} // namespace Json

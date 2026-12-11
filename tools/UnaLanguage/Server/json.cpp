#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace Json
{
    namespace
    {
        const Value g_NullValue;
        const std::string g_EmptyString;

        void AppendUtf8(std::string& out, uint32_t codePoint)
        {
            if (codePoint < 0x80)
            {
                out.push_back(static_cast<char>(codePoint));
            }
            else if (codePoint < 0x800)
            {
                out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
                out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
            }
            else if (codePoint < 0x10000)
            {
                out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
                out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
            }
            else
            {
                out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
                out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
            }
        }

        // text[index] から始まる正しい UTF-8 の 1 文字のバイト数。不正なら 0
        size_t ValidUtf8SequenceLength(const std::string& text, size_t index)
        {
            const unsigned char lead = static_cast<unsigned char>(text[index]);
            size_t length = 0;
            if ((lead >> 5) == 0x6)
            {
                length = 2;
            }
            else if ((lead >> 4) == 0xE)
            {
                length = 3;
            }
            else if ((lead >> 3) == 0x1E)
            {
                length = 4;
            }
            if (length == 0 || index + length > text.size())
            {
                return 0;
            }
            for (size_t i = 1; i < length; ++i)
            {
                if ((static_cast<unsigned char>(text[index + i]) >> 6) != 0x2)
                {
                    return 0;
                }
            }
            return length;
        }

        void AppendEscapedString(std::string& out, const std::string& text)
        {
            out.push_back('"');
            for (size_t index = 0; index < text.size(); ++index)
            {
                const unsigned char ch = static_cast<unsigned char>(text[index]);
                if (ch >= 0x80)
                {
                    // UTF-8 のマルチバイト文字はそのまま出力し、壊れたバイトは U+FFFD に置き換える
                    // （JSON 全体が不正になってクライアントが読めなくなるのを防ぐ）
                    const size_t length = ValidUtf8SequenceLength(text, index);
                    if (length == 0)
                    {
                        out += "\xEF\xBF\xBD";
                    }
                    else
                    {
                        out.append(text, index, length);
                        index += length - 1;
                    }
                    continue;
                }
                switch (ch)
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
                        if (ch < 0x20)
                        {
                            char buffer[8];
                            std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                            out += buffer;
                        }
                        else
                        {
                            out.push_back(static_cast<char>(ch));
                        }
                        break;
                }
            }
            out.push_back('"');
        }

        class Parser
        {
          public:
            explicit Parser(const std::string& text) : m_Text(text) {}

            bool ParseDocument(Value& outValue)
            {
                if (!ParseValue(outValue))
                {
                    return false;
                }
                SkipWhitespace();
                return m_Pos == m_Text.size();
            }

          private:
            void SkipWhitespace()
            {
                while (m_Pos < m_Text.size())
                {
                    const char ch = m_Text[m_Pos];
                    if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
                    {
                        break;
                    }
                    ++m_Pos;
                }
            }

            bool ConsumeLiteral(const char* literal)
            {
                const std::string expected(literal);
                if (m_Text.compare(m_Pos, expected.size(), expected) != 0)
                {
                    return false;
                }
                m_Pos += expected.size();
                return true;
            }

            bool ParseValue(Value& outValue)
            {
                SkipWhitespace();
                if (m_Pos >= m_Text.size())
                {
                    return false;
                }

                const char ch = m_Text[m_Pos];
                if (ch == '{')
                {
                    return ParseObject(outValue);
                }
                if (ch == '[')
                {
                    return ParseArray(outValue);
                }
                if (ch == '"')
                {
                    std::string text;
                    if (!ParseString(text))
                    {
                        return false;
                    }
                    outValue = Value(std::move(text));
                    return true;
                }
                if (ConsumeLiteral("true"))
                {
                    outValue = Value(true);
                    return true;
                }
                if (ConsumeLiteral("false"))
                {
                    outValue = Value(false);
                    return true;
                }
                if (ConsumeLiteral("null"))
                {
                    outValue = Value();
                    return true;
                }
                return ParseNumber(outValue);
            }

            bool ParseNumber(Value& outValue)
            {
                const char* begin = m_Text.c_str() + m_Pos;
                char* end = nullptr;
                const double number = std::strtod(begin, &end);
                if (end == begin)
                {
                    return false;
                }
                m_Pos += static_cast<size_t>(end - begin);
                outValue = Value(number);
                return true;
            }

            bool ParseHex4(uint32_t& outCode)
            {
                if (m_Pos + 4 > m_Text.size())
                {
                    return false;
                }
                outCode = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char ch = m_Text[m_Pos++];
                    outCode <<= 4;
                    if (ch >= '0' && ch <= '9')
                    {
                        outCode |= static_cast<uint32_t>(ch - '0');
                    }
                    else if (ch >= 'a' && ch <= 'f')
                    {
                        outCode |= static_cast<uint32_t>(ch - 'a' + 10);
                    }
                    else if (ch >= 'A' && ch <= 'F')
                    {
                        outCode |= static_cast<uint32_t>(ch - 'A' + 10);
                    }
                    else
                    {
                        return false;
                    }
                }
                return true;
            }

            bool ParseString(std::string& outText)
            {
                ++m_Pos; // 開始の "
                while (m_Pos < m_Text.size())
                {
                    const char ch = m_Text[m_Pos++];
                    if (ch == '"')
                    {
                        return true;
                    }
                    if (ch != '\\')
                    {
                        outText.push_back(ch);
                        continue;
                    }
                    if (m_Pos >= m_Text.size())
                    {
                        return false;
                    }

                    const char escaped = m_Text[m_Pos++];
                    switch (escaped)
                    {
                        case '"':
                        case '\\':
                        case '/':
                            outText.push_back(escaped);
                            break;
                        case 'b':
                            outText.push_back('\b');
                            break;
                        case 'f':
                            outText.push_back('\f');
                            break;
                        case 'n':
                            outText.push_back('\n');
                            break;
                        case 'r':
                            outText.push_back('\r');
                            break;
                        case 't':
                            outText.push_back('\t');
                            break;
                        case 'u':
                        {
                            uint32_t codePoint = 0;
                            if (!ParseHex4(codePoint))
                            {
                                return false;
                            }
                            // サロゲートペア（😀 など）を 1 文字にまとめる
                            const bool isHighSurrogate = codePoint >= 0xD800 && codePoint <= 0xDBFF;
                            if (isHighSurrogate && m_Text.compare(m_Pos, 2, "\\u") == 0)
                            {
                                m_Pos += 2;
                                uint32_t low = 0;
                                if (!ParseHex4(low))
                                {
                                    return false;
                                }
                                codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (low - 0xDC00);
                            }
                            AppendUtf8(outText, codePoint);
                            break;
                        }
                        default:
                            return false;
                    }
                }
                return false;
            }

            bool ParseArray(Value& outValue)
            {
                ++m_Pos; // [
                outValue = Value::MakeArray();
                SkipWhitespace();
                if (m_Pos < m_Text.size() && m_Text[m_Pos] == ']')
                {
                    ++m_Pos;
                    return true;
                }
                while (true)
                {
                    Value element;
                    if (!ParseValue(element))
                    {
                        return false;
                    }
                    outValue.Push(std::move(element));
                    SkipWhitespace();
                    if (m_Pos >= m_Text.size())
                    {
                        return false;
                    }
                    const char separator = m_Text[m_Pos++];
                    if (separator == ']')
                    {
                        return true;
                    }
                    if (separator != ',')
                    {
                        return false;
                    }
                }
            }

            bool ParseObject(Value& outValue)
            {
                ++m_Pos; // {
                outValue = Value::MakeObject();
                SkipWhitespace();
                if (m_Pos < m_Text.size() && m_Text[m_Pos] == '}')
                {
                    ++m_Pos;
                    return true;
                }
                while (true)
                {
                    SkipWhitespace();
                    if (m_Pos >= m_Text.size() || m_Text[m_Pos] != '"')
                    {
                        return false;
                    }
                    std::string key;
                    if (!ParseString(key))
                    {
                        return false;
                    }
                    SkipWhitespace();
                    if (m_Pos >= m_Text.size() || m_Text[m_Pos] != ':')
                    {
                        return false;
                    }
                    ++m_Pos;
                    Value element;
                    if (!ParseValue(element))
                    {
                        return false;
                    }
                    outValue.Set(key, std::move(element));
                    SkipWhitespace();
                    if (m_Pos >= m_Text.size())
                    {
                        return false;
                    }
                    const char separator = m_Text[m_Pos++];
                    if (separator == '}')
                    {
                        return true;
                    }
                    if (separator != ',')
                    {
                        return false;
                    }
                }
            }

            const std::string& m_Text;
            size_t m_Pos = 0;
        };
    } // namespace

    Value Value::MakeArray()
    {
        Value value;
        value.m_Kind = Kind::Array;
        return value;
    }

    Value Value::MakeObject()
    {
        Value value;
        value.m_Kind = Kind::Object;
        return value;
    }

    bool Value::AsBool(bool fallback) const
    {
        return m_Kind == Kind::Bool ? m_Bool : fallback;
    }

    double Value::AsNumber(double fallback) const
    {
        return m_Kind == Kind::Number ? m_Number : fallback;
    }

    int Value::AsInt(int fallback) const
    {
        return m_Kind == Kind::Number ? static_cast<int>(m_Number) : fallback;
    }

    const std::string& Value::AsString() const
    {
        return m_Kind == Kind::String ? m_String : g_EmptyString;
    }

    const Value& Value::operator[](const std::string& key) const
    {
        if (m_Kind != Kind::Object)
        {
            return g_NullValue;
        }
        const auto found = m_Object.find(key);
        return found != m_Object.end() ? found->second : g_NullValue;
    }

    bool Value::Has(const std::string& key) const
    {
        return m_Kind == Kind::Object && m_Object.find(key) != m_Object.end();
    }

    Value& Value::Set(const std::string& key, Value value)
    {
        m_Kind = Kind::Object;
        m_Object[key] = std::move(value);
        return *this;
    }

    Value& Value::Push(Value value)
    {
        m_Kind = Kind::Array;
        m_Array.push_back(std::move(value));
        return *this;
    }

    std::string Value::Serialize() const
    {
        std::string out;
        SerializeTo(out);
        return out;
    }

    void Value::SerializeTo(std::string& out) const
    {
        switch (m_Kind)
        {
            case Kind::Null:
                out += "null";
                break;
            case Kind::Bool:
                out += m_Bool ? "true" : "false";
                break;
            case Kind::Number:
            {
                char buffer[32];
                const bool isInteger = std::floor(m_Number) == m_Number && std::fabs(m_Number) < 1e15;
                if (isInteger)
                {
                    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(m_Number));
                }
                else
                {
                    std::snprintf(buffer, sizeof(buffer), "%.17g", m_Number);
                }
                out += buffer;
                break;
            }
            case Kind::String:
                AppendEscapedString(out, m_String);
                break;
            case Kind::Array:
            {
                out.push_back('[');
                bool first = true;
                for (const auto& element : m_Array)
                {
                    if (!first)
                    {
                        out.push_back(',');
                    }
                    first = false;
                    element.SerializeTo(out);
                }
                out.push_back(']');
                break;
            }
            case Kind::Object:
            {
                out.push_back('{');
                bool first = true;
                for (const auto& [key, element] : m_Object)
                {
                    if (!first)
                    {
                        out.push_back(',');
                    }
                    first = false;
                    AppendEscapedString(out, key);
                    out.push_back(':');
                    element.SerializeTo(out);
                }
                out.push_back('}');
                break;
            }
        }
    }

    bool Value::Parse(const std::string& text, Value& outValue)
    {
        Parser parser(text);
        return parser.ParseDocument(outValue);
    }
} // namespace Json

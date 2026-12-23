#pragma once
// geometrynodeeditor*.cpp だけが使う補助（色・検索・書式・カーブの表示）
#include "editordesign.h"
#include "geometrynodeeditor.h"
#include <sstream>

namespace GeometryNodeEditorDetail
{
    using namespace GeoNodes;
    namespace Design = EditorDesign;
    using VectorIcons::Icon;

    // キャンバス単位（拡大率 1 のときの px）
    inline constexpr float kFont = 13, kHeader = 23, kRow = 20, kWidget = 21, kNodeWidth = 172, kPad = 9, kSocket = 4.6f, kCurveHeight = 62;
    inline constexpr float kDegrees = 180.0f / kPi;

    inline ImU32 SocketColor(SocketType t)
    {
        switch (t)
        {
            case SocketType::Geometry: return IM_COL32(74, 186, 156, 255);
            case SocketType::Mesh: return IM_COL32(98, 198, 132, 255);
            case SocketType::Points: return IM_COL32(112, 200, 204, 255);
            case SocketType::Curve: return IM_COL32(72, 160, 214, 255);
            case SocketType::Instances: return IM_COL32(168, 196, 84, 255);
            case SocketType::Sdf: return IM_COL32(204, 124, 214, 255);
            case SocketType::Volume: return IM_COL32(148, 138, 228, 255);
            case SocketType::Float: return IM_COL32(172, 172, 172, 255);
            case SocketType::Int: return IM_COL32(104, 150, 104, 255);
            case SocketType::Bool: return IM_COL32(210, 146, 184, 255);
            case SocketType::Vector: return IM_COL32(118, 116, 214, 255);
            case SocketType::Color: return IM_COL32(214, 194, 82, 255);
            case SocketType::String: return IM_COL32(110, 178, 214, 255);
            case SocketType::Material: return IM_COL32(222, 116, 88, 255);
            case SocketType::Object:
            case SocketType::Collection: return IM_COL32(226, 156, 82, 255);
            default: return IM_COL32(140, 140, 140, 255);
        }
    }

    inline ImU32 CategoryColor(const std::string& category)
    {
        struct Entry
        {
            const char* Name;
            ImU32 Color;
        };
        static const Entry entries[] = {
            {"Input / Output", IM_COL32(150, 108, 62, 255)}, {"Group", IM_COL32(78, 124, 88, 255)},
            {"Utility", IM_COL32(104, 104, 112, 255)},       {"Mesh Primitive", IM_COL32(58, 132, 100, 255)},
            {"Geometry", IM_COL32(48, 124, 122, 255)},       {"Point", IM_COL32(62, 128, 146, 255)},
            {"Instance", IM_COL32(112, 130, 52, 255)},       {"Curve", IM_COL32(50, 108, 150, 255)},
            {"Field Input", IM_COL32(146, 72, 92, 255)},     {"Constant", IM_COL32(120, 86, 76, 255)},
            {"Math", IM_COL32(66, 96, 142, 255)},            {"Noise", IM_COL32(148, 92, 48, 255)},
            {"Attribute", IM_COL32(92, 88, 158, 255)},       {"Material", IM_COL32(158, 78, 62, 255)},
            {"SDF", IM_COL32(134, 78, 144, 255)},            {"Volume", IM_COL32(98, 88, 156, 255)},
            {"Terrain", IM_COL32(96, 116, 66, 255)},         {"Planet", IM_COL32(62, 100, 128, 255)}};
        for (const auto& e : entries)
            if (category == e.Name)
                return e.Color;
        return IM_COL32(96, 96, 104, 255);
    }

    inline float LinkReach(ImVec2 a, ImVec2 b)
    {
        return (std::max)(std::fabs(b.x - a.x) * 0.5f, (std::min)(std::fabs(b.y - a.y), 60.0f) * 0.4f);
    }
    inline ImVec2 LinkPoint(ImVec2 a, ImVec2 b, float t)
    {
        const float reach = LinkReach(a, b);
        return ImBezierCubicCalc(a, ImVec2(a.x + reach, a.y), ImVec2(b.x - reach, b.y), b, t);
    }

    inline std::string Lower(const std::string& s)
    {
        std::string r = s;
        for (char& c : r)
            c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        return r;
    }

    // 文字が順番どおりに含まれていれば一致。連続・単語の頭・先頭ほど高得点。含まれなければ -1
    inline int Fuzzy(const std::string& query, const std::string& text)
    {
        if (query.empty())
            return 0;
        const size_t whole = text.find(query);
        if (whole != std::string::npos)
            return 1000 - static_cast<int>((std::min)(whole, size_t{200})) + (whole == 0 ? 400 : (text[whole - 1] == ' ' ? 200 : 0)) -
                   static_cast<int>((std::min)(text.size(), size_t{100}));
        int score = 0;
        size_t at = 0, previous = std::string::npos;
        for (char c : query)
        {
            if (c == ' ')
                continue;
            at = text.find(c, at);
            if (at == std::string::npos)
                return -1;
            score += previous != std::string::npos && at == previous + 1 ? 12 : (at == 0 || text[at - 1] == ' ' ? 9 : 1);
            previous = at++;
        }
        return score;
    }

    // 空白区切りの語をすべて含むノードだけに点を付ける（語ごとに、名前 > キーワード > 分類 > 説明）
    inline int NodeScore(const std::string& query, const NodeDesc& d)
    {
        int total = 0;
        std::istringstream words(query);
        const std::string name = Lower(d.Name), keywords = Lower(d.Keywords), category = Lower(d.Category), description = Lower(d.Description);
        for (std::string w; words >> w;)
        {
            const int inName = Fuzzy(w, name);
            const int best = (std::max)({inName >= 0 ? inName * 2 : -1, keywords.find(w) != std::string::npos ? 700 : -1,
                                         category.find(w) != std::string::npos ? 300 : -1, description.find(w) != std::string::npos ? 120 : -1});
            if (best < 0)
                return -1;
            total += best;
        }
        return total;
    }

    inline std::string FormatCount(size_t n)
    {
        char text[32];
        if (n >= 10'000'000)
            std::snprintf(text, sizeof(text), "%.1fM", static_cast<double>(n) / 1e6);
        else if (n >= 10'000)
            std::snprintf(text, sizeof(text), "%.1fK", static_cast<double>(n) / 1e3);
        else
            std::snprintf(text, sizeof(text), "%zu", n);
        return text;
    }
    inline std::string FormatBytes(size_t n)
    {
        char text[32];
        std::snprintf(text, sizeof(text), n >= 1048576 ? "%.1f MB" : "%.0f KB", static_cast<double>(n) / (n >= 1048576 ? 1048576 : 1024));
        return text;
    }
    inline std::string FormatTime(double ms)
    {
        char text[32];
        std::snprintf(text, sizeof(text), ms >= 1000 ? "%.2f s" : (ms >= 10 ? "%.0f ms" : "%.1f ms"), ms >= 1000 ? ms / 1000 : ms);
        return text;
    }

    inline bool InputString(const char* id, const char* hint, std::string& value)
    {
        char buffer[512];
        std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
        if (!ImGui::InputTextWithHint(id, hint, buffer, sizeof(buffer)))
            return false;
        value = buffer;
        return true;
    }

    // 評価側（nodes_math.cpp の MakeCurve）と同じ単調 3 次補間で描く
    inline void DrawCurvePreview(ImDrawList* draw, ImVec2 min, ImVec2 max, const std::vector<float>& points, bool handles)
    {
        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg), 3);
        for (int i = 1; i < 4; ++i)
        {
            const float x = ImLerp(min.x, max.x, static_cast<float>(i) / 4), y = ImLerp(min.y, max.y, static_cast<float>(i) / 4);
            draw->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), Design::WithAlpha(Design::Text(), 0.07f));
            draw->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), Design::WithAlpha(Design::Text(), 0.07f));
        }
        std::vector<Float2> p;
        for (size_t i = 0; i + 1 < points.size(); i += 2)
            p.push_back({points[i], points[i + 1]});
        if (p.empty())
            return;
        std::stable_sort(p.begin(), p.end(), [](const Float2& a, const Float2& b) { return a.x < b.x; });
        const auto at = [&](float x, float y) { return ImVec2(ImLerp(min.x, max.x, x), ImLerp(max.y, min.y, std::clamp(y, 0.0f, 1.0f))); };
        std::vector<float> slope(p.size()), tangent(p.size());
        for (size_t i = 0; i + 1 < p.size(); ++i)
            slope[i] = (p[i + 1].y - p[i].y) / (std::max)(p[i + 1].x - p[i].x, 1e-5f);
        for (size_t i = 0; i < p.size(); ++i)
        {
            const float a = i ? slope[i - 1] : slope[0], b = i + 1 < p.size() ? slope[i] : a;
            tangent[i] = a * b <= 0 ? 0 : 2 * a * b / (a + b);
        }
        draw->PathLineTo(at(0, p.front().y));
        for (size_t i = 0; i + 1 < p.size(); ++i)
        {
            const float h = p[i + 1].x - p[i].x;
            for (int k = 0; k <= 12; ++k)
            {
                const float t = static_cast<float>(k) / 12, t2 = t * t, t3 = t2 * t;
                draw->PathLineTo(at(p[i].x + h * t, (2 * t3 - 3 * t2 + 1) * p[i].y + (t3 - 2 * t2 + t) * h * tangent[i] + (3 * t2 - 2 * t3) * p[i + 1].y +
                                                        (t3 - t2) * h * tangent[i + 1]));
            }
        }
        draw->PathLineTo(at(1, p.back().y));
        draw->PathStroke(Design::Text(0.9f), 0, 1.5f);
        if (handles)
            for (const auto& q : p)
                draw->AddCircleFilled(at(q.x, q.y), 4, Design::Accent());
    }

    inline void DrawRampPreview(ImDrawList* draw, ImVec2 min, ImVec2 max, const std::vector<float>& points, int mode)
    {
        struct Stop
        {
            float T;
            ImU32 Color;
        };
        std::vector<Stop> s;
        for (size_t i = 0; i + 4 < points.size(); i += 5)
            s.push_back({points[i], ImGui::ColorConvertFloat4ToU32(ImVec4((std::min)(points[i + 1], 1.0f), (std::min)(points[i + 2], 1.0f), (std::min)(points[i + 3], 1.0f), 1))});
        if (s.empty())
            return;
        std::stable_sort(s.begin(), s.end(), [](const Stop& a, const Stop& b) { return a.T < b.T; });
        const auto x = [&](float t) { return ImLerp(min.x, max.x, std::clamp(t, 0.0f, 1.0f)); };
        draw->AddRectFilled(min, ImVec2(x(s.front().T), max.y), s.front().Color);
        for (size_t i = 0; i + 1 < s.size(); ++i)
        {
            const ImU32 a = s[i].Color, b = mode == 1 ? a : s[i + 1].Color;
            draw->AddRectFilledMultiColor(ImVec2(x(s[i].T), min.y), ImVec2(x(s[i + 1].T), max.y), a, b, b, a);
        }
        draw->AddRectFilled(ImVec2(x(s.back().T), min.y), max, s.back().Color);
        draw->AddRect(min, max, Design::WithAlpha(Design::Text(), 0.25f));
    }
}

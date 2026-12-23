#pragma once
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

// ============================================================================
// VectorIcons：ImDrawList で描くエディター用のアイコン（Unreal Engine 5 の Slate アイコンと同じ考え方）
//  ・単色の線アイコンを 16 × 16 の格子で設計し、どの大きさ・DPI でも同じ形でくっきり描く
//  ・フォントの有無に左右されない（EditorIcons のフォント記号は文字列の中で使う用、こちらは描画用）
//  ・アセットの種類ごとの「色・名前・アイコン」もここで一か所にまとめる（コンテンツブラウザー / タブ / 一覧で共通）
// ============================================================================
namespace VectorIcons
{
    enum class Icon
    {
        // 操作
        Save,
        Compile,
        Undo,
        Redo,
        Search,
        Browse,
        Play,
        Pause,
        Stop,
        Rewind,
        Add,
        Comment,
        Code,
        Panel,
        Assign,
        Debug,
        Visible,
        Hidden,
        Arrange,
        Settings,
        Check,
        Warning,
        Error,
        // 編集（右クリックメニュー）
        Cut,
        Copy,
        Paste,
        Duplicate,
        Rename,
        Delete,
        Star,
        Import,
        Open,
        SelectAll,
        NewFolder,
        // アウトライナー
        Light,
        Camera,
        Hierarchy,
        Shape2D,
        // グラフの右クリック
        Node,
        Remove,
        Link,
        Unlink,
        Reroute,
        Refresh,
        ArrowUp,
        ArrowDown,
        // ブループリントの要素
        Event,
        Function,
        Variable,
        Clock,
        Graph,
        // アセットの種類
        Folder,
        File,
        Material,
        Niagara,
        Blueprint,
        Script,
        Scene,
        Texture,
        Mesh,
        Prefab,
        Shader,
        Audio,
        Noise,
    };

    // 色の明るさだけを変える（アルファはそのまま）
    inline ImU32 Shade(ImU32 color, float scale)
    {
        ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
        c.x = (std::min)(c.x * scale, 1.0f);
        c.y = (std::min)(c.y * scale, 1.0f);
        c.z = (std::min)(c.z * scale, 1.0f);
        return ImGui::ColorConvertFloat4ToU32(c);
    }

    // ------------------------------------------------------------------ 描画
    // min を左上とする size 四方にアイコンを描く
    inline void Draw(ImDrawList* draw, ImVec2 min, float size, Icon icon, ImU32 color)
    {
        const float unit = size / 16.0f;
        const float stroke = (std::max)(1.0f, unit * 1.25f);
        const auto p = [&](float x, float y) { return ImVec2(min.x + x * unit, min.y + y * unit); };
        const auto line = [&](float x0, float y0, float x1, float y1, float width = 0.0f) {
            draw->AddLine(p(x0, y0), p(x1, y1), color, width > 0.0f ? width : stroke);
        };
        const auto polyline = [&](std::initializer_list<ImVec2> grid, bool closed, float width = 0.0f) {
            for (const ImVec2& point : grid)
            {
                draw->PathLineTo(p(point.x, point.y));
            }
            draw->PathStroke(color, closed ? ImDrawFlags_Closed : ImDrawFlags_None, width > 0.0f ? width : stroke);
        };
        const auto fill = [&](std::initializer_list<ImVec2> grid) {
            ImVec2 points[12];
            int count = 0;
            for (const ImVec2& point : grid)
            {
                points[count++] = p(point.x, point.y);
            }
            draw->AddConcavePolyFilled(points, count, color);
        };
        const auto arrowHead = [&](ImVec2 tip, ImVec2 left, ImVec2 right) {
            draw->AddTriangleFilled(p(tip.x, tip.y), p(left.x, left.y), p(right.x, right.y), color);
        };
        constexpr float kPi = 3.14159265f;
        constexpr int kSegments = 24;

        switch (icon)
        {
            case Icon::Save:
                // フロッピーディスク
                polyline({{2.5f, 2.5f}, {11.5f, 2.5f}, {13.5f, 4.5f}, {13.5f, 13.5f}, {2.5f, 13.5f}}, true);
                draw->AddRectFilled(p(5.0f, 2.5f), p(10.5f, 6.2f), color);
                draw->AddRect(p(4.8f, 9.0f), p(11.2f, 13.5f), color, 0.0f, 0, stroke);
                break;
            case Icon::Compile:
                // 歯車
                draw->AddCircle(p(8.0f, 8.0f), unit * 3.4f, color, kSegments, stroke * 1.2f);
                for (int i = 0; i < 8; ++i)
                {
                    const float angle = kPi * 0.25f * static_cast<float>(i);
                    const float c = std::cos(angle);
                    const float s = std::sin(angle);
                    line(8.0f + c * 4.4f, 8.0f + s * 4.4f, 8.0f + c * 6.6f, 8.0f + s * 6.6f, unit * 2.2f);
                }
                break;
            case Icon::Undo:
                draw->PathArcTo(p(8.5f, 9.5f), unit * 4.6f, kPi, kPi * 2.3f, kSegments);
                draw->PathStroke(color, ImDrawFlags_None, stroke * 1.2f);
                arrowHead({3.9f, 12.0f}, {1.4f, 8.2f}, {6.6f, 8.2f});
                break;
            case Icon::Redo:
                // Undo を左右反転した形
                draw->PathArcTo(p(7.5f, 9.5f), unit * 4.6f, -kPi * 1.3f, 0.0f, kSegments);
                draw->PathStroke(color, ImDrawFlags_None, stroke * 1.2f);
                arrowHead({12.1f, 12.0f}, {9.4f, 8.2f}, {14.6f, 8.2f});
                break;
            case Icon::Search:
                draw->AddCircle(p(6.8f, 6.8f), unit * 4.3f, color, kSegments, stroke * 1.2f);
                line(10.0f, 10.0f, 14.0f, 14.0f, stroke * 1.8f);
                break;
            case Icon::Browse:
            case Icon::Folder:
                polyline({{1.5f, 3.5f}, {6.0f, 3.5f}, {7.5f, 5.2f}, {14.5f, 5.2f}, {14.5f, 13.0f}, {1.5f, 13.0f}}, true);
                line(1.5f, 7.0f, 14.5f, 7.0f);
                break;
            case Icon::Play:
                draw->AddTriangleFilled(p(4.0f, 2.5f), p(13.5f, 8.0f), p(4.0f, 13.5f), color);
                break;
            case Icon::Pause:
                draw->AddRectFilled(p(3.5f, 2.5f), p(6.8f, 13.5f), color, unit * 0.6f);
                draw->AddRectFilled(p(9.2f, 2.5f), p(12.5f, 13.5f), color, unit * 0.6f);
                break;
            case Icon::Rewind:
                // 先頭へ（縦棒 + 左向き三角）
                draw->AddRectFilled(p(2.5f, 3.0f), p(4.5f, 13.0f), color);
                draw->AddTriangleFilled(p(13.5f, 3.0f), p(13.5f, 13.0f), p(5.5f, 8.0f), color);
                break;
            case Icon::Stop:
                draw->AddRectFilled(p(3.5f, 3.5f), p(12.5f, 12.5f), color, unit);
                break;
            case Icon::Add:
                line(8.0f, 2.5f, 8.0f, 13.5f, stroke * 1.4f);
                line(2.5f, 8.0f, 13.5f, 8.0f, stroke * 1.4f);
                break;
            case Icon::Comment:
                draw->AddRect(p(1.8f, 2.2f), p(14.2f, 10.6f), color, unit * 1.5f, 0, stroke);
                fill({{4.2f, 10.4f}, {8.0f, 10.4f}, {4.2f, 14.0f}});
                break;
            case Icon::Code:
            case Icon::Shader:
                polyline({{5.8f, 3.8f}, {2.0f, 8.0f}, {5.8f, 12.2f}}, false, stroke * 1.2f);
                polyline({{10.2f, 3.8f}, {14.0f, 8.0f}, {10.2f, 12.2f}}, false, stroke * 1.2f);
                line(9.2f, 2.8f, 6.8f, 13.2f);
                break;
            case Icon::Panel:
                draw->AddRect(p(1.8f, 2.5f), p(14.2f, 13.5f), color, unit, 0, stroke);
                draw->AddRectFilled(p(1.8f, 9.2f), p(14.2f, 13.5f), color, unit, ImDrawFlags_RoundCornersBottom);
                break;
            case Icon::Assign:
                draw->AddRect(p(6.5f, 6.5f), p(14.0f, 14.0f), color, unit, 0, stroke);
                line(2.0f, 2.0f, 9.0f, 9.0f, stroke * 1.2f);
                arrowHead({10.4f, 10.4f}, {5.9f, 9.3f}, {9.3f, 5.9f});
                break;
            case Icon::Debug:
                draw->AddCircle(p(8.0f, 8.0f), unit * 4.6f, color, kSegments, stroke);
                draw->AddCircleFilled(p(8.0f, 8.0f), unit * 1.6f, color, 12);
                line(8.0f, 0.8f, 8.0f, 3.6f);
                line(8.0f, 12.4f, 8.0f, 15.2f);
                line(0.8f, 8.0f, 3.6f, 8.0f);
                line(12.4f, 8.0f, 15.2f, 8.0f);
                break;
            case Icon::Visible:
            case Icon::Hidden:
                draw->PathLineTo(p(1.2f, 8.0f));
                draw->PathBezierCubicCurveTo(p(4.0f, 3.2f), p(12.0f, 3.2f), p(14.8f, 8.0f));
                draw->PathBezierCubicCurveTo(p(12.0f, 12.8f), p(4.0f, 12.8f), p(1.2f, 8.0f));
                draw->PathStroke(color, ImDrawFlags_Closed, stroke);
                draw->AddCircleFilled(p(8.0f, 8.0f), unit * 2.3f, color, 16);
                if (icon == Icon::Hidden)
                {
                    line(2.5f, 14.0f, 13.5f, 2.0f, stroke * 1.3f);
                }
                break;
            case Icon::Arrange:
                line(2.0f, 2.0f, 2.0f, 14.0f);
                draw->AddRectFilled(p(4.0f, 3.0f), p(13.5f, 6.5f), color, unit * 0.6f);
                draw->AddRectFilled(p(4.0f, 9.5f), p(10.0f, 13.0f), color, unit * 0.6f);
                break;
            case Icon::Settings:
                // 縦のスライダー 3 本（UE の「設定」）
                line(4.0f, 2.0f, 4.0f, 14.0f);
                line(8.0f, 2.0f, 8.0f, 14.0f);
                line(12.0f, 2.0f, 12.0f, 14.0f);
                draw->AddRectFilled(p(2.5f, 9.0f), p(5.5f, 11.5f), color, unit * 0.5f);
                draw->AddRectFilled(p(6.5f, 4.0f), p(9.5f, 6.5f), color, unit * 0.5f);
                draw->AddRectFilled(p(10.5f, 7.0f), p(13.5f, 9.5f), color, unit * 0.5f);
                break;
            case Icon::Check:
                polyline({{2.8f, 8.4f}, {6.4f, 12.0f}, {13.4f, 4.2f}}, false, stroke * 1.6f);
                break;
            case Icon::Warning:
                polyline({{8.0f, 1.8f}, {14.6f, 13.8f}, {1.4f, 13.8f}}, true);
                line(8.0f, 6.0f, 8.0f, 9.8f, stroke * 1.3f);
                draw->AddCircleFilled(p(8.0f, 11.9f), unit * 0.9f, color, 8);
                break;
            case Icon::Error:
                draw->AddCircle(p(8.0f, 8.0f), unit * 6.3f, color, kSegments, stroke);
                line(5.4f, 5.4f, 10.6f, 10.6f, stroke * 1.3f);
                line(10.6f, 5.4f, 5.4f, 10.6f, stroke * 1.3f);
                break;
            case Icon::Cut:
                // はさみ
                draw->AddCircle(p(4.2f, 11.8f), unit * 2.3f, color, 12, stroke);
                draw->AddCircle(p(11.8f, 11.8f), unit * 2.3f, color, 12, stroke);
                line(5.8f, 10.2f, 11.5f, 1.8f);
                line(10.2f, 10.2f, 4.5f, 1.8f);
                break;
            case Icon::Copy:
            case Icon::Duplicate:
                // 重なった 2 枚の紙
                draw->AddRect(p(5.5f, 5.5f), p(14.0f, 14.5f), color, unit, 0, stroke);
                polyline({{3.0f, 11.0f}, {2.0f, 11.0f}, {2.0f, 1.5f}, {10.5f, 1.5f}, {10.5f, 3.0f}}, false);
                if (icon == Icon::Duplicate)
                {
                    line(9.75f, 7.5f, 9.75f, 12.5f);
                    line(7.25f, 10.0f, 12.25f, 10.0f);
                }
                break;
            case Icon::Paste:
                // クリップボード
                draw->AddRect(p(2.5f, 3.0f), p(13.5f, 14.8f), color, unit, 0, stroke);
                draw->AddRectFilled(p(5.5f, 1.4f), p(10.5f, 4.6f), color, unit * 0.6f);
                line(5.0f, 8.5f, 11.0f, 8.5f);
                line(5.0f, 11.5f, 9.5f, 11.5f);
                break;
            case Icon::Rename:
                // 鉛筆
                polyline({{3.0f, 13.0f}, {3.6f, 10.0f}, {11.2f, 2.4f}, {13.6f, 4.8f}, {6.0f, 12.4f}}, true);
                line(9.6f, 4.0f, 12.0f, 6.4f);
                line(1.5f, 14.8f, 14.5f, 14.8f, stroke * 0.8f);
                break;
            case Icon::Delete:
                // ごみ箱
                line(2.0f, 3.8f, 14.0f, 3.8f);
                polyline({{6.0f, 3.8f}, {6.5f, 1.6f}, {9.5f, 1.6f}, {10.0f, 3.8f}}, false);
                polyline({{3.5f, 3.8f}, {4.5f, 14.5f}, {11.5f, 14.5f}, {12.5f, 3.8f}}, false);
                line(6.5f, 6.5f, 6.8f, 12.0f);
                line(9.5f, 6.5f, 9.2f, 12.0f);
                break;
            case Icon::Star:
            {
                ImVec2 points[10];
                for (int i = 0; i < 10; ++i)
                {
                    const float angle = kPi * 0.2f * static_cast<float>(i) - kPi * 0.5f;
                    const float r = (i % 2 == 0) ? 7.0f : 2.9f;
                    points[i] = p(8.0f + std::cos(angle) * r, 8.6f + std::sin(angle) * r);
                }
                draw->AddConcavePolyFilled(points, 10, color);
                break;
            }
            case Icon::Import:
                // 下向き矢印 + 受け皿（UE の Import）
                line(8.0f, 1.5f, 8.0f, 9.5f, stroke * 1.2f);
                arrowHead({8.0f, 11.2f}, {4.4f, 7.2f}, {11.6f, 7.2f});
                polyline({{2.0f, 9.5f}, {2.0f, 14.0f}, {14.0f, 14.0f}, {14.0f, 9.5f}}, false);
                break;
            case Icon::Open:
                // 開いたフォルダ
                polyline({{1.5f, 13.0f}, {1.5f, 3.5f}, {6.0f, 3.5f}, {7.5f, 5.2f}, {12.5f, 5.2f}, {12.5f, 7.0f}}, false);
                fill({{1.5f, 13.0f}, {4.2f, 7.2f}, {15.0f, 7.2f}, {12.3f, 13.0f}});
                break;
            case Icon::SelectAll:
                // 点線の枠 + チェック
                for (int i = 0; i < 4; ++i)
                {
                    const float t0 = 1.5f + 3.4f * static_cast<float>(i);
                    line(t0, 1.5f, t0 + 1.8f, 1.5f);
                    line(t0, 14.5f, t0 + 1.8f, 14.5f);
                    line(1.5f, t0, 1.5f, t0 + 1.8f);
                    line(14.5f, t0, 14.5f, t0 + 1.8f);
                }
                polyline({{4.6f, 8.2f}, {7.0f, 10.6f}, {11.6f, 5.4f}}, false, stroke * 1.3f);
                break;
            case Icon::NewFolder:
                polyline({{1.5f, 3.5f}, {6.0f, 3.5f}, {7.5f, 5.2f}, {14.5f, 5.2f}, {14.5f, 8.0f}}, false);
                polyline({{8.5f, 13.0f}, {1.5f, 13.0f}, {1.5f, 3.5f}}, false);
                line(12.2f, 9.0f, 12.2f, 15.0f, stroke * 1.2f);
                line(9.2f, 12.0f, 15.2f, 12.0f, stroke * 1.2f);
                break;
            case Icon::Light:
                // 電球
                draw->AddCircle(p(8.0f, 6.5f), unit * 4.8f, color, 16, stroke);
                polyline({{5.8f, 10.6f}, {6.2f, 12.2f}, {9.8f, 12.2f}, {10.2f, 10.6f}}, false);
                line(6.4f, 14.3f, 9.6f, 14.3f);
                break;
            case Icon::Camera:
                // ビデオカメラ（UE のカメラアクター）
                draw->AddRect(p(1.5f, 4.5f), p(10.5f, 12.5f), color, unit, 0, stroke);
                fill({{10.5f, 7.5f}, {14.5f, 5.0f}, {14.5f, 12.0f}, {10.5f, 9.5f}});
                break;
            case Icon::Hierarchy:
                // 親と子の箱を線でつないだ階層
                draw->AddRectFilled(p(1.5f, 1.5f), p(6.5f, 5.5f), color, unit * 0.6f);
                draw->AddRect(p(9.0f, 10.5f), p(14.5f, 14.5f), color, unit * 0.6f, 0, stroke);
                polyline({{4.0f, 5.5f}, {4.0f, 12.5f}, {9.0f, 12.5f}}, false);
                break;
            case Icon::Shape2D:
                draw->AddRect(p(2.0f, 2.0f), p(10.0f, 10.0f), color, 0.0f, 0, stroke);
                draw->AddCircleFilled(p(10.5f, 10.5f), unit * 4.0f, color, 16);
                break;
            case Icon::Node:
                // 見出しの帯が付いたノード
                draw->AddRect(p(1.5f, 2.5f), p(14.5f, 13.5f), color, unit * 1.5f, 0, stroke);
                draw->AddRectFilled(p(1.5f, 2.5f), p(14.5f, 6.2f), color, unit * 1.5f, ImDrawFlags_RoundCornersTop);
                draw->AddCircleFilled(p(4.5f, 9.8f), unit * 1.3f, color, 8);
                draw->AddCircleFilled(p(11.5f, 9.8f), unit * 1.3f, color, 8);
                break;
            case Icon::Remove:
                line(3.0f, 8.0f, 13.0f, 8.0f, stroke * 1.4f);
                break;
            case Icon::Link:
                // つながった鎖
                draw->AddRect(p(1.0f, 5.0f), p(9.0f, 11.0f), color, unit * 3.0f, 0, stroke);
                draw->AddRect(p(7.0f, 5.0f), p(15.0f, 11.0f), color, unit * 3.0f, 0, stroke);
                break;
            case Icon::Unlink:
                // 切れた鎖
                draw->AddRect(p(0.5f, 5.0f), p(6.8f, 11.0f), color, unit * 3.0f, 0, stroke);
                draw->AddRect(p(9.2f, 5.0f), p(15.5f, 11.0f), color, unit * 3.0f, 0, stroke);
                line(8.0f, 1.0f, 8.0f, 3.5f);
                line(8.0f, 12.5f, 8.0f, 15.0f);
                break;
            case Icon::Reroute:
                line(0.5f, 8.0f, 5.0f, 8.0f);
                draw->AddCircleFilled(p(8.0f, 8.0f), unit * 2.8f, color, 12);
                line(11.0f, 8.0f, 15.5f, 8.0f);
                break;
            case Icon::Refresh:
                draw->PathArcTo(p(8.0f, 8.5f), unit * 5.2f, -kPi * 0.35f, kPi * 1.35f, kSegments);
                draw->PathStroke(color, ImDrawFlags_None, stroke * 1.2f);
                arrowHead({7.9f, 2.7f}, {5.8f, 6.0f}, {4.0f, 2.4f});
                break;
            case Icon::ArrowUp:
                line(8.0f, 14.5f, 8.0f, 4.0f, stroke * 1.2f);
                arrowHead({8.0f, 1.5f}, {3.8f, 6.5f}, {12.2f, 6.5f});
                break;
            case Icon::ArrowDown:
                line(8.0f, 1.5f, 8.0f, 12.0f, stroke * 1.2f);
                arrowHead({8.0f, 14.5f}, {3.8f, 9.5f}, {12.2f, 9.5f});
                break;
            case Icon::Event:
                // UE のイベント：塗りつぶしの菱形
                fill({{8.0f, 1.5f}, {14.5f, 8.0f}, {8.0f, 14.5f}, {1.5f, 8.0f}});
                break;
            case Icon::Function:
                // 筆記体の f
                draw->PathArcTo(p(11.2f, 5.0f), unit * 2.2f, kPi * 1.85f, kPi, 12);
                draw->PathLineTo(p(7.2f, 11.8f));
                draw->PathArcTo(p(5.2f, 11.8f), unit * 2.0f, 0.0f, kPi * 0.85f, 12);
                draw->PathStroke(color, ImDrawFlags_None, stroke * 1.25f);
                line(5.6f, 7.0f, 11.6f, 7.0f, stroke * 1.1f);
                break;
            case Icon::Variable:
                draw->AddRectFilled(p(1.5f, 5.2f), p(14.5f, 10.8f), color, unit * 2.8f);
                break;
            case Icon::Clock:
                draw->AddCircle(p(8.0f, 8.0f), unit * 6.2f, color, kSegments, stroke);
                line(8.0f, 8.0f, 8.0f, 4.0f);
                line(8.0f, 8.0f, 11.0f, 9.6f);
                break;
            case Icon::Graph:
            case Icon::Blueprint:
                draw->AddRectFilled(p(1.2f, 2.0f), p(6.8f, 7.0f), color, unit);
                draw->AddRectFilled(p(9.2f, 9.0f), p(14.8f, 14.0f), color, unit);
                draw->AddBezierCubic(p(6.8f, 4.5f), p(10.0f, 4.5f), p(6.0f, 11.5f), p(9.2f, 11.5f), color, stroke);
                break;
            case Icon::File:
                polyline({{3.0f, 1.5f}, {10.0f, 1.5f}, {13.0f, 4.5f}, {13.0f, 14.5f}, {3.0f, 14.5f}}, true);
                polyline({{10.0f, 1.5f}, {10.0f, 4.5f}, {13.0f, 4.5f}}, false);
                break;
            case Icon::Script:
                polyline({{3.0f, 1.5f}, {10.0f, 1.5f}, {13.0f, 4.5f}, {13.0f, 14.5f}, {3.0f, 14.5f}}, true);
                polyline({{7.0f, 7.2f}, {5.0f, 9.6f}, {7.0f, 12.0f}}, false);
                polyline({{9.0f, 7.2f}, {11.0f, 9.6f}, {9.0f, 12.0f}}, false);
                break;
            case Icon::Material:
                draw->AddCircleFilled(p(8.0f, 8.0f), unit * 6.4f, color, kSegments);
                draw->AddCircleFilled(p(9.2f, 9.2f), unit * 4.8f, IM_COL32(0, 0, 0, 60), kSegments);
                draw->AddCircleFilled(p(5.6f, 5.6f), unit * 1.6f, IM_COL32(255, 255, 255, 170), 12);
                break;
            case Icon::Niagara:
            {
                // 4 点の星（パーティクル）を大小 3 つ
                const auto star = [&](float cx, float cy, float radius) {
                    ImVec2 points[8];
                    for (int i = 0; i < 8; ++i)
                    {
                        const float angle = kPi * 0.25f * static_cast<float>(i) - kPi * 0.5f;
                        const float r = (i % 2 == 0) ? radius : radius * 0.32f;
                        points[i] = p(cx + std::cos(angle) * r, cy + std::sin(angle) * r);
                    }
                    draw->AddConcavePolyFilled(points, 8, color);
                };
                star(6.0f, 7.5f, 5.6f);
                star(12.6f, 3.6f, 2.6f);
                star(12.2f, 12.6f, 2.2f);
                break;
            }
            case Icon::Scene:
                // 地球儀（UE の World / Level）
                draw->AddCircle(p(8.0f, 8.0f), unit * 6.4f, color, kSegments, stroke);
                draw->AddEllipse(p(8.0f, 8.0f), ImVec2(unit * 2.8f, unit * 6.4f), color, 0.0f, kSegments, stroke);
                line(1.6f, 8.0f, 14.4f, 8.0f);
                line(2.8f, 4.6f, 13.2f, 4.6f, stroke * 0.8f);
                line(2.8f, 11.4f, 13.2f, 11.4f, stroke * 0.8f);
                break;
            case Icon::Texture:
                draw->AddRect(p(1.5f, 2.5f), p(14.5f, 13.5f), color, unit, 0, stroke);
                fill({{2.5f, 12.5f}, {6.5f, 7.0f}, {9.0f, 10.0f}, {10.8f, 8.2f}, {13.5f, 12.5f}});
                draw->AddCircleFilled(p(11.4f, 5.6f), unit * 1.4f, color, 12);
                break;
            case Icon::Mesh:
                polyline({{8.0f, 1.5f}, {14.0f, 4.8f}, {14.0f, 11.2f}, {8.0f, 14.5f}, {2.0f, 11.2f}, {2.0f, 4.8f}}, true);
                polyline({{2.0f, 4.8f}, {8.0f, 8.1f}, {14.0f, 4.8f}}, false);
                line(8.0f, 8.1f, 8.0f, 14.5f);
                break;
            case Icon::Prefab:
            {
                // 3 面を濃淡で塗った立方体
                const ImU32 dark = Shade(color, 0.62f);
                const ImU32 mid = Shade(color, 0.82f);
                draw->AddQuadFilled(p(8.0f, 1.5f), p(14.0f, 4.8f), p(8.0f, 8.1f), p(2.0f, 4.8f), color);
                draw->AddQuadFilled(p(2.0f, 4.8f), p(8.0f, 8.1f), p(8.0f, 14.5f), p(2.0f, 11.2f), mid);
                draw->AddQuadFilled(p(8.0f, 8.1f), p(14.0f, 4.8f), p(14.0f, 11.2f), p(8.0f, 14.5f), dark);
                break;
            }
            case Icon::Audio:
                fill({{1.8f, 5.8f}, {4.8f, 5.8f}, {8.6f, 2.4f}, {8.6f, 13.6f}, {4.8f, 10.2f}, {1.8f, 10.2f}});
                draw->PathArcTo(p(8.6f, 8.0f), unit * 3.0f, -kPi * 0.3f, kPi * 0.3f, 10);
                draw->PathStroke(color, ImDrawFlags_None, stroke);
                draw->PathArcTo(p(8.6f, 8.0f), unit * 5.6f, -kPi * 0.3f, kPi * 0.3f, 14);
                draw->PathStroke(color, ImDrawFlags_None, stroke);
                break;
            case Icon::Noise:
                for (int i = 0; i < 3; ++i)
                {
                    const float y = 4.0f + 4.0f * static_cast<float>(i);
                    draw->AddBezierCubic(p(1.5f, y), p(5.0f, y - 3.0f), p(11.0f, y + 3.0f), p(14.5f, y), color, stroke);
                }
                break;
        }
    }

    // 文字の高さに合わせたアイコンをレイアウトに置く（行の中で SameLine と組み合わせて使う）
    inline void Inline(Icon icon, ImU32 color, float size = 0.0f)
    {
        const float lineHeight = ImGui::GetTextLineHeight();
        const float iconSize = size > 0.0f ? size : lineHeight;
        const ImVec2 min = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(iconSize, lineHeight));
        Draw(ImGui::GetWindowDrawList(), ImVec2(min.x, min.y + (lineHeight - iconSize) * 0.5f), iconSize, icon, color);
    }

    // ------------------------------------------------------------------ アセットの種類
    // UE のコンテンツブラウザーと同じく、種類ごとに決まった色（タイル下の帯・一覧の印）を持つ
    struct AssetVisual
    {
        const char* TypeName;
        ImU32 Color;
        Icon Glyph;
    };

    inline std::string LowerExtension(const std::string& extension)
    {
        std::string lower = extension;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return lower;
    }

    // extension は "." 付き（大文字小文字は問わない）
    inline AssetVisual ForExtension(const std::string& extension, bool isDirectory)
    {
        if (isDirectory)
        {
            return {"フォルダ", IM_COL32(196, 168, 116, 255), Icon::Folder};
        }
        const std::string ext = LowerExtension(extension);
        const auto any = [&ext](std::initializer_list<const char*> candidates) {
            return std::any_of(candidates.begin(), candidates.end(), [&ext](const char* c) { return ext == c; });
        };
        if (ext == ".material")
        {
            return {"マテリアル", IM_COL32(82, 186, 82, 255), Icon::Material};
        }
        if (ext == ".geograph")
        {
            return {"ジオメトリグラフ", IM_COL32(72, 176, 160, 255), Icon::Node};
        }
        if (ext == ".naiagara")
        {
            return {"Niagara システム", IM_COL32(236, 120, 40, 255), Icon::Niagara};
        }
        if (ext == ".unabp")
        {
            return {"ブループリント", IM_COL32(64, 132, 230, 255), Icon::Blueprint};
        }
        if (ext == ".una")
        {
            return {"UNA スクリプト", IM_COL32(150, 110, 235, 255), Icon::Script};
        }
        if (ext == ".scene")
        {
            return {"シーン", IM_COL32(255, 160, 30, 255), Icon::Scene};
        }
        if (ext == ".prefab")
        {
            return {"プレハブ", IM_COL32(90, 170, 240, 255), Icon::Prefab};
        }
        if (any({".png", ".jpg", ".jpeg", ".bmp", ".tga", ".dds", ".hdr", ".ktx2", ".tif", ".tiff"}))
        {
            return {"テクスチャ", IM_COL32(214, 72, 72, 255), Icon::Texture};
        }
        if (any({".fbx", ".obj", ".gltf", ".glb", ".vrm", ".pmx", ".vgmesh", ".vgp2"}))
        {
            return {"メッシュ", IM_COL32(40, 200, 210, 255), Icon::Mesh};
        }
        if (any({".hlsl", ".hlsli", ".slang"}))
        {
            return {"シェーダー", IM_COL32(220, 90, 200, 255), Icon::Shader};
        }
        if (any({".wav", ".ogg", ".mp3"}))
        {
            return {"サウンド", IM_COL32(190, 60, 60, 255), Icon::Audio};
        }
        if (ext == ".noise")
        {
            return {"ノイズ", IM_COL32(70, 170, 160, 255), Icon::Noise};
        }
        return {"ファイル", IM_COL32(130, 130, 136, 255), Icon::File};
    }
} // namespace VectorIcons

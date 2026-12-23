#pragma once
// テーマの配色と ImGuiStyle への反映。設定の読み書き（editorpreferences.cpp）から分けてあるので、
// エンジンを起動しなくても（tools/geometry_nodes の検証ツールなどで）同じ見た目を再現できる
#include "editorpreferences.h"
#include <cfloat>

namespace EditorTheme
{
    struct Palette
    {
        ImVec4 Menu;        // メニューバー / タイトル / 非選択タブ
        ImVec4 Window;      // パネル背景
        ImVec4 Child;       // 子領域
        ImVec4 Popup;       // ポップアップ
        ImVec4 Frame;       // 入力欄
        ImVec4 FrameHover;  // 入力欄（ホバー）
        ImVec4 Button;      // ボタン
        ImVec4 ButtonHover; // ボタン（ホバー）
        ImVec4 RowHover;    // 行のホバー
        ImVec4 Border;
        ImVec4 Text;
        ImVec4 TextDim;
        ImVec4 Accent;
        ImVec4 DockEmpty;
        float Rounding = 3.0f;
    };

    inline ImVec4 Rgb(int r, int g, int b, float a = 1.0f)
    {
        return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
    }

    inline ImVec4 Lerp(const ImVec4& a, const ImVec4& b, float t)
    {
        return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
    }

    inline ImVec4 WithAlpha(ImVec4 color, float alpha)
    {
        color.w = alpha;
        return color;
    }

    inline Palette MakePalette(EditorPreferences::ThemePreset preset)
    {
        using Preset = EditorPreferences::ThemePreset;
        Palette p;
        switch (preset)
        {
            case Preset::Blender:
                p.Menu = Rgb(35, 35, 35);
                p.Window = Rgb(48, 48, 48);
                p.Child = Rgb(42, 42, 42);
                p.Popup = Rgb(24, 24, 24, 0.98f);
                p.Frame = Rgb(72, 72, 72);
                p.FrameHover = Rgb(88, 88, 88);
                p.Button = Rgb(84, 84, 84);
                p.ButtonHover = Rgb(101, 101, 101);
                p.RowHover = Rgb(64, 64, 64);
                p.Border = Rgb(26, 26, 26);
                p.Text = Rgb(230, 230, 230);
                p.TextDim = Rgb(160, 160, 160); // パネル色に対して 4.5:1 以上
                p.Accent = Rgb(71, 114, 179);
                p.DockEmpty = Rgb(29, 29, 29);
                p.Rounding = 4.0f;
                break;
            case Preset::Unity:
                p.Menu = Rgb(25, 25, 25);
                p.Window = Rgb(56, 56, 56);
                p.Child = Rgb(56, 56, 56);
                p.Popup = Rgb(51, 51, 51, 0.98f);
                p.Frame = Rgb(42, 42, 42);
                p.FrameHover = Rgb(51, 51, 51);
                p.Button = Rgb(88, 88, 88);
                p.ButtonHover = Rgb(103, 103, 103);
                p.RowHover = Rgb(69, 69, 69);
                p.Border = Rgb(25, 25, 25);
                p.Text = Rgb(210, 210, 210);
                p.TextDim = Rgb(165, 165, 165); // パネル色に対して 4.5:1 以上
                p.Accent = Rgb(60, 136, 206);
                p.DockEmpty = Rgb(40, 40, 40);
                p.Rounding = 2.0f;
                break;
            case Preset::Midnight:
                p.Menu = ImVec4(0.050f, 0.055f, 0.064f, 1.0f);
                p.Window = ImVec4(0.075f, 0.080f, 0.090f, 1.0f);
                p.Child = ImVec4(0.060f, 0.065f, 0.074f, 1.0f);
                p.Popup = ImVec4(0.080f, 0.086f, 0.098f, 0.98f);
                p.Frame = ImVec4(0.115f, 0.125f, 0.142f, 1.0f);
                p.FrameHover = ImVec4(0.155f, 0.175f, 0.205f, 1.0f);
                p.Button = ImVec4(0.13f, 0.16f, 0.19f, 1.0f);
                p.ButtonHover = ImVec4(0.18f, 0.23f, 0.27f, 1.0f);
                p.RowHover = ImVec4(0.14f, 0.18f, 0.22f, 1.0f);
                p.Border = ImVec4(0.20f, 0.23f, 0.27f, 0.72f);
                p.Text = ImVec4(0.86f, 0.89f, 0.92f, 1.0f);
                p.TextDim = ImVec4(0.55f, 0.60f, 0.66f, 1.0f);
                p.Accent = ImVec4(0.18f, 0.68f, 0.82f, 1.0f);
                p.DockEmpty = ImVec4(0.045f, 0.050f, 0.058f, 1.0f);
                p.Rounding = 3.0f;
                break;
            case Preset::Light:
                p.Menu = Rgb(222, 222, 222);
                p.Window = Rgb(240, 240, 240);
                p.Child = Rgb(232, 232, 232);
                p.Popup = Rgb(248, 248, 248, 0.99f);
                p.Frame = Rgb(255, 255, 255);
                p.FrameHover = Rgb(236, 242, 250);
                p.Button = Rgb(214, 214, 214);
                p.ButtonHover = Rgb(198, 206, 218);
                p.RowHover = Rgb(220, 228, 240);
                p.Border = Rgb(180, 180, 180);
                p.Text = Rgb(30, 30, 30);
                p.TextDim = Rgb(100, 100, 100); // パネル色に対して 4.5:1 以上
                p.Accent = Rgb(0, 102, 204);
                p.DockEmpty = Rgb(200, 200, 200);
                p.Rounding = 3.0f;
                break;
            case Preset::Original:
                // 独自テーマ：色味の無いグレーで情報を詰め、操作できるもの・状態だけを琥珀色で示す
                //  面は 3 段（外枠 < パネル < 浮いたポップアップ）、入力欄はパネルより一段沈める。
                //  補助テキストはパネル色に対して 5:1 程度を確保する（以前は 4:1 未満で読みにくかった）
                p.Menu = Rgb(20, 21, 23);
                p.Window = Rgb(32, 33, 36);
                p.Child = Rgb(27, 28, 31);
                p.Popup = Rgb(38, 39, 43, 0.99f);
                p.Frame = Rgb(20, 21, 23);
                p.FrameHover = Rgb(41, 42, 46);
                p.Button = Rgb(50, 51, 56);
                p.ButtonHover = Rgb(64, 65, 71);
                p.RowHover = Rgb(46, 47, 52);
                p.Border = Rgb(12, 12, 14);
                p.Text = Rgb(226, 227, 230);
                p.TextDim = Rgb(152, 153, 160);
                p.Accent = Rgb(232, 146, 52);
                p.DockEmpty = Rgb(14, 14, 16);
                p.Rounding = 3.0f;
                break;
            case Preset::Unreal:
            default:
                p.Menu = Rgb(21, 21, 21);
                p.Window = Rgb(36, 36, 36);
                p.Child = Rgb(30, 30, 30);
                p.Popup = Rgb(26, 26, 26, 0.98f);
                p.Frame = Rgb(15, 15, 15);
                p.FrameHover = Rgb(26, 26, 26);
                p.Button = Rgb(56, 56, 56);
                p.ButtonHover = Rgb(72, 72, 72);
                p.RowHover = Rgb(52, 52, 52);
                p.Border = Rgb(10, 10, 10);
                p.Text = Rgb(204, 204, 204);
                p.TextDim = Rgb(150, 150, 150); // パネル色に対して 4.5:1 以上
                p.Accent = Rgb(0, 112, 224);
                p.DockEmpty = Rgb(14, 14, 14);
                p.Rounding = 3.0f;
                break;
        }
        return p;
    }

    struct StyleOptions
    {
        float Rounding = 3.0f;
        bool Compact = false;
        float UiScale = 1.0f;
    };

    inline void Apply(ImGuiStyle& style, const Palette& p, const StyleOptions& options)
    {
        const bool light = p.Window.x + p.Window.y + p.Window.z > 1.5f;
        style = ImGuiStyle();
        ImVec4* c = style.Colors;
        const ImVec4 accent = p.Accent;
        const ImVec4 accentHover = Lerp(accent, ImVec4(1, 1, 1, 1), 0.15f);
        const ImVec4 accentActive = Lerp(accent, ImVec4(0, 0, 0, 1), 0.15f);

        c[ImGuiCol_Text] = p.Text;
        c[ImGuiCol_TextDisabled] = p.TextDim;
        c[ImGuiCol_WindowBg] = p.Window;
        c[ImGuiCol_ChildBg] = WithAlpha(p.Child, 0.0f); // 子ウィンドウはパネル色を透過させる
        c[ImGuiCol_PopupBg] = p.Popup;
        c[ImGuiCol_Border] = p.Border;
        c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_FrameBg] = p.Frame;
        c[ImGuiCol_FrameBgHovered] = p.FrameHover;
        c[ImGuiCol_FrameBgActive] = Lerp(p.Frame, accent, 0.25f);
        c[ImGuiCol_TitleBg] = p.Menu;
        c[ImGuiCol_TitleBgActive] = p.Menu;
        c[ImGuiCol_TitleBgCollapsed] = p.Menu;
        c[ImGuiCol_MenuBarBg] = p.Menu;
        c[ImGuiCol_ScrollbarBg] = WithAlpha(p.Menu, 0.0f);
        c[ImGuiCol_ScrollbarGrab] = Lerp(p.Button, p.Window, 0.2f);
        c[ImGuiCol_ScrollbarGrabHovered] = p.ButtonHover;
        c[ImGuiCol_ScrollbarGrabActive] = accent;
        c[ImGuiCol_CheckMark] = accentHover;
        c[ImGuiCol_SliderGrab] = Lerp(accent, p.Button, 0.25f);
        c[ImGuiCol_SliderGrabActive] = accentHover;
        c[ImGuiCol_Button] = p.Button;
        c[ImGuiCol_ButtonHovered] = p.ButtonHover;
        c[ImGuiCol_ButtonActive] = accentActive;
        c[ImGuiCol_Header] = WithAlpha(accent, 0.55f);
        c[ImGuiCol_HeaderHovered] = p.RowHover;
        c[ImGuiCol_HeaderActive] = WithAlpha(accent, 0.75f);
        // 区切り線は外枠の境界色（ほぼ黒）だとパネル上で見えないため、本文色を薄く混ぜる
        c[ImGuiCol_Separator] = Lerp(p.Window, p.Text, light ? 0.22f : 0.13f);
        c[ImGuiCol_SeparatorHovered] = accent;
        c[ImGuiCol_SeparatorActive] = accentHover;
        c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_ResizeGripHovered] = WithAlpha(accent, 0.6f);
        c[ImGuiCol_ResizeGripActive] = accent;
        c[ImGuiCol_Tab] = p.Menu;
        c[ImGuiCol_TabHovered] = p.RowHover;
        c[ImGuiCol_TabSelected] = p.Window;
        c[ImGuiCol_TabSelectedOverline] = accent;
        c[ImGuiCol_TabDimmed] = p.Menu;
        c[ImGuiCol_TabDimmedSelected] = Lerp(p.Menu, p.Window, 0.6f);
        c[ImGuiCol_TabDimmedSelectedOverline] = WithAlpha(accent, 0.0f);
        c[ImGuiCol_DockingPreview] = WithAlpha(accent, 0.55f);
        c[ImGuiCol_DockingEmptyBg] = p.DockEmpty;
        c[ImGuiCol_PlotLines] = p.TextDim;
        c[ImGuiCol_PlotLinesHovered] = accentHover;
        c[ImGuiCol_PlotHistogram] = accent;
        c[ImGuiCol_PlotHistogramHovered] = accentHover;
        c[ImGuiCol_TableHeaderBg] = Lerp(p.Menu, p.Window, 0.5f);
        c[ImGuiCol_TableBorderStrong] = p.Border;
        c[ImGuiCol_TableBorderLight] = Lerp(p.Window, p.Text, light ? 0.14f : 0.08f);
        c[ImGuiCol_TreeLines] = Lerp(p.Window, p.Text, light ? 0.25f : 0.18f);
        c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_TableRowBgAlt] = light ? ImVec4(0, 0, 0, 0.035f) : ImVec4(1, 1, 1, 0.025f);
        c[ImGuiCol_TextSelectedBg] = WithAlpha(accent, 0.40f);
        c[ImGuiCol_DragDropTarget] = accentHover;
        c[ImGuiCol_NavCursor] = accent;
        c[ImGuiCol_NavWindowingHighlight] = ImVec4(1, 1, 1, 0.7f);
        c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.45f);
        c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);

        const float rounding = options.Rounding;
        // 余白の基準値（コンパクト / 標準）。行の高さを揃え、クリック対象が小さくなりすぎないようにする
        style.WindowPadding = options.Compact ? ImVec2(8.0f, 6.0f) : ImVec2(10.0f, 8.0f);
        style.FramePadding = options.Compact ? ImVec2(6.0f, 3.0f) : ImVec2(8.0f, 4.0f);
        style.CellPadding = options.Compact ? ImVec2(4.0f, 3.0f) : ImVec2(6.0f, 4.0f);
        style.ItemSpacing = options.Compact ? ImVec2(6.0f, 4.0f) : ImVec2(8.0f, 6.0f);
        style.ItemInnerSpacing = ImVec2(5.0f, 4.0f);
        style.IndentSpacing = 14.0f;
        style.ScrollbarSize = 12.0f;
        style.GrabMinSize = 10.0f;
        // アウトライナーなどの階層を線でつなぎ、親子関係を字下げだけに頼らない
        style.TreeLinesFlags = ImGuiTreeNodeFlags_DrawLinesToNodes;
        style.TreeLinesSize = 1.0f;
        style.TreeLinesRounding = 0.0f;
        // パネルの「×」は選択中のタブにカーソルを乗せたときだけ出す（誤って閉じる事故と視覚ノイズを減らす）
        style.TabCloseButtonMinWidthSelected = 0.0f;
        style.TabCloseButtonMinWidthUnselected = FLT_MAX;
        // ドックノード右端の「×」（ノード内の全タブを閉じる）は、タブの「×」と重複するので出さない
        style.DockingNodeHasCloseButton = false;
        style.WindowBorderSize = 1.0f;
        style.ChildBorderSize = 1.0f;
        style.PopupBorderSize = 1.0f;
        style.FrameBorderSize = 0.0f;
        style.TabBorderSize = 0.0f;
        style.TabBarBorderSize = 1.0f;
        style.TabBarOverlineSize = 2.0f;
        style.DockingSeparatorSize = 3.0f; // 分割線をつかみやすくする
        style.WindowRounding = rounding + 1.0f;
        style.ChildRounding = rounding;
        style.FrameRounding = rounding;
        style.PopupRounding = rounding + 1.0f;
        style.GrabRounding = rounding;
        style.TabRounding = rounding;
        style.ScrollbarRounding = 9.0f;
        style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
        style.WindowMenuButtonPosition = ImGuiDir_None;
        style.SeparatorTextBorderSize = 1.0f;
        style.SeparatorTextPadding = ImVec2(8.0f, 5.0f);
        style.DisabledAlpha = 0.45f;
        style.ScaleAllSizes(options.UiScale);
    }
}

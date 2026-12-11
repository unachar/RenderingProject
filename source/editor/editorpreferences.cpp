#include "pch.h"
#include "editorpreferences.h"
#include "editoricons.h"
#include <imgui_internal.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>

namespace EditorPreferences
{
    namespace
    {
        constexpr const char* kPreferencesPath = "Save/editor_preferences.cfg";

        Settings g_Settings;
        bool g_StyleDirty = true;
        std::string g_LastSaved;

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

        ImVec4 Rgb(int r, int g, int b, float a = 1.0f)
        {
            return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a);
        }

        ImVec4 Lerp(const ImVec4& a, const ImVec4& b, float t)
        {
            return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
        }

        ImVec4 WithAlpha(ImVec4 color, float alpha)
        {
            color.w = alpha;
            return color;
        }

        Palette MakePalette(ThemePreset preset)
        {
            Palette p;
            switch (preset)
            {
                case ThemePreset::Blender:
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
                case ThemePreset::Unity:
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
                case ThemePreset::Midnight:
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
                case ThemePreset::Light:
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
                case ThemePreset::Original:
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
                case ThemePreset::Unreal:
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

        Palette g_Palette = MakePalette(ThemePreset::Original);

        const char* FontPath(FontChoice font, int& faceIndex)
        {
            faceIndex = 0;
            switch (font)
            {
                case FontChoice::YuGothic:
                    return "C:\\Windows\\Fonts\\YuGothM.ttc";
                case FontChoice::Meiryo:
                    return "C:\\Windows\\Fonts\\meiryo.ttc";
                case FontChoice::MsGothic:
                    return "C:\\Windows\\Fonts\\msgothic.ttc";
                default:
                    return nullptr;
            }
        }

        // ---- コードエディター（UNA Code Space）のフォントと色 ----------------------------

        struct CodeFontSource
        {
            const char* Path = nullptr;
            int FaceIndex = 0;
            bool NeedsJapaneseFallback = false; // 欧文フォントには日本語フォントを結合する
        };

        CodeFontSource GetCodeFontSource(CodeFontChoice font)
        {
            switch (font)
            {
                case CodeFontChoice::Consolas:
                    return {"C:\\Windows\\Fonts\\consola.ttf", 0, true};
                case CodeFontChoice::CascadiaMono:
                    return {"C:\\Windows\\Fonts\\CascadiaMono.ttf", 0, true};
                case CodeFontChoice::BizUdGothic:
                    return {"C:\\Windows\\Fonts\\BIZ-UDGothicR.ttc", 0, false}; // face 0 = 等幅の BIZ UDゴシック
                case CodeFontChoice::MsGothic:
                    return {"C:\\Windows\\Fonts\\msgothic.ttc", 0, false}; // face 0 = 等幅の MS ゴシック
                default:
                    return {};
            }
        }

        constexpr int kCodeFontCount = static_cast<int>(CodeFontChoice::Count);
        ImFont* g_CodeFonts[kCodeFontCount] = {};
        bool g_CodeFontLoadAttempted[kCodeFontCount] = {};

        // 選択中のコード用フォントを必要になったときに一度だけ読み込む。
        // ImGui 1.92 の動的フォントアトラスなので、起動後でも NewFrame の前なら追加できる。
        void EnsureCodeFontLoaded()
        {
            const int index = static_cast<int>(g_Settings.CodeEditor.Font);
            if (index <= 0 || index >= kCodeFontCount || g_CodeFontLoadAttempted[index])
            {
                return;
            }
            g_CodeFontLoadAttempted[index] = true;

            const CodeFontSource source = GetCodeFontSource(g_Settings.CodeEditor.Font);
            std::error_code error;
            if (!source.Path || !std::filesystem::exists(source.Path, error))
            {
                return;
            }

            ImGuiIO& io = ImGui::GetIO();
            const float size = g_Settings.CodeEditor.FontSize; // 表示時に PushFont でサイズを指定する
            ImFontConfig config;
            config.FontNo = source.FaceIndex;
            config.PixelSnapH = true;
            ImFont* font = io.Fonts->AddFontFromFileTTF(source.Path, size, &config, io.Fonts->GetGlyphRangesJapanese());
            if (!font)
            {
                return;
            }

            if (source.NeedsJapaneseFallback)
            {
                // コメントや文字列の日本語が「?」にならないよう、日本語フォントを結合する
                for (FontChoice japanese : {FontChoice::YuGothic, FontChoice::Meiryo, FontChoice::MsGothic})
                {
                    int faceIndex = 0;
                    const char* path = FontPath(japanese, faceIndex);
                    if (!path || !std::filesystem::exists(path, error))
                    {
                        continue;
                    }
                    ImFontConfig merge;
                    merge.FontNo = faceIndex;
                    merge.MergeMode = true;
                    merge.PixelSnapH = true;
                    if (io.Fonts->AddFontFromFileTTF(path, size, &merge, io.Fonts->GetGlyphRangesJapanese()))
                    {
                        break;
                    }
                }
            }
            g_CodeFonts[index] = font;
        }

        // 設定ファイルのキー・表示名と、CodeEditorSettings の色メンバーの対応表
        struct CodeColorEntry
        {
            const char* Key;
            const char* Label;
            ImVec4 CodeEditorSettings::*Member;
            bool IsSyntaxColor; // シンタックスハイライトをオフにすると使われない色
        };

        constexpr CodeColorEntry kCodeColors[] = {
            {"code_text", "文字（通常）", &CodeEditorSettings::Text, false},
            {"code_background", "背景", &CodeEditorSettings::Background, false},
            {"code_line_number", "行番号", &CodeEditorSettings::LineNumber, false},
            {"code_current_line_number", "行番号（カーソル行）", &CodeEditorSettings::CurrentLineNumber, false},
            {"code_keyword", "キーワード", &CodeEditorSettings::Keyword, true},
            {"code_control_flow", "制御構文（if / for / return）", &CodeEditorSettings::ControlFlow, true},
            {"code_type", "型・名前空間", &CodeEditorSettings::Type, true},
            {"code_function", "関数呼び出し", &CodeEditorSettings::Function, true},
            {"code_member", "メンバー（.xxx / self）", &CodeEditorSettings::Member, true},
            {"code_number", "数値", &CodeEditorSettings::Number, true},
            {"code_string", "文字列", &CodeEditorSettings::String, true},
            {"code_comment", "コメント", &CodeEditorSettings::Comment, true},
            {"code_attribute", "属性（@editable など）", &CodeEditorSettings::Attribute, true},
        };

        bool ParseColor(const std::string& value, ImVec4& outColor)
        {
            float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
            const int count = sscanf_s(value.c_str(), "%f,%f,%f,%f", &r, &g, &b, &a);
            if (count < 3)
            {
                return false;
            }
            outColor = ImVec4(r, g, b, count >= 4 ? a : 1.0f);
            return true;
        }

        // コードエディターのキーなら読み込んで true を返す
        bool ParseCodeEditorKey(const std::string& key, const std::string& value)
        {
            auto& code = g_Settings.CodeEditor;
            if (key == "code_font")
            {
                code.Font = static_cast<CodeFontChoice>(atoi(value.c_str()));
                return true;
            }
            if (key == "code_font_size")
            {
                code.FontSize = strtof(value.c_str(), nullptr);
                return true;
            }
            if (key == "code_syntax_highlight")
            {
                code.SyntaxHighlight = (value == "1" || value == "true");
                return true;
            }
            if (key == "code_open_in_visual_studio")
            {
                code.OpenInVisualStudio = (value == "1" || value == "true");
                return true;
            }
            for (const auto& entry : kCodeColors)
            {
                if (key == entry.Key)
                {
                    ParseColor(value, code.*entry.Member);
                    return true;
                }
            }
            return false;
        }

        // ギズモの色：設定ファイルのキー・表示名と、GizmoSettings の色メンバーの対応表
        struct GizmoColorEntry
        {
            const char* Key;
            const char* Label;
            ImVec4 GizmoSettings::*Member;
        };

        constexpr GizmoColorEntry kGizmoColors[] = {
            {"gizmo_collider_color", "コライダー", &GizmoSettings::ColliderColor},
            {"gizmo_trigger_color", "トリガー（Is Trigger）", &GizmoSettings::TriggerColor},
            {"gizmo_contact_color", "接触点（再生中）", &GizmoSettings::ContactColor},
        };

        // ギズモのキーなら読み込んで true を返す
        bool ParseGizmoKey(const std::string& key, const std::string& value)
        {
            auto& gizmos = g_Settings.Gizmos;
            const bool flag = (value == "1" || value == "true");
            if (key == "gizmo_enabled")
            {
                gizmos.Enabled = flag;
                return true;
            }
            if (key == "gizmo_colliders")
            {
                gizmos.Colliders = static_cast<ColliderGizmoMode>(atoi(value.c_str()));
                return true;
            }
            if (key == "gizmo_line_thickness")
            {
                gizmos.LineThickness = strtof(value.c_str(), nullptr);
                return true;
            }
            if (key == "gizmo_unselected_opacity")
            {
                gizmos.UnselectedOpacity = strtof(value.c_str(), nullptr);
                return true;
            }
            if (key == "gizmo_contacts")
            {
                gizmos.ShowContacts = flag;
                return true;
            }
            if (key == "gizmo_play_mode")
            {
                gizmos.ShowInPlayMode = flag;
                return true;
            }
            if (key == "gizmo_game_view")
            {
                gizmos.ShowInGameView = flag;
                return true;
            }
            for (const auto& entry : kGizmoColors)
            {
                if (key == entry.Key)
                {
                    ParseColor(value, gizmos.*entry.Member);
                    return true;
                }
            }
            return false;
        }

        void SerializeGizmos(std::ostringstream& out)
        {
            const auto& gizmos = g_Settings.Gizmos;
            out << "gizmo_enabled=" << (gizmos.Enabled ? 1 : 0) << "\n";
            out << "gizmo_colliders=" << static_cast<int>(gizmos.Colliders) << "\n";
            out << "gizmo_line_thickness=" << gizmos.LineThickness << "\n";
            out << "gizmo_unselected_opacity=" << gizmos.UnselectedOpacity << "\n";
            out << "gizmo_contacts=" << (gizmos.ShowContacts ? 1 : 0) << "\n";
            out << "gizmo_play_mode=" << (gizmos.ShowInPlayMode ? 1 : 0) << "\n";
            out << "gizmo_game_view=" << (gizmos.ShowInGameView ? 1 : 0) << "\n";
            for (const auto& entry : kGizmoColors)
            {
                const ImVec4& color = gizmos.*entry.Member;
                out << entry.Key << "=" << color.x << "," << color.y << "," << color.z << "," << color.w << "\n";
            }
        }

        void SanitizeGizmos()
        {
            auto& gizmos = g_Settings.Gizmos;
            if (static_cast<int>(gizmos.Colliders) < 0 || gizmos.Colliders >= ColliderGizmoMode::Count)
            {
                gizmos.Colliders = ColliderGizmoMode::All;
            }
            gizmos.LineThickness =
                std::isfinite(gizmos.LineThickness) ? std::clamp(gizmos.LineThickness, 0.5f, 6.0f) : 1.5f;
            gizmos.UnselectedOpacity =
                std::isfinite(gizmos.UnselectedOpacity) ? std::clamp(gizmos.UnselectedOpacity, 0.05f, 1.0f) : 0.45f;
            for (const auto& entry : kGizmoColors)
            {
                ImVec4& color = gizmos.*entry.Member;
                for (float* channel : {&color.x, &color.y, &color.z, &color.w})
                {
                    *channel = std::isfinite(*channel) ? std::clamp(*channel, 0.0f, 1.0f) : 1.0f;
                }
            }
        }

        void SerializeCodeEditor(std::ostringstream& out)
        {
            const auto& code = g_Settings.CodeEditor;
            out << "code_font=" << static_cast<int>(code.Font) << "\n";
            out << "code_font_size=" << code.FontSize << "\n";
            out << "code_syntax_highlight=" << (code.SyntaxHighlight ? 1 : 0) << "\n";
            out << "code_open_in_visual_studio=" << (code.OpenInVisualStudio ? 1 : 0) << "\n";
            for (const auto& entry : kCodeColors)
            {
                const ImVec4& color = code.*entry.Member;
                out << entry.Key << "=" << color.x << "," << color.y << "," << color.z << "," << color.w << "\n";
            }
        }

        void SanitizeCodeEditor()
        {
            auto& code = g_Settings.CodeEditor;
            if (static_cast<int>(code.Font) < 0 || code.Font >= CodeFontChoice::Count)
            {
                code.Font = CodeFontChoice::EditorFont;
            }
            code.FontSize = std::isfinite(code.FontSize) ? std::clamp(code.FontSize, 10.0f, 40.0f) : 16.0f;
            for (const auto& entry : kCodeColors)
            {
                ImVec4& color = code.*entry.Member;
                for (float* channel : {&color.x, &color.y, &color.z})
                {
                    *channel = std::isfinite(*channel) ? std::clamp(*channel, 0.0f, 1.0f) : 1.0f;
                }
                color.w = 1.0f;
            }
        }

        std::string Serialize()
        {
            const auto& s = g_Settings;
            std::ostringstream out;
            out << "theme_v2=" << static_cast<int>(s.Theme) << "\n";
            out << "custom_accent=" << (s.CustomAccent ? 1 : 0) << "\n";
            out << "accent=" << s.Accent.x << "," << s.Accent.y << "," << s.Accent.z << "\n";
            out << "ui_scale=" << s.UiScale << "\n";
            out << "rounding=" << s.Rounding << "\n";
            out << "compact_v2=" << (s.Compact ? 1 : 0) << "\n";
            out << "font=" << static_cast<int>(s.Font) << "\n";
            out << "font_size=" << s.FontSize << "\n";
            out << "toolbar=" << (s.ShowToolbar ? 1 : 0) << "\n";
            out << "statusbar=" << (s.ShowStatusBar ? 1 : 0) << "\n";
            // #1 既定をオフにしたので旧キー（area_headers）は読まない
            out << "area_headers_v2=" << (s.ShowAreaHeaders ? 1 : 0) << "\n";
            out << "toasts=" << (s.ShowToasts ? 1 : 0) << "\n";
            out << "toast_success=" << (s.ToastOnSuccess ? 1 : 0) << "\n";
            out << "nav_gizmo=" << (s.ShowNavigationGizmo ? 1 : 0) << "\n";
            out << "viewport_stats_v2=" << (s.ShowViewportStats ? 1 : 0) << "\n";
            out << "outliner_type=" << (s.ShowOutlinerTypeColumn ? 1 : 0) << "\n";
            out << "undo_limit=" << s.UndoLimit << "\n";
            out << "viewport_axis=" << (s.ShowViewportAxis ? 1 : 0) << "\n";
            out << "viewport_speed=" << (s.ShowViewportSpeed ? 1 : 0) << "\n";
            out << "viewport_view_mode=" << static_cast<int>(s.ViewportViewMode) << "\n";
            out << "editor_camera_speed=" << s.EditorCameraSpeed << "\n";
            out << "asset_tree=" << (s.AssetFolderTree ? 1 : 0) << "\n";
            out << "asset_tree_width=" << s.AssetTreeWidth << "\n";
            out << "asset_list_view=" << (s.AssetListView ? 1 : 0) << "\n";
            out << "asset_type_filter=" << static_cast<int>(s.AssetTypeFilter) << "\n";
            out << "asset_hide_companions=" << (s.AssetHideCompanions ? 1 : 0) << "\n";
            out << "asset_favorites=" << s.AssetFavorites << "\n";
            out << "asset_recent=" << s.AssetRecent << "\n";
            out << "snap_t=" << (s.Snap.Translate ? 1 : 0) << "\n";
            out << "snap_r=" << (s.Snap.Rotate ? 1 : 0) << "\n";
            out << "snap_s=" << (s.Snap.Scale ? 1 : 0) << "\n";
            out << "snap_t_step=" << s.Snap.TranslateStep << "\n";
            out << "snap_r_step=" << s.Snap.RotateStep << "\n";
            out << "snap_s_step=" << s.Snap.ScaleStep << "\n";
            SerializeCodeEditor(out);
            SerializeGizmos(out);
            return out.str();
        }

        float ParseFloat(const std::string& value, float fallback)
        {
            char* end = nullptr;
            const float parsed = strtof(value.c_str(), &end);
            return (end != value.c_str() && std::isfinite(parsed)) ? parsed : fallback;
        }

        bool ParseBool(const std::string& value)
        {
            return value == "1" || value == "true";
        }

        void Sanitize()
        {
            auto& s = g_Settings;
            if (static_cast<int>(s.Theme) < 0 || s.Theme >= ThemePreset::Count)
            {
                s.Theme = ThemePreset::Original;
            }
            if (static_cast<int>(s.Font) < 0 || s.Font >= FontChoice::Count)
            {
                s.Font = FontChoice::Auto;
            }
            s.UiScale = std::clamp(s.UiScale, 0.75f, 2.0f);
            s.Rounding = std::clamp(s.Rounding, 0.0f, 8.0f);
            s.FontSize = std::clamp(s.FontSize, 12.0f, 24.0f);
            s.UndoLimit = std::clamp(s.UndoLimit, 5, 200);
            if (static_cast<int>(s.ViewportViewMode) < 0 || s.ViewportViewMode >= ViewMode::Count)
            {
                s.ViewportViewMode = ViewMode::Lit;
            }
            if (static_cast<int>(s.AssetTypeFilter) < 0 || s.AssetTypeFilter >= AssetFilter::Count)
            {
                s.AssetTypeFilter = AssetFilter::All;
            }
            s.EditorCameraSpeed = std::clamp(s.EditorCameraSpeed, 0.03125f, 32.0f);
            s.AssetTreeWidth = std::clamp(s.AssetTreeWidth, 100.0f, 600.0f);
            s.Snap.TranslateStep = std::clamp(s.Snap.TranslateStep, 0.001f, 1000.0f);
            s.Snap.RotateStep = std::clamp(s.Snap.RotateStep, 0.1f, 180.0f);
            s.Snap.ScaleStep = std::clamp(s.Snap.ScaleStep, 0.001f, 10.0f);
            for (float* channel : {&s.Accent.x, &s.Accent.y, &s.Accent.z})
            {
                *channel = std::clamp(*channel, 0.0f, 1.0f);
            }
            s.Accent.w = 1.0f;
            SanitizeCodeEditor();
            SanitizeGizmos();
        }

        bool SnapStepCombo(const char* label, float& value, const float* steps, int count, const char* format)
        {
            char preview[32];
            snprintf(preview, sizeof(preview), format, value);
            bool changed = false;
            if (ImGui::BeginCombo(label, preview))
            {
                for (int i = 0; i < count; ++i)
                {
                    char item[32];
                    snprintf(item, sizeof(item), format, steps[i]);
                    if (ImGui::Selectable(item, fabsf(steps[i] - value) < 1e-5f))
                    {
                        value = steps[i];
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            return changed;
        }
    } // namespace

    Settings& Get()
    {
        return g_Settings;
    }

    const char* ThemeName(ThemePreset preset)
    {
        switch (preset)
        {
            case ThemePreset::Unreal:
                return "Unreal（UE5 ダーク）";
            case ThemePreset::Blender:
                return "Blender（4.x ダーク）";
            case ThemePreset::Unity:
                return "Unity（Pro スキン）";
            case ThemePreset::Midnight:
                return "Midnight（シアン）";
            case ThemePreset::Light:
                return "Light（ライト）";
            case ThemePreset::Original:
                return "Render オリジナル（琥珀）";
            default:
                return "?";
        }
    }

    const char* FontName(FontChoice font)
    {
        switch (font)
        {
            case FontChoice::Auto:
                return "自動（游ゴシック → メイリオ → MS ゴシック）";
            case FontChoice::YuGothic:
                return "游ゴシック";
            case FontChoice::Meiryo:
                return "メイリオ";
            case FontChoice::MsGothic:
                return "MS ゴシック";
            default:
                return "?";
        }
    }

    const char* CodeFontName(CodeFontChoice font)
    {
        switch (font)
        {
            case CodeFontChoice::EditorFont:
                return "エディターと同じフォント";
            case CodeFontChoice::Consolas:
                return "Consolas（等幅・日本語は結合）";
            case CodeFontChoice::CascadiaMono:
                return "Cascadia Mono（等幅・日本語は結合）";
            case CodeFontChoice::BizUdGothic:
                return "BIZ UDゴシック（等幅）";
            case CodeFontChoice::MsGothic:
                return "MS ゴシック（等幅）";
            default:
                return "?";
        }
    }

    ImFont* CodeEditorFont()
    {
        const int index = static_cast<int>(g_Settings.CodeEditor.Font);
        if (index <= 0 || index >= kCodeFontCount)
        {
            return nullptr;
        }
        return g_CodeFonts[index];
    }

    void Load()
    {
        g_Settings = {};
        std::ifstream input(kPreferencesPath);
        if (input)
        {
            std::string line;
            auto& s = g_Settings;
            while (std::getline(input, line))
            {
                const auto separator = line.find('=');
                if (separator == std::string::npos)
                {
                    continue;
                }
                const std::string key = line.substr(0, separator);
                const std::string value = line.substr(separator + 1);
                // 独自テーマを既定にしたので、旧キー（theme / compact）は読まない
                if (key == "theme_v2")
                    s.Theme = static_cast<ThemePreset>(atoi(value.c_str()));
                else if (key == "custom_accent")
                    s.CustomAccent = ParseBool(value);
                else if (key == "accent")
                {
                    float r = s.Accent.x, g = s.Accent.y, b = s.Accent.z;
                    if (sscanf_s(value.c_str(), "%f,%f,%f", &r, &g, &b) == 3)
                    {
                        s.Accent = ImVec4(r, g, b, 1.0f);
                    }
                }
                else if (key == "ui_scale")
                    s.UiScale = ParseFloat(value, s.UiScale);
                else if (key == "rounding")
                    s.Rounding = ParseFloat(value, s.Rounding);
                else if (key == "compact_v2")
                    s.Compact = ParseBool(value);
                else if (key == "font")
                    s.Font = static_cast<FontChoice>(atoi(value.c_str()));
                else if (key == "font_size")
                    s.FontSize = ParseFloat(value, s.FontSize);
                else if (key == "toolbar")
                    s.ShowToolbar = ParseBool(value);
                else if (key == "statusbar")
                    s.ShowStatusBar = ParseBool(value);
                else if (key == "area_headers_v2")
                    s.ShowAreaHeaders = ParseBool(value);
                else if (key == "viewport_axis")
                    s.ShowViewportAxis = ParseBool(value);
                else if (key == "viewport_speed")
                    s.ShowViewportSpeed = ParseBool(value);
                else if (key == "viewport_view_mode")
                    s.ViewportViewMode = static_cast<ViewMode>(atoi(value.c_str()));
                else if (key == "editor_camera_speed")
                    s.EditorCameraSpeed = ParseFloat(value, s.EditorCameraSpeed);
                else if (key == "asset_tree")
                    s.AssetFolderTree = ParseBool(value);
                else if (key == "asset_tree_width")
                    s.AssetTreeWidth = ParseFloat(value, s.AssetTreeWidth);
                else if (key == "asset_list_view")
                    s.AssetListView = ParseBool(value);
                else if (key == "asset_type_filter")
                    s.AssetTypeFilter = static_cast<AssetFilter>(atoi(value.c_str()));
                else if (key == "asset_hide_companions")
                    s.AssetHideCompanions = ParseBool(value);
                else if (key == "asset_favorites")
                    s.AssetFavorites = value;
                else if (key == "asset_recent")
                    s.AssetRecent = value;
                else if (key == "toasts")
                    s.ShowToasts = ParseBool(value);
                else if (key == "toast_success")
                    s.ToastOnSuccess = ParseBool(value);
                else if (key == "nav_gizmo")
                    s.ShowNavigationGizmo = ParseBool(value);
                else if (key == "viewport_stats_v2")
                    s.ShowViewportStats = ParseBool(value);
                else if (key == "outliner_type")
                    s.ShowOutlinerTypeColumn = ParseBool(value);
                else if (key == "undo_limit")
                    s.UndoLimit = atoi(value.c_str());
                else if (key == "snap_t")
                    s.Snap.Translate = ParseBool(value);
                else if (key == "snap_r")
                    s.Snap.Rotate = ParseBool(value);
                else if (key == "snap_s")
                    s.Snap.Scale = ParseBool(value);
                else if (key == "snap_t_step")
                    s.Snap.TranslateStep = ParseFloat(value, s.Snap.TranslateStep);
                else if (key == "snap_r_step")
                    s.Snap.RotateStep = ParseFloat(value, s.Snap.RotateStep);
                else if (key == "snap_s_step")
                    s.Snap.ScaleStep = ParseFloat(value, s.Snap.ScaleStep);
                else if (!ParseCodeEditorKey(key, value))
                    ParseGizmoKey(key, value);
            }
        }
        Sanitize();
        g_LastSaved = Serialize();
        g_StyleDirty = true;
    }

    void LoadFonts()
    {
        ImGuiIO& io = ImGui::GetIO();
        const float size = g_Settings.FontSize;
        std::error_code error;

        const FontChoice order[] = {FontChoice::YuGothic, FontChoice::Meiryo, FontChoice::MsGothic};
        ImFont* primary = nullptr;
        auto tryLoad = [&](FontChoice choice) {
            int faceIndex = 0;
            const char* path = FontPath(choice, faceIndex);
            if (!path || !std::filesystem::exists(path, error))
            {
                return false;
            }
            ImFontConfig config;
            config.FontNo = faceIndex;
            config.PixelSnapH = true;
#if IMGUI_VERSION_NUM >= 19200
            // #13 記号は日本語フォントの字形を使わず、下で結合する Segoe UI Symbol に統一する
            //  （日本語フォントにある ↻ ⊕ などと無い ⤢ ✥ などで見た目が混ざらないように）
            static const ImWchar kExcludeSymbols[] = {0x2190, 0x21FF, 0x2300, 0x23FF, 0x25A0, 0x25FF,
                                                      0x2600, 0x26FF, 0x2700, 0x27BF, 0x2900, 0x297F, 0};
            config.GlyphExcludeRanges = kExcludeSymbols;
#endif
            primary = io.Fonts->AddFontFromFileTTF(path, size, &config, io.Fonts->GetGlyphRangesJapanese());
            return primary != nullptr;
        };
        if (g_Settings.Font != FontChoice::Auto)
        {
            tryLoad(g_Settings.Font);
        }
        for (FontChoice choice : order)
        {
            if (primary)
            {
                break;
            }
            tryLoad(choice);
        }
        if (!primary)
        {
            io.Fonts->AddFontDefault();
        }

        // アイコン用のグリフ（矢印 / 図形 / 記号）を Segoe UI Symbol から補完する。
        // ImGui 1.92 以降は不足グリフを動的に読み込むため範囲指定は従来版のためのもの。
        static const ImWchar kSymbolRanges[] = {
            0x2000, 0x206F, // 一般句読点
            0x2190, 0x21FF, // 矢印
            0x2200, 0x22FF, // 数学記号
            0x2300, 0x23FF, // その他の技術記号（⏸ ⏹ ⏭ ⌕）
            0x2460, 0x24FF, // 囲み英数字
            0x2500, 0x257F, // 罫線
            0x25A0, 0x25FF, // 幾何学模様（▶ ■ ● ◆）
            0x2600, 0x26FF, // その他の記号（☀ ⚙）
            0x2700, 0x27BF, // 装飾記号（✓ ✕ ✥）
            0x2900, 0x297F, // 補助矢印（⤢）
            0,
        };
        const char* symbolPath = "C:\\Windows\\Fonts\\seguisym.ttf";
        if (primary && std::filesystem::exists(symbolPath, error))
        {
            ImFontConfig symbols;
            symbols.MergeMode = true;
            symbols.PixelSnapH = true;
            io.Fonts->AddFontFromFileTTF(symbolPath, size, &symbols, kSymbolRanges);
        }
        // #13 アイコンフォント（Segoe Fluent Icons / Segoe MDL2 Assets）を私用領域に結合する
        EditorIcons::g_IconFont = false;
        if (primary)
        {
            static const ImWchar kIconRanges[] = {0xE700, 0xF8FF, 0};
            for (const char* iconPath : EditorIcons::kIconFontPaths)
            {
                if (!std::filesystem::exists(iconPath, error))
                {
                    continue;
                }
                ImFontConfig icons;
                icons.MergeMode = true;
                icons.PixelSnapH = true;
                icons.GlyphMinAdvanceX = size; // 等幅にしてボタン幅を揃える
                icons.GlyphOffset = ImVec2(0.0f, size * 0.12f);
                if (io.Fonts->AddFontFromFileTTF(iconPath, size * 0.9f, &icons, kIconRanges))
                {
                    EditorIcons::g_IconFont = true;
                    break;
                }
            }
        }
    }

    void MarkStyleDirty()
    {
        g_StyleDirty = true;
    }

    void ApplyPending()
    {
        // コード用フォントの切り替えは再起動せずに反映する（未読み込みのときだけ追加する）
        EnsureCodeFontLoaded();
        if (g_StyleDirty)
        {
            ApplyNow();
        }
    }

    void ApplyNow()
    {
        g_StyleDirty = false;
        Sanitize();
        const auto& s = g_Settings;
        g_Palette = MakePalette(s.Theme);
        if (s.CustomAccent)
        {
            g_Palette.Accent = s.Accent;
        }
        const Palette& p = g_Palette;

        ImGuiStyle& style = ImGui::GetStyle();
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
        c[ImGuiCol_Separator] = Lerp(p.Window, p.Text, IsLightTheme() ? 0.22f : 0.13f);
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
        c[ImGuiCol_TableBorderLight] = Lerp(p.Window, p.Text, IsLightTheme() ? 0.14f : 0.08f);
        c[ImGuiCol_TreeLines] = Lerp(p.Window, p.Text, IsLightTheme() ? 0.25f : 0.18f);
        c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
        c[ImGuiCol_TableRowBgAlt] = IsLightTheme() ? ImVec4(0, 0, 0, 0.035f) : ImVec4(1, 1, 1, 0.025f);
        c[ImGuiCol_TextSelectedBg] = WithAlpha(accent, 0.40f);
        c[ImGuiCol_DragDropTarget] = accentHover;
        c[ImGuiCol_NavCursor] = accent;
        c[ImGuiCol_NavWindowingHighlight] = ImVec4(1, 1, 1, 0.7f);
        c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.45f);
        c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);

        const float rounding = s.Rounding;
        // 余白の基準値（コンパクト / 標準）。行の高さを揃え、クリック対象が小さくなりすぎないようにする
        style.WindowPadding = s.Compact ? ImVec2(8.0f, 6.0f) : ImVec2(10.0f, 8.0f);
        style.FramePadding = s.Compact ? ImVec2(6.0f, 3.0f) : ImVec2(8.0f, 4.0f);
        style.CellPadding = s.Compact ? ImVec2(4.0f, 3.0f) : ImVec2(6.0f, 4.0f);
        style.ItemSpacing = s.Compact ? ImVec2(6.0f, 4.0f) : ImVec2(8.0f, 6.0f);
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
        style.ScaleAllSizes(s.UiScale);

#if IMGUI_VERSION_NUM >= 19200
        style.FontScaleMain = s.UiScale;
#else
        ImGui::GetIO().FontGlobalScale = s.UiScale;
#endif
    }

    void Save()
    {
        const std::string contents = Serialize();
        std::error_code error;
        std::filesystem::create_directories("Save", error);
        const std::string temporary = std::string(kPreferencesPath) + ".tmp";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output)
            {
                return;
            }
            output << contents;
            if (!output)
            {
                return;
            }
        }
        std::filesystem::rename(temporary, kPreferencesPath, error);
        if (error)
        {
            std::filesystem::remove(kPreferencesPath, error);
            std::filesystem::rename(temporary, kPreferencesPath, error);
        }
        if (!error)
        {
            g_LastSaved = contents;
        }
    }

    void SaveIfChanged()
    {
        if (Serialize() != g_LastSaved)
        {
            Save();
        }
    }

    ImVec4 Accent()
    {
        return g_Palette.Accent;
    }

    ImU32 AccentU32(float alpha)
    {
        return ImGui::GetColorU32(WithAlpha(g_Palette.Accent, alpha));
    }

    ImVec4 AccentHovered()
    {
        return Lerp(g_Palette.Accent, ImVec4(1, 1, 1, 1), 0.15f);
    }

    ImVec4 AccentActive()
    {
        return Lerp(g_Palette.Accent, ImVec4(0, 0, 0, 1), 0.15f);
    }

    ImVec4 TextColor()
    {
        return g_Palette.Text;
    }

    ImVec4 TextDim()
    {
        return g_Palette.TextDim;
    }

    ImVec4 PanelDark()
    {
        return g_Palette.Menu;
    }

    ImVec4 Success()
    {
        return ImVec4(0.36f, 0.80f, 0.45f, 1.0f);
    }

    ImVec4 Warning()
    {
        return ImVec4(0.98f, 0.72f, 0.20f, 1.0f);
    }

    ImVec4 Error()
    {
        return ImVec4(0.96f, 0.36f, 0.33f, 1.0f);
    }

    bool IsLightTheme()
    {
        return g_Settings.Theme == ThemePreset::Light;
    }

    ImVec4 OverlayBg()
    {
        return IsLightTheme() ? ImVec4(0.96f, 0.96f, 0.96f, 0.82f) : ImVec4(0.08f, 0.08f, 0.08f, 0.72f);
    }

    ImVec4 OverlayText()
    {
        return IsLightTheme() ? ImVec4(0.10f, 0.10f, 0.10f, 1.0f) : ImVec4(0.92f, 0.92f, 0.92f, 1.0f);
    }

    ImVec4 Selection()
    {
        return Accent();
    }

    ImVec4 PrefabColor()
    {
        return IsLightTheme() ? ImVec4(0.10f, 0.40f, 0.85f, 1.0f) : ImVec4(0.45f, 0.72f, 1.0f, 1.0f);
    }

    ImVec4 Favorite()
    {
        return ImVec4(1.0f, 0.78f, 0.20f, 1.0f);
    }

    namespace
    {
        // セクション見出しの帯の色（パネルより一段明るいニュートラル。ホバー・押下だけアクセントを混ぜる）
        void PushSectionHeaderColors()
        {
            const Palette& p = g_Palette;
            const ImVec4 band = Lerp(p.Window, p.Button, IsLightTheme() ? 0.85f : 0.62f);
            ImGui::PushStyleColor(ImGuiCol_Header, band);
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Lerp(band, p.Accent, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, Lerp(band, p.Accent, 0.32f));
        }
    } // namespace

    bool SectionHeader(const char* label, ImGuiTreeNodeFlags flags)
    {
        PushSectionHeaderColors();
        const bool open = ImGui::CollapsingHeader(label, flags);
        ImGui::PopStyleColor(3);
        return open;
    }

    bool SectionHeader(const char* label, bool* visible, ImGuiTreeNodeFlags flags)
    {
        PushSectionHeaderColors();
        const bool open = ImGui::CollapsingHeader(label, visible, flags);
        ImGui::PopStyleColor(3);
        return open;
    }

    float PropertyLabelWidth(float availableWidth)
    {
        // 狭いパネルでも値の欄が残るよう、ラベルは最大 40% まで。広いパネルでは読みやすい幅で止める
        const float scale = g_Settings.UiScale;
        const float preferred = availableWidth * 0.40f;
        return std::clamp(preferred, (std::min)(64.0f * scale, preferred), 190.0f * scale);
    }

    const char* ViewModeName(ViewMode mode)
    {
        switch (mode)
        {
            case ViewMode::Lit:
                return "ライティングあり";
            case ViewMode::Unlit:
                return "ライティングなし（ベースカラー）";
            case ViewMode::Normal:
                return "ワールド法線";
            case ViewMode::Depth:
                return "深度";
            case ViewMode::Material:
                return "マテリアル（金属 / 粗さ / フレネル）";
            case ViewMode::Emission:
                return "発光";
            case ViewMode::AO:
                return "マテリアル AO";
            case ViewMode::Velocity:
                return "ベロシティ";
            default:
                return "?";
        }
    }

    const char* AssetFilterName(AssetFilter filter)
    {
        switch (filter)
        {
            case AssetFilter::All:
                return "すべて";
            case AssetFilter::Folder:
                return "フォルダ";
            case AssetFilter::Material:
                return "マテリアル";
            case AssetFilter::Texture:
                return "テクスチャ";
            case AssetFilter::Mesh:
                return "メッシュ";
            case AssetFilter::Scene:
                return "シーン";
            case AssetFilter::Other:
                return "その他";
            default:
                return "?";
        }
    }

    std::vector<std::string> SplitList(const std::string& list)
    {
        std::vector<std::string> items;
        size_t start = 0;
        while (start <= list.size())
        {
            const size_t end = list.find('|', start);
            const std::string item = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!item.empty())
            {
                items.push_back(item);
            }
            if (end == std::string::npos)
            {
                break;
            }
            start = end + 1;
        }
        return items;
    }

    std::string JoinList(const std::vector<std::string>& items)
    {
        std::string joined;
        for (const auto& item : items)
        {
            if (!joined.empty())
            {
                joined += '|';
            }
            joined += item;
        }
        return joined;
    }

    ImU32 AxisColor(int axis, float alpha)
    {
        // Blender / UE と同じ X=赤, Y=緑, Z=青
        static const ImVec4 colors[] = {ImVec4(0.93f, 0.27f, 0.32f, 1.0f), ImVec4(0.53f, 0.82f, 0.17f, 1.0f),
                                        ImVec4(0.20f, 0.52f, 0.96f, 1.0f)};
        return ImGui::GetColorU32(WithAlpha(colors[std::clamp(axis, 0, 2)], alpha));
    }

    void DrawPreferencesContent()
    {
        auto& s = g_Settings;
        bool styleChanged = false;

        if (ImGui::BeginTabBar("PreferencesTabs"))
        {
            if (ImGui::BeginTabItem("外観"))
            {
                ImGui::SeparatorText("テーマ");
                int theme = static_cast<int>(s.Theme);
                const int themeCount = static_cast<int>(ThemePreset::Count);
                for (int i = 0; i < themeCount; ++i)
                {
                    const Palette preview = MakePalette(static_cast<ThemePreset>(i));
                    ImGui::PushID(i);
                    const ImVec2 start = ImGui::GetCursorScreenPos();
                    const float swatch = ImGui::GetFrameHeight();
                    if (ImGui::Selectable("##Theme", theme == i, 0, ImVec2(0.0f, swatch)))
                    {
                        s.Theme = static_cast<ThemePreset>(i);
                        styleChanged = true;
                    }
                    ImDrawList* draw = ImGui::GetWindowDrawList();
                    const ImVec4 swatches[] = {preview.Menu, preview.Window, preview.Button, preview.Accent};
                    for (int k = 0; k < 4; ++k)
                    {
                        const ImVec2 a(start.x + 4.0f + k * (swatch * 0.8f), start.y + 3.0f);
                        draw->AddRectFilled(a, ImVec2(a.x + swatch * 0.8f - 2.0f, a.y + swatch - 6.0f),
                                            ImGui::GetColorU32(swatches[k]), 2.0f);
                    }
                    draw->AddText(ImVec2(start.x + 12.0f + 4 * swatch * 0.8f,
                                         start.y + (swatch - ImGui::GetTextLineHeight()) * 0.5f),
                                  ImGui::GetColorU32(ImGuiCol_Text), ThemeName(static_cast<ThemePreset>(i)));
                    ImGui::PopID();
                }

                ImGui::SeparatorText("アクセントカラー");
                styleChanged |= ImGui::Checkbox("カスタムアクセントを使う", &s.CustomAccent);
                ImGui::BeginDisabled(!s.CustomAccent);
                ImGui::SameLine();
                float accent[3] = {s.Accent.x, s.Accent.y, s.Accent.z};
                if (ImGui::ColorEdit3("##Accent", accent, ImGuiColorEditFlags_NoInputs))
                {
                    s.Accent = ImVec4(accent[0], accent[1], accent[2], 1.0f);
                    styleChanged = true;
                }
                ImGui::SameLine();
                static const ImVec4 quickAccents[] = {Rgb(0, 112, 224), Rgb(255, 140, 0), Rgb(71, 114, 179),
                                                      Rgb(46, 174, 209), Rgb(124, 92, 255), Rgb(60, 180, 110)};
                for (int i = 0; i < IM_ARRAYSIZE(quickAccents); ++i)
                {
                    ImGui::PushID(100 + i);
                    if (ImGui::ColorButton("##Quick", quickAccents[i], ImGuiColorEditFlags_NoTooltip,
                                           ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight())))
                    {
                        s.Accent = quickAccents[i];
                        styleChanged = true;
                    }
                    ImGui::PopID();
                    ImGui::SameLine();
                }
                ImGui::NewLine();
                ImGui::EndDisabled();

                ImGui::SeparatorText("サイズ");
                ImGui::SetNextItemWidth(220.0f);
                ImGui::SliderFloat("UI スケール", &s.UiScale, 0.75f, 2.0f, "%.2fx");
                styleChanged |= ImGui::IsItemDeactivatedAfterEdit();
                ImGui::SetNextItemWidth(220.0f);
                ImGui::SliderFloat("角の丸み", &s.Rounding, 0.0f, 8.0f, "%.1f px");
                styleChanged |= ImGui::IsItemDeactivatedAfterEdit();
                styleChanged |= ImGui::Checkbox("コンパクト表示（余白を詰める）", &s.Compact);

                ImGui::SeparatorText("フォント（再起動後に反映）");
                int font = static_cast<int>(s.Font);
                ImGui::SetNextItemWidth(320.0f);
                if (ImGui::BeginCombo("フォント", FontName(s.Font)))
                {
                    for (int i = 0; i < static_cast<int>(FontChoice::Count); ++i)
                    {
                        if (ImGui::Selectable(FontName(static_cast<FontChoice>(i)), font == i))
                        {
                            s.Font = static_cast<FontChoice>(i);
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::SetNextItemWidth(220.0f);
                ImGui::SliderFloat("フォントサイズ", &s.FontSize, 12.0f, 24.0f, "%.0f px");
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("インターフェース"))
            {
                ImGui::Checkbox("メインツールバー", &s.ShowToolbar);
                ImGui::Checkbox("ステータスバー", &s.ShowStatusBar);
                ImGui::Checkbox("パネルヘッダー（エディタータイプ切替）", &s.ShowAreaHeaders);
                ImGui::SetItemTooltip("オフでも、タブの右クリックでエディタータイプを切り替えられます。最大化ボタンはタブバー右端に常に表示されます");
                ImGui::Checkbox("通知トースト", &s.ShowToasts);
                ImGui::BeginDisabled(!s.ShowToasts);
                ImGui::Indent();
                ImGui::Checkbox("成功メッセージも通知する", &s.ToastOnSuccess);
                ImGui::Unindent();
                ImGui::EndDisabled();
                ImGui::Separator();
                ImGui::Checkbox("ビューポート: ナビゲーションギズモ", &s.ShowNavigationGizmo);
                ImGui::Checkbox("ビューポート: 統計オーバーレイ", &s.ShowViewportStats);
                ImGui::Checkbox("アウトライナー: 種類の列", &s.ShowOutlinerTypeColumn);
                ImGui::Checkbox("ビューポート: 左下の XYZ 軸", &s.ShowViewportAxis);
                ImGui::Checkbox("ビューポート: カメラ速度ボタン", &s.ShowViewportSpeed);
                ImGui::Checkbox("コンテンツブラウザ: 付属ファイル（.graph.json など）を隠す", &s.AssetHideCompanions);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("コードエディター"))
            {
                DrawCodeEditorSettingsContent();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("ギズモ"))
            {
                DrawGizmoSettingsContent();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("編集"))
            {
                ImGui::SetNextItemWidth(220.0f);
                ImGui::SliderInt("元に戻す回数", &s.UndoLimit, 5, 200, "%d 回", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip("多くするとメモリ使用量が増えます（各ステップはコンポーネントのスナップショット）");
                ImGui::SeparatorText("スナップ（Ctrl を押している間は反転）");
                static const float translateSteps[] = {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f};
                static const float rotateSteps[] = {1.0f, 5.0f, 10.0f, 15.0f, 22.5f, 30.0f, 45.0f, 90.0f};
                static const float scaleSteps[] = {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
                ImGui::Checkbox("##SnapT", &s.Snap.Translate);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(160.0f);
                SnapStepCombo("移動", s.Snap.TranslateStep, translateSteps, IM_ARRAYSIZE(translateSteps), "%.2f m");
                ImGui::Checkbox("##SnapR", &s.Snap.Rotate);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(160.0f);
                SnapStepCombo("回転", s.Snap.RotateStep, rotateSteps, IM_ARRAYSIZE(rotateSteps), "%.1f°");
                ImGui::Checkbox("##SnapS", &s.Snap.Scale);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(160.0f);
                SnapStepCombo("スケール", s.Snap.ScaleStep, scaleSteps, IM_ARRAYSIZE(scaleSteps), "%.2f");
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::Spacing();
        ImGui::Separator();
        if (ImGui::Button("既定値に戻す"))
        {
            const FontChoice font = s.Font;
            const float fontSize = s.FontSize;
            s = Settings{};
            s.Font = font; // フォントは再起動が必要なので維持する
            s.FontSize = fontSize;
            styleChanged = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("設定は Save/editor_preferences.cfg に自動保存されます");
        if (styleChanged)
        {
            MarkStyleDirty();
        }
    }

    const char* ColliderGizmoModeName(ColliderGizmoMode mode)
    {
        switch (mode)
        {
            case ColliderGizmoMode::Off:
                return "表示しない";
            case ColliderGizmoMode::Selected:
                return "選択中のみ";
            case ColliderGizmoMode::All:
            default:
                return "すべて";
        }
    }

    void DrawGizmoSettingsContent()
    {
        auto& gizmos = g_Settings.Gizmos;
        const float itemWidth = 220.0f;
        ImGui::Checkbox("ギズモを表示", &gizmos.Enabled);
        ImGui::SetItemTooltip("シーンビューに重ねるコライダーや接触点の表示をまとめて切り替えます（表示メニューからも切り替え可）");

        ImGui::BeginDisabled(!gizmos.Enabled);
        ImGui::SeparatorText("コライダー（当たり判定）");
        ImGui::SetNextItemWidth(itemWidth);
        if (ImGui::BeginCombo("表示する対象", ColliderGizmoModeName(gizmos.Colliders)))
        {
            for (int i = 0; i < static_cast<int>(ColliderGizmoMode::Count); ++i)
            {
                const auto mode = static_cast<ColliderGizmoMode>(i);
                if (ImGui::Selectable(ColliderGizmoModeName(mode), gizmos.Colliders == mode))
                {
                    gizmos.Colliders = mode;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("「選択中のみ」は Unity の既定と同じです。「すべて」では選択していないコライダーを薄く描きます");
        ImGui::BeginDisabled(gizmos.Colliders != ColliderGizmoMode::All);
        ImGui::SetNextItemWidth(itemWidth);
        ImGui::SliderFloat("選択していないコライダーの濃さ", &gizmos.UnselectedOpacity, 0.05f, 1.0f, "%.2f",
                           ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
        ImGui::SetNextItemWidth(itemWidth);
        ImGui::SliderFloat("線の太さ", &gizmos.LineThickness, 0.5f, 6.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp);

        ImGui::SeparatorText("再生中");
        ImGui::Checkbox("再生中も表示する", &gizmos.ShowInPlayMode);
        ImGui::BeginDisabled(!gizmos.ShowInPlayMode);
        ImGui::Checkbox("接触点と法線を表示する", &gizmos.ShowContacts);
        ImGui::SetItemTooltip("ぶつかっている（トリガーなら重なっている）点に印を付け、法線を線で描きます");
        ImGui::EndDisabled();
        ImGui::Checkbox("ゲームビューでも表示する", &gizmos.ShowInGameView);
        ImGui::SetItemTooltip("Unity のゲームビューの Gizmos ボタンと同じです");

        ImGui::SeparatorText("色");
        for (const auto& entry : kGizmoColors)
        {
            ImGui::ColorEdit4(entry.Label, &(gizmos.*entry.Member).x,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar);
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        if (ImGui::Button("ギズモの設定を既定値に戻す"))
        {
            gizmos = GizmoSettings{};
        }
    }

    void DrawCodeEditorSettingsContent()
    {
        auto& code = g_Settings.CodeEditor;
        const float itemWidth = 260.0f;

        ImGui::SeparatorText("フォント");
        ImGui::SetNextItemWidth(itemWidth);
        if (ImGui::BeginCombo("フォント##CodeFont", CodeFontName(code.Font)))
        {
            for (int i = 0; i < kCodeFontCount; ++i)
            {
                const auto choice = static_cast<CodeFontChoice>(i);
                if (ImGui::Selectable(CodeFontName(choice), code.Font == choice))
                {
                    code.Font = choice;
                }
            }
            ImGui::EndCombo();
        }
        if (code.Font != CodeFontChoice::EditorFont && g_CodeFontLoadAttempted[static_cast<int>(code.Font)] &&
            !CodeEditorFont())
        {
            ImGui::TextColored(Warning(), "このフォントが見つからないため、エディターのフォントで表示しています");
        }
        ImGui::SetNextItemWidth(itemWidth);
        ImGui::SliderFloat("文字サイズ##CodeFontSize", &code.FontSize, 10.0f, 40.0f, "%.0f px",
                           ImGuiSliderFlags_AlwaysClamp);

        ImGui::SeparatorText("色");
        const ImGuiColorEditFlags colorFlags = ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha;
        for (const auto& entry : kCodeColors)
        {
            if (entry.IsSyntaxColor)
            {
                continue;
            }
            ImGui::ColorEdit3(entry.Label, &(code.*entry.Member).x, colorFlags);
        }

        ImGui::SeparatorText("シンタックスハイライト");
        ImGui::Checkbox("種類ごとに色分けする", &code.SyntaxHighlight);
        ImGui::SetItemTooltip("オフにすると、すべての文字を「文字（通常）」の色で表示します");
        ImGui::BeginDisabled(!code.SyntaxHighlight);
        for (const auto& entry : kCodeColors)
        {
            if (entry.IsSyntaxColor)
            {
                ImGui::ColorEdit3(entry.Label, &(code.*entry.Member).x, colorFlags);
            }
        }
        ImGui::EndDisabled();

        ImGui::SeparatorText("外部エディター");
        ImGui::Checkbox("UNA スクリプトを Visual Studio 2026 で開く", &code.OpenInVisualStudio);
        ImGui::SetItemTooltip("コンテンツブラウザで .una をダブルクリックしたときに Visual Studio 2026 で開きます。\n"
                              "Visual Studio が見つからないときは UNA Code Space で開きます");

        ImGui::Spacing();
        if (ImGui::Button("コードエディターの設定を既定に戻す"))
        {
            code = CodeEditorSettings{};
        }
    }
} // namespace EditorPreferences

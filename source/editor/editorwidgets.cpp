#include "pch.h"
#include "editorpreferences.h"
#include "editoricons.h"
#include "editorqol.h"
#include "spatialupscaler.h"
#include "graphicsdevice.h"
#include "transformmath.h"
#include "imguimanager.h"
#include "geometrygraphruntime.h"
#include "editorwidgets.h"
#include "modelmanager.h"
#include "world.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "dlssupscaler.h"
#include "temporalupscaler.h"
#include "texturemipbias.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <DirectXCollision.h>
#include <ImGuizmo.h>

namespace EditorWidgets
{
    void SameLineIfFits(float nextWidth)
    {
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + nextWidth <= right)
        {
            ImGui::SameLine();
        }
    }

    void NextButtonOnRow(const char* label)
    {
        SameLineIfFits(ImGui::CalcTextSize(label, nullptr, true).x + 2.0f * ImGui::GetStyle().FramePadding.x);
    }

    void NextCheckboxOnRow(const char* label)
    {
        SameLineIfFits(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x +
                       ImGui::CalcTextSize(label, nullptr, true).x);
    }

    void DrawSearchField(const char* id, const char* hint, ImGuiTextFilter& filter)
    {
        ImGui::PushID(id);
        const float clearWidth = ImGui::GetFrameHeight();
        const float fieldWidth = max(1.0f, ImGui::GetContentRegionAvail().x - clearWidth - ImGui::GetStyle().ItemSpacing.x);
        ImGui::SetNextItemWidth(fieldWidth);
        if (ImGui::InputTextWithHint("##Search", hint, filter.InputBuf, IM_ARRAYSIZE(filter.InputBuf)))
        {
            filter.Build();
            // ImGui は最初の肯定条件に一致した時点で返るため、除外条件を先に評価する。
            // これにより "Light,-Spot" と "-Spot,Light" を同じ意味にする。
            if (filter.Filters.Size > 1)
            {
                stable_partition(filter.Filters.begin(), filter.Filters.end(),
                                 [](const ImGuiTextFilter::ImGuiTextRange& range) {
                                     return *range.b == '-';
                                 });
            }
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s\n複数条件: カンマ区切り / 除外: -語句", hint);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!filter.IsActive());
        if (ImGui::Button("X", ImVec2(clearWidth, 0.0f)))
        {
            filter.Clear();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("検索をクリア");
        }
        ImGui::PopID();
    }

    void DrawUpscaleControls()
    {
        const char* modes[] = {"Bilateral", "AMD FidelityFX FSR 1", "NVIDIA Image Scaling",
                               "NVIDIA DLSS Super Resolution", "Custom TSR"};
        int mode = static_cast<int>(RendererSettings::GetUpscaleMode());
        if (ImGui::Combo(EditorProps::RowLabel("アップスケーラー").c_str(), &mode, modes, IM_ARRAYSIZE(modes)))
        {
            RendererSettings::SetUpscaleMode(static_cast<UpscaleMode>(mode));
            RendererState::m_TaaFrameIndex = 0;
            // NIS は 50% 未満を多段（1 段 2 倍まで）で処理するので、FSR と同じ 20% まで下げられる
        }

        if (mode == static_cast<int>(UpscaleMode::Tsr))
        {
            struct TargetResolutionPreset
            {
                const char* Label;
                UINT Width;
                UINT Height;
            };
            static constexpr TargetResolutionPreset kPresets[] = {
                {"ウィンドウに合わせる (自動)", 0, 0},
                {"HD (1280 x 720)", 1280, 720},
                {"Full HD (1920 x 1080)", 1920, 1080},
                {"WQHD (2560 x 1440)", 2560, 1440},
                {"4K UHD (3840 x 2160)", 3840, 2160},
                {"カスタム", 0, 0},
            };
            static constexpr int kCustomPresetIndex = 5;

            const UINT currentTargetWidth = TemporalUpscaler::GetTargetWidth();
            const UINT currentTargetHeight = TemporalUpscaler::GetTargetHeight();
            int presetIndex = kCustomPresetIndex;
            if (!TemporalUpscaler::HasCustomTargetResolution())
            {
                presetIndex = 0;
            }
            else
            {
                for (int i = 1; i < kCustomPresetIndex; ++i)
                {
                    if (currentTargetWidth == kPresets[i].Width && currentTargetHeight == kPresets[i].Height)
                    {
                        presetIndex = i;
                        break;
                    }
                }
            }

            const char* presetLabels[] = {
                kPresets[0].Label, kPresets[1].Label, kPresets[2].Label,
                kPresets[3].Label, kPresets[4].Label, kPresets[5].Label,
            };
            static int s_DraftWidth = 0;
            static int s_DraftHeight = 0;
            static UINT s_SyncedWidth = 0;
            static UINT s_SyncedHeight = 0;
            if (s_SyncedWidth != currentTargetWidth || s_SyncedHeight != currentTargetHeight)
            {
                s_SyncedWidth = currentTargetWidth;
                s_SyncedHeight = currentTargetHeight;
                if (TemporalUpscaler::HasCustomTargetResolution())
                {
                    s_DraftWidth = static_cast<int>(currentTargetWidth);
                    s_DraftHeight = static_cast<int>(currentTargetHeight);
                }
                else
                {
                    s_DraftWidth = static_cast<int>(GraphicsDevice::GetWidth());
                    s_DraftHeight = static_cast<int>(GraphicsDevice::GetHeight());
                }
            }

            if (ImGui::Combo(EditorProps::RowLabel("ターゲット解像度").c_str(), &presetIndex, presetLabels,
                             IM_ARRAYSIZE(presetLabels)))
            {
                if (presetIndex == 0)
                {
                    TemporalUpscaler::SetTargetResolution(0, 0);
                }
                else if (presetIndex == kCustomPresetIndex)
                {
                    UINT initialWidth = currentTargetWidth;
                    UINT initialHeight = currentTargetHeight;
                    if (initialWidth == 0 || initialHeight == 0)
                    {
                        initialWidth = GraphicsDevice::GetWidth();
                        initialHeight = GraphicsDevice::GetHeight();
                    }
                    TemporalUpscaler::SetTargetResolution(initialWidth, initialHeight);
                    s_DraftWidth = static_cast<int>(TemporalUpscaler::GetTargetWidth());
                    s_DraftHeight = static_cast<int>(TemporalUpscaler::GetTargetHeight());
                }
                else
                {
                    TemporalUpscaler::SetTargetResolution(kPresets[presetIndex].Width, kPresets[presetIndex].Height);
                }
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Custom TSR がアップスケールする出力解像度を指定します。\n"
                                  "「ウィンドウに合わせる」ではバックバッファ解像度へアップスケールします。");
            }

            if (TemporalUpscaler::HasCustomTargetResolution())
            {
                int targetSize[2] = {s_DraftWidth, s_DraftHeight};
                const bool enterPressed = ImGui::InputInt2(EditorProps::RowLabel("幅 x 高さ").c_str(), targetSize,
                                                           ImGuiInputTextFlags_EnterReturnsTrue);
                s_DraftWidth = std::clamp(targetSize[0], static_cast<int>(TemporalUpscaler::kMinTargetDimension),
                                          static_cast<int>(TemporalUpscaler::kMaxTargetWidth));
                s_DraftHeight = std::clamp(targetSize[1], static_cast<int>(TemporalUpscaler::kMinTargetDimension),
                                           static_cast<int>(TemporalUpscaler::kMaxTargetHeight));
                const bool applyRequested = enterPressed || ImGui::IsItemDeactivatedAfterEdit();
                const bool draftDiffers = static_cast<UINT>(s_DraftWidth) != TemporalUpscaler::GetTargetWidth() ||
                                          static_cast<UINT>(s_DraftHeight) != TemporalUpscaler::GetTargetHeight();
                if (applyRequested && draftDiffers)
                {
                    TemporalUpscaler::SetTargetResolution(static_cast<UINT>(s_DraftWidth),
                                                          static_cast<UINT>(s_DraftHeight));
                }
                if (draftDiffers)
                {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("適用##TsrTargetRes"))
                    {
                        TemporalUpscaler::SetTargetResolution(static_cast<UINT>(s_DraftWidth),
                                                              static_cast<UINT>(s_DraftHeight));
                    }
                }
            }

            const UINT resolvedOutputWidth = TemporalUpscaler::ResolveOutputWidth(GraphicsDevice::GetWidth());
            const UINT resolvedOutputHeight = TemporalUpscaler::ResolveOutputHeight(GraphicsDevice::GetHeight());
            const float currentScale = RenderConfiguration::GetResolutionScale();
            const UINT resolvedSceneWidth =
                max(static_cast<UINT>(roundf(resolvedOutputWidth * currentScale)), 1u);
            const UINT resolvedSceneHeight =
                max(static_cast<UINT>(roundf(resolvedOutputHeight * currentScale)), 1u);
            const float upscaleRatio =
                static_cast<float>(resolvedOutputWidth) / static_cast<float>(max(resolvedSceneWidth, 1u));
            ImGui::TextDisabled("内部 %u x %u -> 出力 %u x %u (%.2fx)", resolvedSceneWidth, resolvedSceneHeight,
                                resolvedOutputWidth, resolvedOutputHeight, upscaleRatio);

            bool detailStability = TemporalUpscaler::IsDetailStabilityEnabled();
            bool planarDepth = TemporalUpscaler::IsPlanarDepthEnabled();
            bool thinGeometry = TemporalUpscaler::IsThinGeometryEnabled();
            if (ImGui::Checkbox("遠方の細い物体を安定化", &thinGeometry))
            {
                TemporalUpscaler::SetThinGeometryEnabled(thinGeometry);
            }
            if (ImGui::Checkbox("浅い角度の平面履歴を安定化", &planarDepth))
            {
                TemporalUpscaler::SetPlanarDepthEnabled(planarDepth);
            }
            if (ImGui::Checkbox("細部のちらつき抑制", &detailStability))
            {
                TemporalUpscaler::SetDetailStabilityEnabled(detailStability);
            }
            bool subpixelAA = TemporalUpscaler::IsSubpixelAAEnabled();
            if (ImGui::Checkbox("斜め輪郭の時間AA", &subpixelAA))
            {
                TemporalUpscaler::SetSubpixelAAEnabled(subpixelAA);
            }
            bool neuralAssist = TemporalUpscaler::IsNeuralAssistEnabled();
            if (ImGui::Checkbox("ニューラル補助超解像・AA", &neuralAssist))
            {
                TemporalUpscaler::SetNeuralAssistEnabled(neuralAssist);
            }
            bool inputTaa = TemporalUpscaler::IsInputTaaEnabled();
            ImGui::SliderFloat(EditorProps::RowLabel("シャープネス").c_str(), &TemporalUpscaler::Sharpness(), 0.0f, 1.0f,
                               "%.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("TSR の後段に RCAS（コントラスト適応シャープン）を掛けます。0 で無効。\n"
                                  "履歴には蓄積しません。上げすぎると輪郭に白い縁（ハロー）が出ます。右クリックで 0.50 に戻す");
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                TemporalUpscaler::Sharpness() = 0.5f;
            }
            ImGui::Checkbox("ちらつく面を表示解像度で再評価", &TemporalUpscaler::DisplayMaterialDetail());
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("浅い角度で明滅する面やアニメーションする面を、表示画素の位置で評価し直します。\n"
                                  "GPU 駆動の Visibility バッファとラスター G-buffer に対応します。");
            }
            if (TemporalUpscaler::DisplayMaterialDetail())
            {
                ImGui::SliderFloat(EditorProps::RowLabel("再評価の強さ").c_str(),
                                   &TemporalUpscaler::DisplayMaterialDetailStrength(), 0.0f, 1.0f, "%.2f");
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                {
                    TemporalUpscaler::DisplayMaterialDetailStrength() = 1.0f;
                }
            }
            if (ImGui::Checkbox("入力TAA + TSR（比較用）", &inputTaa))
            {
                TemporalUpscaler::SetInputTaaEnabled(inputTaa);
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("NISと同じ入力TAAをTSRの前に適用します。ぼけ・残像・GPU負荷を比較してください。");
            }
        }
        const bool vendorUpscaler = mode != static_cast<int>(UpscaleMode::Bilateral);
        UpscaleQuality quality = RendererSettings::GetUpscaleQuality();
        if (vendorUpscaler)
        {
            const char* qualities[] = {"Ultra Quality (1.3x)", "Quality (1.5x)", "Balanced (1.7x)",
                                       "Performance (2.0x)", "Custom"};
            int qualityIndex = static_cast<int>(quality);
            if (ImGui::Combo(EditorProps::RowLabel("品質").c_str(), &qualityIndex, qualities, IM_ARRAYSIZE(qualities)))
            {
                quality = static_cast<UpscaleQuality>(qualityIndex);
                RendererSettings::SetUpscaleQuality(quality);
                if (quality != UpscaleQuality::Custom)
                {
                    RenderConfiguration::SetResolutionScale(RendererSettings::GetUpscaleQualityScale(quality));
                }
            }
        }

        float resolutionScale = RenderConfiguration::GetResolutionScale();
        int resolutionPercent = static_cast<int>(roundf(resolutionScale * 100.0f));
        ImGui::BeginDisabled(vendorUpscaler && quality != UpscaleQuality::Custom);
        // DLSS は 1/3（Ultra Performance）未満を受け付けず Bilateral に落ちてぼやけるので 34% 以上に制限する。
        const bool isDlss = mode == static_cast<int>(UpscaleMode::Dlss);
        const int minimumResolutionPercent =
            isDlss ? 34 : static_cast<int>(roundf(RenderConfiguration::GetMinimumResolutionScale() * 100.0f));
        if (isDlss && resolutionPercent < minimumResolutionPercent)
        {
            ImGui::TextColored(EditorPreferences::Warning(), "DLSS の下限（34%%）未満のため Bilateral になっています");
        }
        // ドラッグ中は毎フレーム解像度を変えない。
        // 解像度の変更は「GPU 待機 + シーンの全レンダーターゲット再作成 + 全時間方向履歴の破棄」なので、
        // 以前はドラッグ中ずっとこれが毎フレーム起き、カクつき続け、離した後もしばらくぼやけていた。
        // ドラッグ中は値だけ表示し、離した時に 1 回だけ適用する。
        static int s_DraggingPercent = -1;
        if (s_DraggingPercent >= 0)
        {
            resolutionPercent = s_DraggingPercent;
        }
        ImGui::SliderInt(EditorProps::RowLabel("内部解像度").c_str(), &resolutionPercent, minimumResolutionPercent, 100,
                         "%d%%");
        if (ImGui::IsItemActive())
        {
            s_DraggingPercent = resolutionPercent;
        }
        if (ImGui::IsItemDeactivatedAfterEdit() || (s_DraggingPercent >= 0 && !ImGui::IsItemActive()))
        {
            RenderConfiguration::SetResolutionScale(static_cast<float>(resolutionPercent) / 100.0f);
            if (vendorUpscaler)
            {
                RendererSettings::SetUpscaleQuality(UpscaleQuality::Custom);
            }
            s_DraggingPercent = -1;
        }
        else if (s_DraggingPercent >= 0)
        {
            ImGui::TextDisabled("離すと %d%% を適用します", s_DraggingPercent);
        }
        ImGui::EndDisabled();

        if (mode == static_cast<int>(UpscaleMode::Fsr1))
        {
            float sharpness = RendererSettings::GetFsrSharpness();
            if (ImGui::SliderFloat("RCAS シャープネス", &sharpness, 0.0f, 2.0f, "%.2f stops"))
            {
                RendererSettings::SetFsrSharpness(sharpness);
            }
            ImGui::TextDisabled("EASU + RCAS / 入力に FXAA を自動適用");
        }
        else if (mode == static_cast<int>(UpscaleMode::Nis))
        {
            float sharpness = RendererSettings::GetNisSharpness();
            if (ImGui::SliderFloat("NIS シャープネス", &sharpness, 0.0f, 1.0f, "%.2f"))
            {
                RendererSettings::SetNisSharpness(sharpness);
            }
            const UINT nisPasses = SpatialUpscaler::NisPassCount(
                max(static_cast<UINT>(roundf(GraphicsDevice::GetWidth() * RenderConfiguration::GetResolutionScale())),
                    1u),
                max(static_cast<UINT>(roundf(GraphicsDevice::GetHeight() * RenderConfiguration::GetResolutionScale())),
                    1u),
                GraphicsDevice::GetWidth(), GraphicsDevice::GetHeight());
            ImGui::TextDisabled("6-tap scaler + directional sharpening / 20-100%% / 入力に FXAA を自動適用");
            ImGui::TextDisabled("現在 %u 段（1 段 2 倍まで。シャープネスは最後の段だけ・倍率に応じて補正）", nisPasses);
        }
        else if (mode == static_cast<int>(UpscaleMode::Dlss))
        {
            ImGui::TextWrapped("%s", DlssUpscaler::GetStatus());
            auto& dlss = DlssUpscaler::GetSettings();
            ImGui::SliderFloat(EditorProps::RowLabel("シャープネス").c_str(), &dlss.Sharpness, 0.0f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("DLSS の後段に RCAS（コントラスト適応シャープン）を掛けます。0 で無効。\n"
                                  "上げすぎると輪郭に白い縁（ハロー）が出ます。右クリックで 0.35 に戻す");
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                dlss.Sharpness = 0.35f;
            }
            {
                const char* presets[] = {"既定（ドライバー）", "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K"};
                ImGui::Combo(EditorProps::RowLabel("DLSS モデル").c_str(), &dlss.RenderPreset, presets,
                             IM_ARRAYSIZE(presets));
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("DLSS のモデル（レンダープリセット）。新しいもの（J / K = Transformer）ほど\n"
                                      "低解像度でもくっきりしますが、DLL が対応していない値は既定として扱われます。\n"
                                      "変更すると DLSS を作り直します（一瞬止まります）");
                }
            }
            ImGui::Checkbox("ジッター符号を反転（検証用）", &DlssUpscaler::JitterSignFlipped());
            ImGui::TextDisabled("フィーチャー再作成: %u 回 / 作業 VRAM: %.2f MiB", DlssUpscaler::GetFeatureRecreateCount(),
                                static_cast<double>(DlssUpscaler::GetResourceBytes()) / 1048576.0);
            ImGui::TextWrapped(
                "深度・動き・サブピクセルサンプルで時間方向に復元します。利用できない場合は Bilateral に戻ります。");
        }

        // テクスチャ Mip LOD バイアス（DLSS / TSR のみ。空間アップスケーラーではちらつきになるので掛けない）
        if (mode == static_cast<int>(UpscaleMode::Dlss) || mode == static_cast<int>(UpscaleMode::Tsr))
        {
            auto& mipBias = TextureMipBias::GetSettings();
            ImGui::SeparatorText("テクスチャ Mip LOD バイアス");
            ImGui::Checkbox("有効##TextureMipBias", &mipBias.Enabled);
            if (mode == static_cast<int>(UpscaleMode::Tsr))
            {
                ImGui::Checkbox("TSR にも適用##TextureMipBias", &mipBias.ApplyToTsr);
            }
            ImGui::BeginDisabled(!mipBias.Enabled);
            ImGui::SliderFloat(EditorProps::RowLabel("微調整").c_str(), &mipBias.Offset, -1.0f, 1.0f, "%+.2f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("マイナス：さらにシャープ（モアレ・ちらつきが出やすい）\nプラス：穏やか\n右クリックで 0 に戻す");
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                mipBias.Offset = 0.0f;
            }
            ImGui::Checkbox("浅い角度を安定化##TextureMipBias", &mipBias.GrazingStabilization);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("斜めから見た面で、奥行き方向だけバイアスを戻してちらつきを抑えます。\n"
                                  "横方向のシャープさは保ちます。異方性フィルタに収まらない画素だけ追加で読み込みます。");
            }
            ImGui::BeginDisabled(!mipBias.GrazingStabilization);
            ImGui::DragFloatRange2(EditorProps::RowLabel("異方性比").c_str(), &mipBias.GrazingStart, &mipBias.GrazingEnd,
                                   0.05f, 1.0f, 32.0f, "開始 %.1f", "完全 %.1f");
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("足跡の長軸 / 短軸。平面では約 1 / cos(視線と法線の角度)\n2 ≈ 60°、4 ≈ 75°、6 ≈ 80°");
            }
            ImGui::EndDisabled();
            ImGui::EndDisabled();
            ImGui::TextDisabled("自動 %+.2f → 適用中 %+.2f（log2(内部 / 表示)）", TextureMipBias::ComputeAutomaticBias(),
                                TextureMipBias::GetCurrentBias());
        }
    }

    XMMATRIX BuildWorldMatrix(const TransformComponent& transform)
    {
        return TransformMath::World(transform);
    }

    bool ResetButton(const char* id, bool modified, const char* tooltip)
    {
        ImGui::PushID(id);
        ImGui::BeginDisabled(!modified);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        const bool pressed = ImGui::Button(EditorIcons::Undo(), ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (modified)
        {
            ImGui::SetItemTooltip("%s", tooltip);
        }
        ImGui::PopID();
        return pressed;
    }

    namespace
    {
        InspectorCategory CategoryOf(const char* label)
        {
            static const struct
            {
                const char* Label;
                InspectorCategory Category;
            } kMap[] = {
                {"トランスフォーム", InspectorCategory::Transform}, {"AABB", InspectorCategory::Transform},
                {"マテリアル", InspectorCategory::Material},         {"マテリアルスロット", InspectorCategory::Material},
                {"ライト", InspectorCategory::Rendering},            {"Sun", InspectorCategory::Rendering},
                {"カメラ", InspectorCategory::Rendering},            {"LOD", InspectorCategory::Rendering},
                {"スプライト", InspectorCategory::Rendering},        {"物理設定", InspectorCategory::Physics},
            };
            for (const auto& entry : kMap)
            {
                if (strcmp(entry.Label, label) == 0)
                {
                    return entry.Category;
                }
            }
            return InspectorCategory::Other;
        }

        // マテリアルの中のセクション（親の「マテリアル」が表示されていれば常に表示）
        bool IsNestedSection(const char* label)
        {
            static const char* const kNested[] = {"シェーディングパラメータ", "ディファード Toon / PBR", "影", "ライティング",
                                                  "肌"};
            for (const char* nested : kNested)
            {
                if (strcmp(nested, label) == 0)
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    void DrawInspectorFilterBar()
    {
        // カテゴリ名は後続の見出しにも使うため、ボタンの ID を分離する。
        ImGui::PushID("InspectorFilterBar");
        static const char* const kNames[] = {"すべて", "トランスフォーム", "マテリアル", "レンダリング", "物理", "その他"};
        DrawSearchField("InspectorSearch", "プロパティのセクションを検索...", g_InspectorFilter);
        // 1 個のボタンも読めなくなる幅なら、横にはみ出さないリストで全カテゴリにアクセスできるようにする。
        const auto& style = ImGui::GetStyle();
        const float available = ImGui::GetContentRegionAvail().x;
        const bool compact = std::any_of(std::begin(kNames), std::end(kNames), [&](const char* name) {
            return ImGui::CalcTextSize(name).x + 2.0f * style.FramePadding.x > available;
        });
        if (compact)
        {
            ImGui::SetNextItemWidth(-FLT_MIN);
            int category = static_cast<int>(g_InspectorCategory);
            if (ImGui::Combo("##InspectorCategory", &category, kNames, IM_ARRAYSIZE(kNames)))
            {
                g_InspectorCategory = static_cast<InspectorCategory>(category);
            }
            ImGui::SetItemTooltip("カテゴリ: %s", kNames[category]);
        }
        else
        {
            for (int i = 0; i < IM_ARRAYSIZE(kNames); ++i)
            {
                if (i > 0)
                {
                    NextButtonOnRow(kNames[i]);
                }
                if (ImGui::Button(kNames[i]))
                {
                    g_InspectorCategory = static_cast<InspectorCategory>(i);
                }
                if (static_cast<int>(g_InspectorCategory) == i)
                {
                    // 任意のアクセント色の上に白文字を重ねず、タブと同じ印で選択中を示す。
                    const ImVec2 p = ImGui::GetItemRectMin();
                    const float thickness = (std::max)(1.0f, style.TabBarOverlineSize);
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        p, ImVec2(ImGui::GetItemRectMax().x, p.y + thickness), EditorPreferences::AccentU32());
                }
            }
        }
        ImGui::PopID();
    }

    bool InspectorSection(const char* label, ImGuiTreeNodeFlags flags)
    {
        if (g_InspectorFiltering && !IsNestedSection(label))
        {
            if (g_InspectorCategory != InspectorCategory::All && CategoryOf(label) != g_InspectorCategory)
            {
                return false;
            }
            if (g_InspectorFilter.IsActive())
            {
                if (!g_InspectorFilter.PassFilter(label))
                {
                    return false;
                }
                ImGui::SetNextItemOpen(true); // 検索で見つかったセクションは開く
            }
        }
        return EditorPreferences::SectionHeader(label, flags);
    }

    bool DrawAxisFloat3(const char* label, float* values, float speed, float minValue, float maxValue,
                        const float* defaults)
    {
        // 「ラベル | X Y Z | 既定値に戻す」の 1 行。ラベル列は Details の他の行（EditorProps）と同じ幅にそろえる。
        //  以前はラベルをドロップダウン風の箱と ▼ で描いていたが、押しても何も起きない見た目だけの印だったので、
        //  普通のラベルにした（押せそうに見えるものは押せる、という約束を守る）
        bool changed = false;
        ImGui::PushID(label);
        const float scale = EditorPreferences::Get().UiScale;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f * scale, ImGui::GetStyle().ItemSpacing.y));
        {
            // テーブルは列の重みが保存・再配分されて幅が不揃いになるため、毎フレーム均等幅を計算して手動配置する
            const float spacing = 3.0f * scale;
            const float barWidth = 3.0f * scale;
            const float barGap = 2.0f * scale;
            const float height = ImGui::GetFrameHeight();
            const float avail = ImGui::GetContentRegionAvail().x;
            const float resetWidth = defaults ? height : 0.0f;
            const float labelWidth = EditorPreferences::PropertyLabelWidth(avail);
            const float labelGap = ImGui::GetStyle().ItemInnerSpacing.x;
            const float resetSpace = defaults ? resetWidth + spacing : 0.0f;
            const float minCell = ImGui::GetFontSize() * 3.0f + barWidth + barGap;
            const float rowWidth = avail - resetSpace - spacing * 2.0f;
            // まず見出しを上へ。さらに狭ければ軸ごとに改行し、リセットを最終行の右に残す。
            const bool stacked = rowWidth < labelWidth + labelGap + minCell * 3.0f;
            const bool vertical = rowWidth < minCell * 3.0f;
            const float fieldCell = vertical ? avail - resetSpace :
                (rowWidth - (stacked ? 0.0f : labelWidth + labelGap)) / 3.0f;
            const float dragWidth = (std::max)(1.0f, fieldCell - barWidth - barGap);
            const char* axisIds[3] = {"##X", "##Y", "##Z"};
            const char* axisNames[3] = {"X", "Y", "Z"};

            const float captionWidth = stacked ? (std::max)(1.0f, avail) : labelWidth;
            ImGui::Dummy(ImVec2(captionWidth, height));
            {
                const ImVec2 min = ImGui::GetItemRectMin();
                const float textY = min.y + (height - ImGui::GetTextLineHeight()) * 0.5f;
                ImDrawList* drawList = ImGui::GetWindowDrawList();
                drawList->PushClipRect(min, ImVec2(min.x + captionWidth, min.y + height), true);
                drawList->AddText(ImVec2(min.x, textY), ImGui::GetColorU32(ImGuiCol_Text), label);
                drawList->PopClipRect();
                if (ImGui::IsItemHovered() && ImGui::CalcTextSize(label).x > captionWidth)
                {
                    ImGui::SetTooltip("%s", label);
                }
            }

            for (int i = 0; i < 3; ++i)
            {
                if (i == 0 ? !stacked : !vertical)
                {
                    ImGui::SameLine(0.0f, i == 0 ? labelGap : spacing);
                }
                ImGui::Dummy(ImVec2(barWidth, height));
                ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                          EditorPreferences::AxisColor(i), 1.0f);
                ImGui::SameLine(0.0f, barGap);
                ImGui::SetNextItemWidth(dragWidth);
                changed |= ImGui::DragFloat(axisIds[i], &values[i], speed, minValue, maxValue, "%.3f");
                ImGui::SetItemTooltip("%s %s（ドラッグで変更 / ダブルクリックで入力）", label, axisNames[i]);
            }
            if (defaults)
            {
                ImGui::SameLine(0.0f, spacing);
                const bool modified = fabsf(values[0] - defaults[0]) > 1e-5f || fabsf(values[1] - defaults[1]) > 1e-5f ||
                                      fabsf(values[2] - defaults[2]) > 1e-5f;
                if (ResetButton("##Reset", modified))
                {
                    values[0] = defaults[0];
                    values[1] = defaults[1];
                    values[2] = defaults[2];
                    changed = true;
                }
            }
        }
        ImGui::PopStyleVar();
        ImGui::PopID();
        return changed;
    }

    bool DrawAxisFloat3(const char* label, XMFLOAT3& value, float speed, float minValue, float maxValue,
                        const float* defaults)
    {
        float values[3] = {value.x, value.y, value.z};
        if (!DrawAxisFloat3(label, values, speed, minValue, maxValue, defaults))
        {
            return false;
        }

        value = {values[0], values[1], values[2]};
        return true;
    }

    bool DrawMaterialPartParams(const char* label, MaterialPartParams& params)
    {
        bool changed = false;
        ImGui::PushID(label);
        if (ImGui::TreeNode(label))
        {
            changed |= ImGui::SliderFloat("メタリック", &params.Metallic, 0.0f, 1.0f);
            changed |= ImGui::SliderFloat("ラフネス", &params.Roughness, 0.0f, 1.0f);
            changed |= ImGui::SliderFloat("フレネル", &params.Fresnel, 0.0f, 1.0f);
            changed |= ImGui::SliderFloat("法線ブレンド", &params.NormalBlend, 0.0f, 1.0f);
            changed |= ImGui::SliderFloat("法線バイアス", &params.NormalBias, -1.0f, 1.0f);
            changed |= ImGui::SliderFloat("ベース彩度", &params.BaseSaturation, 0.0f, 3.0f);
            changed |= ImGui::SliderFloat("ベース明度", &params.BaseBrightness, 0.0f, 3.0f);
            changed |= ImGui::SliderFloat("かわいいブレンド", &params.KawaiiBlend, 0.0f, 1.0f);

            if (ImGui::TreeNode("影"))
            {
                changed |= ImGui::SliderFloat("影しきい値", &params.ShadowThreshold, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("影ぼかし", &params.ShadowSoftness, 0.0f, 0.5f);
                changed |= ImGui::SliderFloat("影の強さ", &params.ShadowStrength, 0.0f, 2.0f);
                changed |= ImGui::SliderFloat("中間色の強さ", &params.MidStrength, 0.0f, 2.0f);
                changed |= ImGui::SliderFloat("明部の強さ", &params.LitStrength, 0.0f, 2.0f);
                changed |= ImGui::SliderFloat("影しきい値", &params.CastShadowThreshold, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("影ぼかし", &params.CastShadowSoftness, 0.0f, 0.5f);
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("ハイライト"))
            {
                changed |= ImGui::SliderFloat("リム強度", &params.RimStrength, 0.0f, 2.0f);
                changed |= ImGui::SliderFloat("リムしきい値", &params.RimThreshold, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("リムぼかし", &params.RimSoftness, 0.001f, 0.50f, "%.3f");
                changed |= ImGui::SliderFloat("リムカーブ", &params.RimPower, 0.05f, 6.0f, "%.2f");
                changed |= ImGui::ColorEdit3("リム色", &params.RimColor.x, ImGuiColorEditFlags_Float);
                changed |= ImGui::SliderFloat("ベース色混合", &params.RimAlbedoBlend, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("ライト色混合", &params.RimLightBlend, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("スペキュラ強度", &params.SpecularStrength, 0.0f, 2.0f);
                changed |= ImGui::SliderFloat("スペキュラしきい値", &params.SpecularThreshold, 0.0f, 1.0f);
                ImGui::TreePop();
            }

            if (ImGui::TreeNode("肌"))
            {
                changed |= ImGui::SliderFloat("肌散乱強度", &params.SkinScatterStrength, 0.0f, 3.0f);
                changed |= ImGui::SliderFloat("肌散乱ラップ", &params.SkinScatterWrap, 0.0f, 1.0f);
                changed |= ImGui::SliderFloat("肌逆光強度", &params.SkinBacklightStrength, 0.0f, 3.0f);
                changed |= ImGui::SliderFloat("肌リム散乱強度", &params.SkinRimScatterStrength, 0.0f, 3.0f);
                changed |= ImGui::SliderFloat("スペキュラ強度", &params.SkinOilSpecularStrength, 0.0f, 3.0f);
                changed |= ImGui::SliderFloat("肌影散乱", &params.SkinShadowScatter, 0.0f, 1.0f);
                ImGui::TreePop();
            }

            ImGui::TreePop();
        }
        ImGui::PopID();
        return changed;
    }

    XMFLOAT3 ClampScale(const float* scale, bool swapScaleYZ)
    {
        float scaleAxis;
        if (swapScaleYZ)
        {
            scaleAxis = scale[2];
        }
        else
        {
            scaleAxis = scale[1];
        }
        float scaleAxisValue;
        if (swapScaleYZ)
        {
            scaleAxisValue = scale[1];
        }
        else
        {
            scaleAxisValue = scale[2];
        }
        return {max(scale[0], 0.001f), max(scaleAxis, 0.001f), max(scaleAxisValue, 0.001f)};
    }

    bool ShouldConvertModelByPath(const filesystem::path& path)
    {
        string lower = path.generic_string();
        transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(tolower(c));
        });

        if (lower.find("xbot") != string::npos)
        {
            return false;
        }

        if (lower.find("gusoku") != string::npos)
        {
            return false;
        }

        if (lower.find("tree") != string::npos)
        {
            return false;
        }

        if (lower.find("kacchatta_hone") != string::npos)
        {
            return false;
        }

        if (lower.find("alicia") != string::npos)
        {
            return true;
        }

        if (lower.find("moca") != string::npos)
        {
            return true;
        }

        return true;
    }

    XMFLOAT3 GetDefaultModelRotationByPath(const filesystem::path& path, bool isConvert)
    {
        string lower = path.generic_string();
        transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
            return static_cast<char>(tolower(c));
        });

        if (lower.find("moca") != string::npos)
        {
            return {XM_PIDIV2, 0.0f, 0.0f};
        }

        if (lower.find("kacchatta_hone") != string::npos)
        {
            return {0.0f, 0.0f, 0.0f};
        }

        if (filesystem::path(lower).extension() == ".vrm")
        {
            return {0.0f, 0.0f, 0.0f};
        }

        if (lower.find("xbot") != string::npos)
        {
            return {0.0f, XMConvertToRadians(160.0f), 0.0f};
        }

        if (isConvert)
        {
            return XMFLOAT3(XM_PIDIV2, 0.0f, 0.0f);
        }
        return XMFLOAT3(0.0f, 0.0f, 0.0f);
    }

    bool DrawScaleAxisFloat3(const char* label, XMFLOAT3& value, float speed, float minValue, float maxValue,
                             const float* defaults)
    {
        float values[3] = {value.x, value.y, value.z};
        if (!DrawAxisFloat3(label, values, speed, minValue, maxValue, defaults))
        {
            return false;
        }

        value = {values[0], values[1], values[2]};
        return true;
    }

    void DrawFpsMeter()
    {
        const float fps = World::GetFrameRate();
        const int targetFrameRate = World::GetTargetFrameRate();
        const float referenceFps = static_cast<float>(max(targetFrameRate, 60));
        float fraction;
        if (referenceFps > 0.0f)
        {
            fraction = min(fps / referenceFps, 1.0f);
        }
        else
        {
            fraction = 0.0f;
        }
        char overlay[32]{};
        snprintf(overlay, sizeof(overlay), "%.0f / %.0f FPS", fps, referenceFps);
        const float overlayWidth = ImGui::CalcTextSize(overlay).x;
        const float available = ImGui::GetContentRegionAvail().x;
        const float inlineWidth = available - overlayWidth - ImGui::GetStyle().ItemSpacing.x;
        const bool stacked = inlineWidth < 4.0f * ImGui::GetFontSize();
        const float barWidth = (std::max)(1.0f, stacked ? available : inlineWidth);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, EditorPreferences::Accent());
        ImGui::ProgressBar(fraction, ImVec2(barWidth, ImGui::GetFontSize() * 0.45f), "");
        ImGui::PopStyleColor();
        if (!stacked)
        {
            ImGui::SameLine();
        }
        ImGui::TextDisabled("%s", overlay);
    }

    ImGuizmo::OPERATION GetGizmoOperationFromIndex(int operation)
    {
        switch (operation)
        {
            case 1:
                return ImGuizmo::ROTATE;
            case 2:
                return ImGuizmo::SCALE;
            case 0:
            default:
                return ImGuizmo::TRANSLATE;
        }
    }

    const char* GetGizmoOperationLabel(int operation)
    {
        switch (operation)
        {
            case 1:
                return "回転";
            case 2:
                return "スケール";
            case 0:
            default:
                return "移動";
        }
    }

    bool GetLocalAabb(EntityID entity, XMFLOAT3& center, XMFLOAT3& extents)
    {
        if (ComponentManager::HasComponent<AABBComponent>(entity))
        {
            const auto& aabb = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
            center = aabb.Center;
            extents = aabb.Extents;
            return true;
        }

        if (ComponentManager::HasComponent<GeometryGraphComponent>(entity) &&
            GeometryGraphRuntime::GetLocalBounds(entity, center, extents))
        {
            return true;
        }

        if (ComponentManager::HasComponent<StaticModelComponent>(entity))
        {
            const auto& model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
            if (auto* resource = ModelManager::GetStaticModel(model.ModelId))
            {
                center = resource->GetAabbCenter();
                extents = resource->GetAabbExtents();
                return true;
            }
        }

        if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            const auto& model = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
            if (auto* resource = ModelManager::GetAnimModel(model.ModelId))
            {
                center = resource->GetAabbCenter();
                extents = resource->GetAabbExtents();
            }
            else
            {
                center = {0.0f, 1.0f, 0.0f};
                extents = {0.7f, 1.8f, 0.7f};
            }
            return true;
        }

        if (ComponentManager::HasComponent<MeshComponent>(entity))
        {
            const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
            if (!mesh.HasLocalBounds)
            {
                return false;
            }
            center = mesh.LocalBoundsCenter;
            extents = mesh.LocalBoundsExtents;
            return true;
        }

        if (ComponentManager::HasComponent<SpriteComponent>(entity))
        {
            center = {0.0f, 0.0f, 0.0f};
            extents = {1.0f, 1.0f, 0.05f};
            return true;
        }

        return false;
    }

    bool IsModelMaterialEntity(EntityID entity)
    {
        return ComponentManager::HasComponent<StaticModelComponent>(entity) ||
               ComponentManager::HasComponent<AnimationModelComponent>(entity);
    }

    void ApplyLightEntityToRuntime(EntityID entity)
    {
        if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
            !ComponentManager::HasComponent<LightComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            return;
        }

        auto& lightComponent = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
        if (!lightComponent.IsActive)
        {
            return;
        }

        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        lightComponent.Position = transform.Position;
    }

    void RefreshLightEntityName(EntityID entity, LightType type)
    {
        if (entity == g_kINVALID_ENTITY || !Registry::IsAlive(entity) ||
            !ComponentManager::HasComponent<NameComponent>(entity))
        {
            return;
        }

        auto& name = ComponentManager::GetComponentUnchecked<NameComponent>(entity);
        const char* typeName = "Unknown";
        switch (type)
        {
            case LightType::Directional:
                typeName = "Directional";
                break;
            case LightType::Point:
                typeName = "Point";
                break;
            case LightType::Spot:
                typeName = "Spot";
                break;
            case LightType::Volume:
                typeName = "Volume";
                break;
            case LightType::Capsule:
                typeName = "Capsule";
                break;
            case LightType::Rect:
                typeName = "Rect Area";
                break;
        }
        name.Name = string(typeName) + " Light";
        World::RegisterName(entity, name.Name);
    }

} // 名前空間 EditorWidgets の終わり。



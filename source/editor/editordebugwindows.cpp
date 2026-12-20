#include "pch.h"
#include "editorworkspace.h"
#include "gpuscene/gpuscene.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "visibility/gpuvisibility.h"
#include "meshshader/meshshaderrenderer.h"
#include "meshnodes/meshnoderenderer.h"
#include "staticmeshbake.h"
#include "virtualgeometry/virtualgeometrydebug.h"
#include "cloud/cloudrenderer.h"
#include "imguimanager.h"
#include "renderquality.h"
#include "editorshell.h"
#include "gbufferpreview.h"
#include "advancedeffects.h"
#include "editorwidgets.h"
#include "editorpreferences.h"
#include "editorqol.h"
#include "atmosphere.h"
#include "heightfogconstants.h"
#include "daynightcycle.h"
#include "solarcycle.h"
#include "graphicsdevice.h"
#include "lightingresources.h"
#include "renderconfiguration.h"
#include "rendertargets.h"
#include "renderersettings.h"
#include "sun.h"
#include "texturemanager.h"
#include "world.h"
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <cctype>
#include <DirectXCollision.h>
#include <ImGuizmo.h>

using namespace EditorWidgets;

void ImGuiManager::DrawPerformanceWindow()
{
    ImGui::SetNextWindowSize(ImVec2(260.0f, 150.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("パフォーマンス", &m_ShowPerformanceWindow, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::End();
        return;
    }

    ImGui::Text("FPS: %.1f", World::GetFrameRate());
    DrawFpsMeter();
    ImGui::Text("フレーム時間: %.2f ms", World::GetFrameTimeMs());
    ImGui::SeparatorText("描画負荷");
    // 自動サイズのフローティング表示では内容に合わせ、ドック内だけ長い計測値を折り返す。
    const bool docked = ImGui::IsWindowDocked();
    if (docked)
    {
        ImGui::PushTextWrapPos(0.0f);
    }
    const LightingResources::LightGridStats& lightStats = LightingResources::GetLightGridStats();
    ImGui::Text("ライト: 配置 %u / 画面内 %u / GPU %u", lightStats.AuthoredLights, lightStats.OnScreenLights,
                lightStats.GpuVisibleLights);
    ImGui::Text("物理ライト %u / デカール %u", lightStats.GpuPhysicalLights, lightStats.GpuDecalLights);
    ImGui::Text("タイル: %u×%u / 最大重複 %u / 上限 %u", lightStats.TileCountX, lightStats.TileCountY,
                lightStats.MaxLightsPerTile,
                RendererSettings::GetTileLightBudget() + RendererSettings::GetDecalTileLightBudget());
    ImGui::Text("G バッファー: %u bit/pixel", RendererState::g_kGEOMETRY_GBUFFER_BITS_PER_PIXEL);
    ImGui::Text("ボリューム %u / 影あり %u / 超過 %u", lightStats.VolumetricLights, lightStats.ShadowedLights,
                lightStats.OverflowedTileAssignments);
    if (lightStats.OverflowedTileAssignments > 0)
    {
        ImGui::TextColored(EditorPreferences::Warning(), "ライト重複予算を超過しています");
    }
    if (docked)
    {
        ImGui::PopTextWrapPos();
    }
    ImGui::SeparatorText("フレーム制御");

    bool vsyncEnabled = World::IsVSyncEnabled();
    if (ImGui::Checkbox("垂直同期", &vsyncEnabled))
    {
        World::SetVSyncEnabled(vsyncEnabled);
    }

    bool fixedFrameRateEnabled = World::IsFixedFrameRateEnabled();
    if (ImGui::Checkbox("FPS 固定", &fixedFrameRateEnabled))
    {
        World::SetFixedFrameRateEnabled(fixedFrameRateEnabled);
    }

    int targetFrameRate = World::GetTargetFrameRate();
    ImGui::BeginDisabled(!fixedFrameRateEnabled);
    if (ImGui::SliderInt(EditorProps::RowLabel("目標 FPS").c_str(), &targetFrameRate, 15, 360))
    {
        World::SetTargetFrameRate(targetFrameRate);
    }
    ImGui::EndDisabled();

    ImGui::End();
}

void ImGuiManager::DrawRenderDebuggerWindow()
{
    ImGui::SetNextWindowSize(ImVec2(420.0f, 360.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("描画概要", &m_ShowRenderDebugger))
    {
        ImGui::End();
        return;
    }

    const char* statusText;
    if (RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED)
    {
        statusText = "ディファード";
    }
    else
    {
        statusText = "フォワード";
    }
    ImGui::TextWrapped("描画モード: %s", statusText);
    ImGui::TextWrapped("シーン解像度: %u × %u", GraphicsDevice::GetSceneWidth(), GraphicsDevice::GetSceneHeight());
    const auto& caps = GraphicsDevice::GetFeatureCapabilities();
    ImGui::SeparatorText("ハードウェア対応");
    ImGui::TextWrapped("Mesh Shader: %s", caps.MeshShader ? "対応" : "非対応");
    ImGui::TextWrapped("DXR 1.1: %s", caps.Raytracing ? "対応" : "非対応");
    ImGui::TextWrapped("Sampler Feedback: %s", caps.SamplerFeedback ? "対応" : "非対応");
    ImGui::TextWrapped("Reserved Resources: %s", caps.ReservedResources ? "対応" : "非対応");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("実行時に利用できるかどうかは各機能の設定と初期化状態によります。");
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void ImGuiManager::DrawRenderFeatureWindows()
{
    const struct FeatureWindow
    {
        const char* Id;
        const char* Title;
        bool* IsOpen;
        void (*DrawContent)();
    } windows[] = {
        {"gpu_scene", "GPU Scene", &m_ShowGpuSceneWindow, GpuScene::DrawDebug},
        {"gpu_driven", "GPU Driven Rendering", &m_ShowGpuDrivenWindow, GPUDrivenRenderer::DrawDebug},
        {"visibility", "Visibility", &m_ShowVisibilityWindow, GPUVisibility::DrawDebug},
        {"mesh_shader", "Mesh Shader", &m_ShowMeshShaderWindow, MeshShaderRenderer::DrawDebug},
        {"mesh_nodes", "Mesh Nodes", &m_ShowMeshNodesWindow, MeshNodeRenderer::DrawDebug},
        {"asset_streaming", "Asset Streaming", &m_ShowAssetStreamingWindow, StaticMeshBake::DrawDebug},
        {"virtual_geometry", "Nanite / LOD", &m_ShowVirtualGeometryWindow, VirtualGeometryDebug::DrawControls},
        {"clouds", "プロシージャルクラウド", &m_ShowCloudWindow, CloudRenderer::DrawDebugUI},
        {"textures", "テクスチャ一覧", &m_ShowTextureListWindow, DrawTextureListContent},
    };

    for (const auto& window : windows)
    {
        if (!*window.IsOpen || !EditorWorkspaceManager::Get().IsAreaDrawn(window.Id))
        {
            continue;
        }
        // 初回のみ画面に収める。長い統計行は横スクロールで読めるようにし、保存済みの名前と配置は変えない。
        const float scale = EditorPreferences::Get().UiScale;
        const ImVec2 work = ImGui::GetMainViewport()->WorkSize;
        ImGui::SetNextWindowSize(ImVec2((std::min)(520.0f * scale, work.x), (std::min)(560.0f * scale, work.y)),
                                 ImGuiCond_FirstUseEver);
        // 仮想化したテクスチャ一覧は表示行ごとに最長パスが変わるため、ツールチップで補う。
        const ImGuiWindowFlags flags = window.DrawContent == DrawTextureListContent ? ImGuiWindowFlags_None
                                                                                   : ImGuiWindowFlags_HorizontalScrollbar;
        if (ImGui::Begin(window.Title, window.IsOpen, flags))
        {
            window.DrawContent();
        }
        ImGui::End();
    }
}

void ImGuiManager::DrawTextureListContent()
{
    vector<TextureManager::TextureInfo> textures = TextureManager::GetLoadedTextureInfos();
    if (textures.empty())
    {
        ImGui::TextWrapped("読み込み済みのテクスチャはありません。");
        return;
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(textures.size()));
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const auto& tex = textures[i];
            ImGui::Text("#%d %ux%u %s", tex.SrvIndex, tex.Width, tex.Height, tex.Path.c_str());
            ImGui::SetItemTooltip("%s", tex.Path.c_str());
        }
    }
}

void ImGuiManager::DrawGBufferWindow()
{
    ImGui::SetNextWindowSize(ImVec2(700.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("Gバッファ", &m_ShowGBufferWindow))
    {
        ImGui::End();
        return;
    }

    if (RenderMode::DEFERRED != RenderConfiguration::GetRenderMode())
    {
        ImGui::TextWrapped("G バッファーを確認するには、描画モードをディファードに切り替えてください。");
        ImGui::End();
        return;
    }

    ImGui::BeginChild("GBufferPreview", ImVec2(0, 0), true);

    const float cellSpacing = ImGui::GetStyle().ItemSpacing.x * 2.0f;
    const float available = ImGui::GetContentRegionAvail().x;
    const int columns = available >= 24.0f * ImGui::GetFontSize() + cellSpacing ? 2 : 1;
    const float previewWidth = max(1.0f, (available - cellSpacing * (columns - 1)) / columns);
    const float aspect =
        float(max(1u, GraphicsDevice::GetSceneHeight())) / float(max(1u, GraphicsDevice::GetSceneWidth()));
    const ImVec2 previewSize(previewWidth, previewWidth * aspect);

    const struct
    {
        const char* Label;
        GBufferType Type;
        const char* Description;
        bool Alpha = false;
    } cells[] = {
        {"ベースカラー", GBufferType::BASE_COLOR, "RGB: ベースカラー"},
        {"法線", GBufferType::NORMAL, "RGB: ワールド法線（0～1） / α: POM変位"},
        {"深度", GBufferType::DEPTH, "逆Zを強調表示（明るいほど近い）"},
        {"マテリアル", GBufferType::MATERIAL, "RGB: メタリック / ラフネス / フレネル"},
        {"影パラメーター", GBufferType::SHADOW, "RGB: 影のしきい値 / 柔らかさ / 強さ"},
        {"大気", GBufferType::ATMOSPHERE, "HDR圧縮表示。有効な散乱がない場合は黒です"},
        {"ベロシティ", GBufferType::VELOCITY, "RG: 移動方向と大きさ（静止時は灰色）"},
        {"ブルーム", GBufferType::BLOOM, "HDR圧縮表示。発光がない場合は黒です"},
        {"発光", GBufferType::EMISSION_AO, "RGB: 発光をHDR圧縮表示"},
        {"AO", GBufferType::EMISSION_AO, "α: マテリアルAO（白=遮蔽なし）", true},
    };

    const int cellCount = int(size(cells));
    const int rowCount = (cellCount + columns - 1) / columns;
    for (int row = 0; row < rowCount; ++row)
    {
        for (int col = 0; col < columns; ++col)
        {
            const int index = row * columns + col;
            if (index >= cellCount)
            {
                break;
            }

            ImGui::BeginGroup();
            ImGui::TextWrapped("%s", cells[index].Label);
            const UINT previewType = cells[index].Alpha ? UINT(GBufferType::COUNT) : UINT(cells[index].Type);
            auto texture = RenderTargets::GetGBufferSrvHandle(cells[index].Type);
            if (cells[index].Type == GBufferType::BLOOM)
            {
                texture = GBufferPreview::BloomTexture(GraphicsDevice::GetDevice(),
                                                       AdvancedEffects::GetBloomPreviewResource(), texture);
            }
            GBufferPreview::Image(texture, previewSize, previewType);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", cells[index].Description);
            }
            ImGui::EndGroup();

            if (col < columns - 1 && index + 1 < cellCount)
            {
                ImGui::SameLine(0.0f, cellSpacing);
            }
        }

        if (row < rowCount - 1)
        {
            ImGui::Dummy(ImVec2(0.0f, cellSpacing));
        }
    }

    ImGui::EndChild();
    ImGui::End();
}

void ImGuiManager::DrawAtmosphereWindow()
{
    ImGui::SetNextWindowSize(ImVec2(470.0f, 680.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("大気シミュレーション", &m_ShowAtmosphereWindow))
    {
        ImGui::End();
        return;
    }

    AtmosphereParameters& atmosphere = Atmosphere::GetMutableParameters();
    ImGui::Checkbox("有効", &atmosphere.Enabled);
    ImGui::Checkbox("太陽の位置から空を描画", &atmosphere.PhysicalSky);
    ImGui::SeparatorText("時間帯と太陽");
    auto& cycle = DayNightCycle::GetSettings();
    bool cycleChanged = ImGui::Checkbox("時刻から太陽の位置を計算", &cycle.TimeDriven);
    cycleChanged |= ImGui::SliderFloat("太陽時", &cycle.Hours, 0.0f, 24.0f, "%.2f 時");
    ImGui::Checkbox("時間を進める", &cycle.Running);
    ImGui::Checkbox("編集画面でも時間を進める", &cycle.PreviewInEditor);
    cycleChanged |= ImGui::SliderFloat("1日の長さ", &cycle.DayDurationSeconds, 10.0f, 1200.0f, "%.0f 秒");
    cycleChanged |= ImGui::SliderFloat("緯度", &cycle.Latitude, -89.0f, 89.0f, "%.1f 度");
    cycleChanged |= ImGui::SliderInt("年の何日目", &cycle.DayOfYear, 1, 365);
    cycleChanged |= ImGui::Checkbox("太陽の色と明るさを自動調整", &cycle.AutomaticLighting);
    cycleChanged |= ImGui::SliderFloat("昼の太陽強度", &cycle.DayIntensity, 0.0f, 20.0f);
    ImGui::SliderFloat("空の強度", &cycle.SkyIntensity, 0.0f, 30.0f);
    ImGui::SliderFloat("星の明るさ", &cycle.StarBrightness, 0.0f, 1.0f);
    const char* presets[] = {"朝", "昼", "夕方", "夜"};
    const float hours[] = {6.0f, 12.0f, 18.0f, 0.0f};
    for (int preset = 0; preset < 4; ++preset)
    {
        if (preset > 0)
        {
            NextButtonOnRow(presets[preset]);
        }
        if (ImGui::Button(presets[preset]))
        {
            DayNightCycle::SetTime(hours[preset]);
            cycleChanged = true;
        }
    }
    if (cycleChanged)
    {
        DayNightCycle::Update(0.0f);
    }
    ImGui::Text("太陽高度: %.1f 度 / 昼光: %.2f",
                asinf(clamp(DayNightCycle::GetSunDirection().y, -1.0f, 1.0f)) * 180.0f / SolarCycle::Pi,
                DayNightCycle::GetDaylight());
    ImGui::TextWrapped("太陽時は太陽の位置を基準とする時刻です。時刻制御をオフにすると Sun を直接配置できます。");
    ImGui::SeparatorText("散乱");
    ImGui::SliderFloat("Rayleigh強度", &atmosphere.RayleighStrength, 0.0f, 4.0f, "%.3f");
    ImGui::SliderFloat("Mie強度", &atmosphere.MieStrength, 0.0f, 2.0f, "%.3f");
    ImGui::SliderFloat("大気密度", &atmosphere.Density, 0.0f, 3.0f, "%.3f");
    ImGui::SliderFloat("高度減衰", &atmosphere.HeightFalloff, 0.0f, 1.0f, "%.3f");
    ImGui::SliderFloat("消散", &atmosphere.Extinction, 0.0f, 2.0f, "%.3f");
    ImGui::SliderFloat("Mie g", &atmosphere.MieG, -0.95f, 0.95f, "%.3f");
    ImGui::SliderFloat("距離スケール", &atmosphere.DistanceScale, 0.001f, 0.25f, "%.3f");
    ImGui::SliderFloat("ライトシャフト強度", &atmosphere.LightShaftStrength, 0.0f, 4.0f, "%.3f");
    ImGui::SliderFloat("ライトシャフトぼかし", &atmosphere.LightShaftBlur, 0.0f, 1.0f, "%.3f");
    ImGui::SliderFloat("環境散乱", &atmosphere.AmbientStrength, 0.0f, 1.0f, "%.3f");

    ImGui::SeparatorText("色");
    ImGui::ColorEdit3("Rayleigh色", &atmosphere.RayleighColor.x);
    ImGui::ColorEdit3("Mie色", &atmosphere.MieColor.x);

    ImGui::SeparatorText("高さフォグ");
    ImGui::Checkbox("高さフォグを有効化", &atmosphere.HeightFogEnabled);
    ImGui::BeginDisabled(!atmosphere.HeightFogEnabled);
    if (ImGui::Button("クリア山岳"))
    {
        atmosphere.HeightFogWeatherDriven = false;
        atmosphere.HeightFogBaseHeight = 0.0f;
        atmosphere.HeightFogVisibility = 8000.0f;
        atmosphere.HeightFogScaleHeight = 280.0f;
        atmosphere.HeightFogAnisotropy = 0.78f;
        atmosphere.HeightFogAlbedo = {0.88f, 0.93f, 0.99f};
        atmosphere.HeightFogSkyLight = 0.85f;
        atmosphere.HeightFogShaftDistance = 800.0f;
        atmosphere.HeightFogMaxDistance = 30000.0f;
        atmosphere.HeightFogMultipleScattering = 0.65f;
        atmosphere.HeightFogNoiseAmount = 0.30f;
        atmosphere.HeightFogNoiseScale = 220.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button("朝霧・谷霧"))
    {
        atmosphere.HeightFogWeatherDriven = false;
        atmosphere.HeightFogBaseHeight = 0.0f;
        atmosphere.HeightFogVisibility = 2800.0f;
        atmosphere.HeightFogScaleHeight = 160.0f;
        atmosphere.HeightFogAnisotropy = 0.82f;
        atmosphere.HeightFogAlbedo = {0.92f, 0.95f, 0.99f};
        atmosphere.HeightFogSkyLight = 0.85f;
        atmosphere.HeightFogShaftDistance = 900.0f;
        atmosphere.HeightFogMaxDistance = 28000.0f;
        atmosphere.HeightFogMultipleScattering = 0.70f;
        atmosphere.HeightFogNoiseAmount = 0.50f;
        atmosphere.HeightFogNoiseScale = 180.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button("濃霧・光芒"))
    {
        atmosphere.HeightFogWeatherDriven = false;
        atmosphere.HeightFogBaseHeight = 0.0f;
        atmosphere.HeightFogVisibility = 1200.0f;
        atmosphere.HeightFogScaleHeight = 200.0f;
        atmosphere.HeightFogAnisotropy = 0.85f;
        atmosphere.HeightFogAlbedo = {0.90f, 0.94f, 0.98f};
        atmosphere.HeightFogSkyLight = 0.75f;
        atmosphere.HeightFogShaftDistance = 1100.0f;
        atmosphere.HeightFogMaxDistance = 24000.0f;
        atmosphere.HeightFogMultipleScattering = 0.60f;
        atmosphere.HeightFogNoiseAmount = 0.45f;
        atmosphere.HeightFogNoiseScale = 150.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button("夕暮れもや"))
    {
        atmosphere.HeightFogWeatherDriven = false;
        atmosphere.HeightFogBaseHeight = 0.0f;
        atmosphere.HeightFogVisibility = 6000.0f;
        atmosphere.HeightFogScaleHeight = 350.0f;
        atmosphere.HeightFogAnisotropy = 0.80f;
        atmosphere.HeightFogAlbedo = {0.97f, 0.91f, 0.85f};
        atmosphere.HeightFogSkyLight = 0.85f;
        atmosphere.HeightFogShaftDistance = 1000.0f;
        atmosphere.HeightFogMaxDistance = 35000.0f;
        atmosphere.HeightFogMultipleScattering = 0.65f;
        atmosphere.HeightFogNoiseAmount = 0.25f;
        atmosphere.HeightFogNoiseScale = 260.0f;
    }
    ImGui::BeginDisabled(atmosphere.HeightFogWeatherDriven);
    ImGui::SliderFloat("視程", &atmosphere.HeightFogVisibility, 20.0f, 50000.0f, "%.0f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::EndDisabled();
    ImGui::SliderFloat("基準高度 (霧の底面)", &atmosphere.HeightFogBaseHeight, -500.0f, 2000.0f, "%.1f m");
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("霧が最も濃くなる底面の高さです。カメラ高度より高くすると画面全体が濃い霧に覆われます。");
    }
    ImGui::SliderFloat("スケールハイト", &atmosphere.HeightFogScaleHeight, 1.0f, 2000.0f, "%.1f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("前方散乱 g", &atmosphere.HeightFogAnisotropy, -0.9f, 0.95f, "%.2f");
    ImGui::ColorEdit3("散乱アルベド", &atmosphere.HeightFogAlbedo.x);
    ImGui::SliderFloat("空の光", &atmosphere.HeightFogSkyLight, 0.0f, 4.0f, "%.2f");
    ImGui::SliderFloat("光芒の距離", &atmosphere.HeightFogShaftDistance, 10.0f, 2000.0f, "%.0f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("空の積分距離", &atmosphere.HeightFogMaxDistance, 500.0f, 100000.0f, "%.0f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SliderFloat("多重散乱", &atmosphere.HeightFogMultipleScattering, 0.0f, 1.0f, "%.2f");

    ImGui::TextUnformatted("密度のむらと風");
    ImGui::SliderFloat("むらの強さ", &atmosphere.HeightFogNoiseAmount, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("むらの大きさ", &atmosphere.HeightFogNoiseScale, 2.0f, 2000.0f, "%.0f m",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::BeginDisabled(atmosphere.HeightFogWeatherDriven);
    ImGui::SliderFloat("風速", &atmosphere.HeightFogWindSpeed, 0.0f, 30.0f, "%.1f m/s");
    ImGui::SliderFloat("風向き", &atmosphere.HeightFogWindDirection, 0.0f, 360.0f, "%.0f 度");
    ImGui::EndDisabled();

    ImGui::TextUnformatted("気象");
    ImGui::Checkbox("気象から視程を決める", &atmosphere.HeightFogWeatherDriven);
    ImGui::BeginDisabled(!atmosphere.HeightFogWeatherDriven);
    ImGui::SliderFloat("気温の日較差", &atmosphere.HeightFogDiurnalRange, 0.0f, 25.0f, "%.1f K");
    const HeightFogShader::WeatherState weather =
        HeightFogShader::EvaluateWeather(atmosphere, DayNightCycle::GetSettings().Hours);
    ImGui::Text("気温 %.1f ℃ / 露点 %.1f ℃ / 湿度 %.0f %%", weather.TemperatureCelsius, weather.DewPointCelsius,
                weather.RelativeHumidityPercent);
    ImGui::Text("霧の水 %.3f g/m^3 / 視程 %.0f m", weather.LiquidWaterGramsPerCubicMeter, weather.VisibilityMeters);
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::TextWrapped("基準高度より下は密度一定、上はスケールハイトごとに 1/e で薄くなります。"
                       "太陽の影（山や建物）と雲の影が霧に落ちて光芒になり、霧の陰は大気 LUT の空の色で照らされます。"
                       "光芒の距離より先は影を追わずに積分します（密度のむらは光芒の距離までとフロクセルで評価）。"
                       "気象モードでは Science の地表の気温・湿度・風と時刻から、夜明け前の放射霧や日中のもやの濃さを決めます。"
                       "フロクセルフォグ有効時は、その遠距離までをフロクセルが、その先を大気パスが積分します。");

    ImGui::SeparatorText("Sun");
    EntityID firstSun = g_kINVALID_ENTITY;
    for (EntityID entity : World::GetView<SunComponent>())
    {
        firstSun = entity;
        break;
    }

    if (firstSun == g_kINVALID_ENTITY)
    {
        if (ImGui::Button("Sunを作成"))
        {
            m_SelectedEntity = Sun::CreateDefault();
        }
    }
    else
    {
        auto& sun = ComponentManager::GetComponentUnchecked<SunComponent>(firstSun);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(firstSun);
        EntitySnapshot before = CaptureEntity(firstSun);
        bool sunChanged = false;
        ImGui::Text("Sun Entity: %s", GetEntityDisplayName(firstSun));
        if (DrawAxisFloat3("位置", transform.Position, 0.1f))
        {
            transform.IsDirty = true;
            sunChanged = true;
        }
        sunChanged |= DrawAxisFloat3("注視点", sun.Target, 0.1f);
        sunChanged |= ImGui::Checkbox("Directional同期", &sun.SyncDirectionalLight);
        if (sunChanged)
        {
            BeginUndoCapture(firstSun, before);
            Sun::Sync(firstSun);
        }
        if (ImGui::Button("Sunを選択"))
        {
            m_SelectedEntity = firstSun;
        }
    }

    ImGui::SeparatorText("レンズフレア（太陽）");
    {
        auto& rq = RenderQuality::Get();
        ImGui::Checkbox("太陽のレンズフレア", &rq.SunFlare);
        ImGui::SetItemTooltip("Sun の位置から、グレア・光芒・ゴースト・ハローを描きます。\n"
                              "建物や木で太陽が隠れると自動で消えます（深度で判定）。");
        ImGui::BeginDisabled(!rq.SunFlare);
        ImGui::SliderFloat("全体の強さ##SunFlare", &rq.SunFlareIntensity, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("グレア（にじみ）", &rq.SunFlareGlare, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("光芒", &rq.SunFlareStarburst, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("ゴースト", &rq.SunFlareGhosts, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("虹色のハロー", &rq.SunFlareHalo, 0.0f, 3.0f, "%.2f");
        ImGui::SliderFloat("横長ストリーク", &rq.SunFlareAnamorphic, 0.0f, 3.0f, "%.2f");
        ImGui::SliderInt("絞り羽根の枚数", &rq.SunFlareBlades, 4, 12);
        ImGui::SetItemTooltip("ゴーストの多角形の形と、光芒の本数（枚数 × 2）が変わります");
        ImGui::EndDisabled();
    }

    if (ImGui::Button("大気をリセット"))
    {
        Atmosphere::Reset();
    }

    ImGui::End();
}

void ImGuiManager::DrawLogWindow()
{
    // UE の Output Log / Blender の Info エディター風：重要度フィルター、時刻、重複のまとめ表示、コピー
    static ImGuiTextFilter logFilter;
    static bool showLevel[4] = {true, true, true, true};
    static vector<int> visibleLogs;
    static uint64_t cachedRevision = ~0ull;
    static string cachedFilter;
    static int cachedMask = -1;
    ImGui::SetNextWindowSize(ImVec2(620.0f, 220.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("ログ", &m_ShowLogWindow))
    {
        ImGui::End();
        return;
    }

    std::lock_guard<std::recursive_mutex> lock(m_LogMutex);
    if (ImGui::Button("クリア"))
    {
        m_Logs.clear();
        for (auto& count : m_LogCounts)
        {
            count = 0;
        }
        ++m_LogRevision;
    }
    struct LevelToggle
    {
        EditorShell::LogLevel Level;
        const char* Name;
    };
    const LevelToggle toggles[] = {{EditorShell::LogLevel::Info, "情報"},
                                   {EditorShell::LogLevel::Success, "成功"},
                                   {EditorShell::LogLevel::Warning, "警告"},
                                   {EditorShell::LogLevel::Error, "エラー"}};
    for (const auto& toggle : toggles)
    {
        const int index = static_cast<int>(toggle.Level);
        char label[64];
        snprintf(label, sizeof(label), "%s %s %u##LogLevel%d", EditorShell::LogLevelIcon(toggle.Level), toggle.Name,
                 m_LogCounts[index], index);
        NextButtonOnRow(label);
        const ImVec4 color = EditorShell::LogLevelColor(toggle.Level);
        ImGui::PushStyleColor(ImGuiCol_Text, showLevel[index] ? color : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::PushStyleColor(ImGuiCol_Button, showLevel[index] ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBg)
                                                                : ImVec4(0, 0, 0, 0));
        if (ImGui::SmallButton(label))
        {
            showLevel[index] = !showLevel[index];
        }
        ImGui::PopStyleColor(2);
    }
    NextCheckboxOnRow("末尾を追従");
    ImGui::Checkbox("末尾を追従", &m_LogAutoScroll);
    NextButtonOnRow("コピー");
    const bool copyRequested = ImGui::SmallButton("コピー");
    ImGui::SetItemTooltip("表示中のログをクリップボードにコピー（各行は右クリックでコピー）");
    DrawSearchField("LogSearch", "ログを検索...", logFilter);
    ImGui::Separator();

    // 最適化：フィルター結果はログ追加・フィルター変更時だけ作り直す（以前は毎フレーム全件走査）
    int mask = 0;
    for (int i = 0; i < 4; ++i)
    {
        mask |= showLevel[i] ? (1 << i) : 0;
    }
    if (cachedRevision != m_LogRevision || cachedMask != mask || cachedFilter != logFilter.InputBuf)
    {
        cachedRevision = m_LogRevision;
        cachedMask = mask;
        cachedFilter = logFilter.InputBuf;
        visibleLogs.clear();
        visibleLogs.reserve(m_Logs.size());
        for (int i = 0; i < static_cast<int>(m_Logs.size()); ++i)
        {
            const auto& entry = m_Logs[i];
            if ((mask & (1 << (entry.Level & 3))) && logFilter.PassFilter(entry.Text.c_str()))
            {
                visibleLogs.push_back(i);
            }
        }
    }
    if (copyRequested)
    {
        string text;
        for (int index : visibleLogs)
        {
            const auto& entry = m_Logs[index];
            text += "[";
            text += entry.Clock;
            text += "] ";
            text += entry.Text;
            if (entry.Repeat > 1)
            {
                text += " (x" + to_string(entry.Repeat) + ")";
            }
            text += "\n";
        }
        ImGui::SetClipboardText(text.c_str());
    }

    ImGui::TextDisabled("%d / %d 件", static_cast<int>(visibleLogs.size()), static_cast<int>(m_Logs.size()));
    ImGui::BeginChild("LogScroll", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    const bool wasAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4.0f;
    if (visibleLogs.empty())
    {
        ImGui::TextUnformatted("表示するログがありません。");
    }
    const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(visibleLogs.size()));
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const auto& entry = m_Logs[visibleLogs[i]];
            const auto level = static_cast<EditorShell::LogLevel>(entry.Level & 3);
            ImGui::PushID(i);
            ImGui::TextColored(dim, "%s", entry.Clock);
            ImGui::SameLine();
            ImGui::TextColored(EditorShell::LogLevelColor(level), "%s", EditorShell::LogLevelIcon(level));
            ImGui::SameLine();
            if (level == EditorShell::LogLevel::Warning || level == EditorShell::LogLevel::Error)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorShell::LogLevelColor(level));
                ImGui::TextUnformatted(entry.Text.c_str());
                ImGui::PopStyleColor();
            }
            else
            {
                ImGui::TextUnformatted(entry.Text.c_str());
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                ImGui::SetClipboardText(entry.Text.c_str());
            }
            if (entry.Repeat > 1)
            {
                ImGui::SameLine();
                ImGui::TextColored(EditorShell::LogLevelColor(EditorShell::LogLevel::Warning), "×%u", entry.Repeat);
            }
            ImGui::PopID();
        }
    }
    if (m_LogAutoScroll && wasAtBottom)
    {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
    ImGui::End();
}

void ImGuiManager::DrawMeshOutlineWindow()
{
    ImGui::SetNextWindowSize(ImVec2(760.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("メッシュ単位のアウトライン", &m_ShowMeshOutlineWindow))
    {
        ImGui::End();
        return;
    }

    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity))
    {
        ImGui::TextWrapped("アウトライナーでメッシュ付きモデルを選択してください。");
        ImGui::End();
        return;
    }

    ImGui::TextWrapped("選択中: %s", GetEntityDisplayName(m_SelectedEntity));
    ImGui::Separator();
    if (!IsModelMaterialEntity(m_SelectedEntity))
    {
        ImGui::TextWrapped("メッシュ付きモデルを選択してください。");
        ImGui::End();
        return;
    }

    DrawToonMeshOutlineInspector(m_SelectedEntity, false);
    ImGui::End();
}

void ImGuiManager::DrawMeshShadingWindow()
{
    ImGui::SetNextWindowSize(ImVec2(760.0f, 420.0f), ImGuiCond_FirstUseEver);
    if (!EditorWindowRegistry::BeginEditorWindow("メッシュ単位のシェーディング", &m_ShowMeshShadingWindow))
    {
        ImGui::End();
        return;
    }

    if (m_SelectedEntity == g_kINVALID_ENTITY || !Registry::IsAlive(m_SelectedEntity))
    {
        ImGui::TextWrapped("アウトライナーでメッシュ付きモデルを選択してください。");
        ImGui::End();
        return;
    }

    ImGui::TextWrapped("選択中: %s", GetEntityDisplayName(m_SelectedEntity));
    ImGui::Separator();
    if (!IsModelMaterialEntity(m_SelectedEntity))
    {
        ImGui::TextWrapped("メッシュ付きモデルを選択してください。");
        ImGui::End();
        return;
    }

    DrawMeshShadingInspector(m_SelectedEntity, false);
    ImGui::End();
}

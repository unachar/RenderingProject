#include "pch.h"
#include "niagarawindow.h"
#include "geometrynodewindow.h"
#include "editorprofiler.h"
#include "unacodespacewindow.h"
#include "unablueprintwindow.h"
#include "imguimanager.h"
#include "editorworkspace.h"
#include "animationpreviewwindow.h"
#include "proceduralstudiowindow.h"
#include "sequencerbridge.h"
#include "editorshell.h"
#include "editorqol.h"

void ImGuiManager::InitializeWorkspaces()
{
    auto& workspaces = EditorWorkspaceManager::Get();
    auto& registry = workspaces.Registry();
    if (registry.Windows().empty())
    {
        // {Id（保存キー・変更しない）, メニュー/タブの表示名, DockTitle（Draw の無いウィンドウでは実際の ImGui 名・変更しない）,
        //  表示フラグ, 描画, メニューの見出し, コマンド検索用の英語名}
        using namespace EditorWindowGroup;
        registry.RegisterWindow({"scene", "ビューポート", "シーンビュー", &m_ShowSceneViewWindow, DrawSceneViewWindow,
                                 kScene, "3D Viewport"});
        registry.RegisterWindow({"hierarchy", "アウトライナー", "ヒエラルキー", &m_ShowHierarchyWindow,
                                 DrawHierarchyWindow, kScene, "Scene Outliner Hierarchy"});
        registry.RegisterWindow({"inspector", "インスペクター", "インスペクター", &m_ShowInspectorWindow,
                                 DrawInspectorWindow, kScene, "Inspector Details"});
        registry.RegisterWindow({"assets", "コンテンツブラウザー", "プロジェクト", &m_ShowAssetBrowser,
                                 DrawAssetBrowserWindow, kScene, "Content Browser Assets"});
        registry.RegisterWindow({"console", "出力ログ", "ログ", &m_ShowLogWindow, DrawLogWindow, kScene,
                                 "Console Output Log"});
        registry.RegisterWindow({"history", "操作履歴", "Undo History", &m_ShowHistoryWindow,
                                 EditorShell::DrawHistoryWindow, kScene, "Undo History"});
        registry.RegisterWindow({"changes", "変更一覧", "変更一覧", &EditorQol::s_ShowChangesWindow,
                                 EditorQol::DrawChangesWindow, kScene, "Changes"});

        registry.RegisterWindow({"material", "マテリアルエディター", "マテリアルエディター", &m_ShowMaterialEditorWindow,
                                 DrawMaterialEditorWindow, kAuthoring, "Material Editor"});
        registry.RegisterWindow({"geometry_nodes", "ジオメトリノード", "ジオメトリノード", &GeometryNodeWindow::s_Visible,
                                 GeometryNodeWindow::Draw, kAuthoring, "Geometry Nodes Procedural Modeling Graph"});
        registry.RegisterWindow({"procedural_studio", "プロシージャルスタジオ", "プロシージャルスタジオ",
                                 &m_ShowProceduralStudioWindow,
                                 [] { ProceduralStudioWindow::Draw(&m_ShowProceduralStudioWindow); }, kAuthoring,
                                 "Procedural Studio"});
        registry.RegisterWindow({"procedural", "プロシージャルパラメーター", "プロシージャルエディター",
                                 &m_ShowProceduralWindow, DrawProceduralWindow, kAuthoring, "Procedural Parameters"});
        registry.RegisterWindow({"animation", "アニメーションプレビュー", "アニメーションプレビュー",
                                 &m_ShowAnimationPreviewWindow,
                                 [] { AnimationPreviewWindow::Draw(&m_ShowAnimationPreviewWindow); }, kAuthoring,
                                 "Animation Preview"});
        registry.RegisterWindow({"niagara", "Niagara（パーティクル）", "Niagara", &m_ShowNiagaraWindow,
                                 [] { NiagaraWindow::Draw(&m_ShowNiagaraWindow); }, kAuthoring, "Niagara Particles"});
        registry.RegisterWindow({"una_codespace", "UNA Code Space（スクリプト）", "UNA Code Space",
                                 &m_ShowUnaCodeSpaceWindow,
                                 [] { UnaCodeSpaceWindow::Draw(&m_ShowUnaCodeSpaceWindow); }, kAuthoring,
                                 "UNA Script Code Space Editor IntelliSense C++"});
        registry.RegisterWindow({"una_blueprint", "UNA Blueprint（ノードスクリプト）", "UNA Blueprint",
                                 &m_ShowUnaBlueprintWindow,
                                 [] { UnaBlueprintWindow::Draw(&m_ShowUnaBlueprintWindow); }, kAuthoring,
                                 "UNA Blueprint Visual Scripting Node Graph Event"});
        registry.RegisterWindow({"chemistry", "化学シミュレーション", "化学シミュレーション", &m_ShowChemistryWindow,
                                 DrawChemistryWindow, kAuthoring, "Science Chemistry Simulation NaCl Diffusion"});
        registry.RegisterWindow({"science_settings", "科学設定", "科学設定", &m_ShowScienceSettingsWindow,
                                 DrawScienceSettingsWindow, kAuthoring,
                                 "Science Settings Atmosphere Weather Temperature Pressure Humidity Cloud Simulation"});
        registry.RegisterWindow({"science_studio", "ScienceStudio", "ScienceStudio", &m_ShowScienceStudioWindow,
                                 DrawScienceStudioWindow, kAuthoring,
                                 "Science Studio Heat Chemistry Combustion Corrosion Optics Erosion FDTD Plasma Gravity "
                                 "Growth Autodiff Validation Profiler Substance Field Visualizer"});
        registry.RegisterWindow({"sequencer", "シーケンサー", "シーケンサー", &m_ShowSequencerWindow,
                                 [] { SequencerEditorBridge::Draw(&m_ShowSequencerWindow); }, kAuthoring, "Sequencer"});
        registry.RegisterWindow({"textures", "テクスチャ一覧", "テクスチャ一覧", &m_ShowTextureListWindow, {}, kAuthoring,
                                 "Texture Viewer"});

        registry.RegisterWindow({"render_settings", "レンダー設定", "レンダーコントロール", &m_ShowAdjustmentPanel,
                                 DrawAdjustmentPanel, kRendering, "Rendering Settings"});
        registry.RegisterWindow({"atmosphere", "大気シミュレーション", "大気シミュレーション", &m_ShowAtmosphereWindow,
                                 DrawAtmosphereWindow, kRendering, "Atmosphere"});
        registry.RegisterWindow({"clouds", "プロシージャルクラウド", "プロシージャルクラウド", &m_ShowCloudWindow, {},
                                 kRendering, "Clouds"});
        registry.RegisterWindow({"raytracing", "レイトレーシング", "レイトレーシング", &m_ShowRaytracingWindow,
                                 DrawRaytracingWindow, kRendering, "Ray Tracing"});
        registry.RegisterWindow({"rim", "リム設定", "リム設定", &m_ShowRimSettingsWindow, DrawRimSettingsWindow,
                                 kRendering, "Rim Light"});
        registry.RegisterWindow({"outline", "メッシュ単位のアウトライン", "メッシュ単位のアウトライン",
                                 &m_ShowMeshOutlineWindow, DrawMeshOutlineWindow, kRendering, "Mesh Outline"});
        registry.RegisterWindow({"mesh_shading", "メッシュ単位のシェーディング", "メッシュ単位のシェーディング",
                                 &m_ShowMeshShadingWindow, DrawMeshShadingWindow, kRendering, "Mesh Shading"});

        registry.RegisterWindow({"project_settings", "環境設定", "環境設定", &m_ShowProjectSettingsWindow,
                                 DrawProjectSettingsWindow, kSettings, "Project Settings"});
        registry.RegisterWindow({"physics_settings", "物理設定", "物理設定", &m_ShowPhysicsSettingsWindow,
                                 DrawPhysicsSettingsWindow, kSettings, "Physics Settings"});
        registry.RegisterWindow({"preferences", "エディター設定", "エディター設定", &m_ShowPreferencesWindow,
                                 EditorShell::DrawPreferencesWindow, kSettings, "Editor Preferences"});

        registry.RegisterWindow({"profiler", "プロファイラー", "プロファイラー", &EditorProfiler::s_Visible, EditorProfiler::Draw,
                                 kDebug, "Profiler GPU CPU Timeline VRAM Memory Frame Time"});
        registry.RegisterWindow({"render_graph", "Render Graph", "Render Graph", &EditorProfiler::s_GraphVisible,
                                 EditorProfiler::DrawGraph, kDebug, "Render Graph Pass Barrier Resource Lifetime"});
        registry.RegisterWindow({"render_debug", "描画の概要", "描画概要", &m_ShowRenderDebugger,
                                 DrawRenderDebuggerWindow, kDebug, "Rendering Overview"});
        registry.RegisterWindow({"performance", "パフォーマンス", "パフォーマンス", &m_ShowPerformanceWindow,
                                 DrawPerformanceWindow, kDebug, "Performance Profiler"});
        registry.RegisterWindow({"gbuffer", "G バッファー表示", "Gバッファ", &m_ShowGBufferWindow, DrawGBufferWindow,
                                 kDebug, "GBuffer Viewer"});
        registry.RegisterWindow({"gpu_scene", "GPU Scene", "GPU Scene", &m_ShowGpuSceneWindow, {}, kDebug});
        registry.RegisterWindow({"gpu_driven", "GPU Driven Rendering", "GPU Driven Rendering", &m_ShowGpuDrivenWindow,
                                 {}, kDebug});
        registry.RegisterWindow({"visibility", "Visibility", "Visibility", &m_ShowVisibilityWindow, {}, kDebug});
        registry.RegisterWindow({"mesh_shader", "Mesh Shader", "Mesh Shader", &m_ShowMeshShaderWindow, {}, kDebug});
        registry.RegisterWindow({"mesh_nodes", "Mesh Nodes", "Mesh Nodes", &m_ShowMeshNodesWindow, {}, kDebug});
        registry.RegisterWindow({"asset_streaming", "Asset Streaming", "Asset Streaming", &m_ShowAssetStreamingWindow,
                                 {}, kDebug});
        registry.RegisterWindow({"virtual_geometry", "Nanite / LOD", "Nanite / LOD", &m_ShowVirtualGeometryWindow, {},
                                 kDebug});
    }
    // 最適化：環境変数の確認は初回だけ（以前は毎フレーム GetEnvironmentVariableA を呼んでいた）
    static const bool validation = [] {
        char validationMode[8]{};
        return GetEnvironmentVariableA("DX12_VALIDATION_MODE", validationMode, sizeof(validationMode)) > 0 &&
               atoi(validationMode) != 0;
    }();
    workspaces.Initialize(!validation);
}

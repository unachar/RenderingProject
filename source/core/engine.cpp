#include "pch.h"

#include "engine.h"
#include "camera.h"
#include "componentmanager.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "imguimanager.h"
#include "input.h"
#include "materialgraphshader.h"
#include "modelmanager.h"
#include "performancegovernor.h"
#include "projectmanager.h"
#include "renderconfiguration.h"
#include "renderframe.h"
#include "renderprofiler.h"
#include "systemmanager.h"
#include "world.h"
#include "science/core/scienceengine.h"
#include "science/gpu/computesolver.h"
#include "science/matter/mattersimulation.h"
#include "science/presentation/mattersurface.h"
#include "science/presentation/sciencescenedisplay.h"
#include "../../External/tracy/public/tracy/Tracy.hpp"

#include <chrono>

void Engine::Init()
{
    World::Init();
    ProjectManager::Init();
    Input::Init();
    SystemManager::Init();
    Camera::Create();
}

void Engine::Uninit()
{
    const auto shutdownBegin = std::chrono::steady_clock::now();
    // メインループはもう回らない（MaterialGraphGpu::Execute が呼ばれない）ので、未記録の GPU ジョブを最初に取り消す。
    // これをしないと、ライブ評価 / ベイクのワーカーが Wait のタイムアウトまで待ち続け、終了処理が数秒〜数十秒止まる。
    MaterialGraphGpu::CancelAll();
    WriteGraphicsLog("Shutdown: wait for graphics queue\n");
    GraphicsDevice::WaitForGpuIdle();
    WriteGraphicsLog("Shutdown: stop simulation and save settings\n");
    Science::ScienceEngine::Shutdown();
    Science::ComputeSolver::Shutdown(); // 科学計算の GPU 資源（デバイスより先に解放する）
    if (ProjectManager::IsPlaying())
    {
        ProjectManager::Stop();
    }
    ImGuiManager::SaveProjectSettings();
    WriteGraphicsLog("Shutdown: release systems\n");
    SystemManager::Uninit();
    ModelManager::Uninit();
    ComponentManager::Uninit();
    ProjectManager::Uninit();

    Input::Uninit();
    WriteGraphicsLog("Shutdown: release graphics device\n");
    GraphicsDevice::Uninit();
    WriteGraphicsLog("Shutdown: engine released (%.0f ms)\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - shutdownBegin).count());
}

void Engine::PrepareForFastExit()
{
    const auto shutdownBegin = std::chrono::steady_clock::now();
    MaterialGraphGpu::CancelAll();
    WriteGraphicsLog("Shutdown(fast): wait for graphics queue\n");
    GraphicsDevice::WaitForGpuIdle();
    WriteGraphicsLog("Shutdown(fast): save settings\n");
    Science::ScienceEngine::Shutdown();
    Science::ComputeSolver::Shutdown(); // 科学計算の GPU 資源（デバイスより先に解放する）
    if (ProjectManager::IsPlaying())
    {
        ProjectManager::Stop();
    }
    ImGuiManager::SaveProjectSettings();
    ImGuiManager::PrepareForExit();
    WriteGraphicsLog("Shutdown(fast): ready to exit (%.0f ms)\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - shutdownBegin).count());
}

void Engine::Run()
{
    ZoneScopedN("Engine frame");
    const uint64_t previousSerial = RenderProfiler::GetFrameSerial();
    const auto frameBegin = std::chrono::steady_clock::now();
    RenderConfiguration::ApplyPendingRenderMode();
    RenderConfiguration::ApplyPendingHdr();
    PerformanceGovernor::Update();
    RenderConfiguration::ApplyPendingResolutionScale();
    Update();
    Draw();
    if (RenderProfiler::GetFrameSerial() != previousSerial)
    {
        const double milliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frameBegin).count();
        RenderProfiler::RecordCpuFrameTime(RenderProfiler::GetFrameSerial(), milliseconds);
    }
    FrameMark;
}

void Engine::Update()
{
    ZoneScopedN("Engine update");
    World::Update();
    Input::Update();

    // Esc：終了（未保存のシーンがあれば確認）。文字入力中やポップアップ表示中は終了しない
    if (Input::IsKeyPress(VK_ESCAPE) && !ImGui::GetIO().WantTextInput &&
        !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
    {
        ImGuiManager::RequestQuit();
    }

    SystemManager::UpdateSystem();
    // 科学計算は描画フレームとは独立した物理時間で進み、各ソルバーの更新頻度はスケジューラーが決める。
    const double scienceDelta = ImGui::GetIO().DeltaTime;
    const auto scienceBegin = std::chrono::steady_clock::now();
    Science::SimulationScheduler::TimingSink scienceTiming = nullptr;
    if (RenderProfiler::IsEnabled())
    {
        scienceTiming = &RenderProfiler::RecordPreRenderCpuPass;
    }
    Science::ScienceEngine::Update(scienceDelta, scienceTiming, Science::ScienceSceneDisplay::PrepareScene());
    Science::MatterSimulation::Update(scienceDelta, ProjectManager::IsPlaying());
    Science::MatterSurface::Update();
    const auto displayBegin = std::chrono::steady_clock::now();
    // Science シーンのプレーンに、科学計算の結果をテクスチャとして描く（シーンが使っているものだけ）
    Science::ScienceSceneDisplay::Update(scienceDelta);
    if (RenderProfiler::IsEnabled())
    {
        using Milliseconds = std::chrono::duration<double, std::milli>;
        RenderProfiler::RecordPreRenderCpuPass("Science Simulation", Milliseconds(displayBegin - scienceBegin).count());
        RenderProfiler::RecordPreRenderCpuPass(
            "Science Scene Display", Milliseconds(std::chrono::steady_clock::now() - displayBegin).count());
    }
}

void Engine::Draw()
{
    ZoneScopedN("Engine draw submission");
    RenderFrame::BeginDraw();

    RenderProfiler::DrawImGuiWindow();

    SystemManager::RenderFlow();

    RenderFrame::EndDraw();
}

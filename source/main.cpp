#include "pch.h"
#include "dxccompiler.h"
#include "cachepaths.h"
#include "dxcshaderwarmup.h"
#include "input.h"
#include "main.h"
#include "resource.h"
#include "engine.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "imguimanager.h"
#include <memory>
#include <shellapi.h>
#include "renderconfiguration.h"
#include "renderingvalidation.h"
#include "performancegovernor.h"
#include "renderbenchmark.h"
#include "thumbnailvalidation.h"
#include "materialmanager.h"
#include "meshshader/meshshaderrenderer.h"
#include "psomanager.h"
#include "rayreflections.h"
#include "vertexdeformation.h"
#include "materialpreview.h"
#include "materialgraphshader.h"
#include "assetthumbnailmanager.h"
#include "startupsplash.h"
#include "projectmanager.h"
#include "world.h"
#include "systems/scriptsystem.h"
#include <chrono>
#include <thread>

extern "C"
{
    __declspec(dllexport) extern const UINT D3D12SDKVersion = D3D12_PREVIEW_SDK_VERSION;
    __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}

static bool g_IsResizing = false;
static bool g_IsShuttingDown = false; // 終了処理中は WM_SIZE などでスワップチェーンを作り直さない

static bool IsAutomatedBenchmark()
{
    char value[16]{};
    return GetEnvironmentVariableA("DX12_BENCHMARK_FRAMES", value, static_cast<DWORD>(size(value))) > 0 &&
           atoi(value) > 0;
}

// 起動直後に裏で走り、終わるまでエディターの操作が重くなったり描画が途中で変わったりする処理が残っているか。
//  ・反射 / Realtime GI のパイプライン作成（終わるまで反射 / GI が無効で、終わった瞬間に絵が変わる）
//  ・シェーダーの先行コンパイルと、裏のスレッドでの DXC コンパイル（CPU を使い切る）
//  ・マテリアルグラフの専用シェーダーの作成待ち
bool HasStartupBackgroundWork()
{
    if (RayReflections::ArePipelinesPending())
    {
        return true;
    }
    if (DxcShaderWarmup::HasPendingWork())
    {
        return true;
    }
    return MaterialGraphSpecialization::GetStatistics().PendingJobs > 0;
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    if (uMsg == WM_INPUT)
    {
        // マウスの相対移動量（右クリックの視点移動用）。処理後は DefWindowProc に渡す
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) !=
                static_cast<UINT>(-1) &&
            raw.header.dwType == RIM_TYPEMOUSE && (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0)
        {
            Input::AddRawMouseDelta(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
        }
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }
    if (uMsg == WM_DROPFILES)
    {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        // ドロップ位置（クライアント座標）。プロシージャルスタジオなど、位置で受け取り先を決めるウィンドウ用。
        POINT point{};
        const bool hasPoint = DragQueryPoint(drop, &point) != FALSE;
        const UINT count = DragQueryFileA(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i)
        {
            char path[MAX_PATH]{};
            if (DragQueryFileA(drop, i, path, MAX_PATH) > 0)
            {
                ImGuiManager::HandleDroppedFile(path, hasPoint, static_cast<float>(point.x),
                                                static_cast<float>(point.y));
            }
        }
        DragFinish(drop);
        return 0;
    }

    // ×ボタン / Alt+F4：未保存のシーンがあれば「保存しますか？」を出す
    // （デバイスロスト時などにエンジンから送られる WM_CLOSE はそのまま閉じる）
    if (uMsg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_CLOSE)
    {
        ImGuiManager::RequestQuit();
        return 0;
    }

    if (ImGuiManager::HandleWndProc(hwnd, uMsg, wParam, lParam))
    {
        return true;
    }

    if (uMsg == WM_DESTROY)
    {
        PostQuitMessage(0);
        return 0;
    }
    if (uMsg == WM_ENTERSIZEMOVE)
    {
        g_IsResizing = true;
        SetTimer(hwnd, 1, 16, NULL);
        return 0;
    }
    if (uMsg == WM_EXITSIZEMOVE)
    {
        g_IsResizing = false;
        KillTimer(hwnd, 1);
        RECT rc;
        GetClientRect(hwnd, &rc);
        UINT width = rc.right - rc.left;
        UINT height = rc.bottom - rc.top;
        if (width > 0 && height > 0)
        {
            RenderConfiguration::Resize(width, height);
        }
        return 0;
    }
    if (uMsg == WM_TIMER && g_IsResizing && !g_IsShuttingDown)
    {
        RECT rc;
        GetClientRect(hwnd, &rc);
        const UINT width = static_cast<UINT>(rc.right - rc.left);
        const UINT height = static_cast<UINT>(rc.bottom - rc.top);
        if (width > 0 && height > 0)
        {
            RenderConfiguration::Resize(width, height);
        }
        return 0;
    }
    if (uMsg == WM_SIZE)
    {
        if (!g_IsShuttingDown && !g_IsResizing && wParam != SIZE_MINIMIZED)
        {
            UINT width = LOWORD(lParam);
            UINT height = HIWORD(lParam);
            if (width > 0 && height > 0)
            {
                RenderConfiguration::Resize(width, height);
            }
        }
        return 0;
    }

    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

static bool IsPhysicsSmokeTest()
{
    char value[8]{};
    return GetEnvironmentVariableA("DX12_PHYSICS_SMOKE_TEST", value, static_cast<DWORD>(size(value))) > 0 &&
           atoi(value) != 0;
}

// ビルド時のシェーダーのクック（DirectX12.exe --cook-shaders）。ウィンドウもデバイスも作らずに、
// 前回の起動で記録したシェーダーをすべてディスクキャッシュへコンパイルして終了する。
// ビルド（config/msbuild/ParallelBuild.targets）から呼ばれ、失敗してもビルドは止めない（常に 0 を返す）。
int RunShaderCook()
{
    SetGraphicsLogFile("Data/Logs/shader_cook_log.txt");
    // ビルド中は C++ のコンパイル（cl.exe が論理コア数だけ並ぶ）と並行するので、メモリを使い切らない数にする。
    // 14 スレッドでは 16 GB の環境で空きメモリが 200 MB を切った。DX12_SHADER_COOK_THREADS で変えられる。
    unsigned threadCount = (std::min)(8u, (std::max)(2u, std::thread::hardware_concurrency() / 2u));
    char threadValue[8]{};
    if (GetEnvironmentVariableA("DX12_SHADER_COOK_THREADS", threadValue, sizeof(threadValue)) > 0 &&
        atoi(threadValue) > 0)
    {
        threadCount = static_cast<unsigned>(atoi(threadValue));
    }
    const auto startTime = chrono::steady_clock::now();
    const size_t requestCount = DxcShaderWarmup::CookManifest(threadCount);
    const double seconds = chrono::duration<double>(chrono::steady_clock::now() - startTime).count();
    WriteGraphicsLog("Shader cook: %zu requests, %u threads, %.1f s\n", requestCount, threadCount, seconds);
    return 0;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR commandLine, int nCmdShow)
{
#ifdef NDEBUG
    // Release defaults are process-local. An explicit launch option can still select a fallback.
    constexpr const char* releaseFeatures[] = {
        "DX12_PHASE5_MESH_SHADER", "DX12_VIRTUAL_GEOMETRY_ENABLED", "DX12_RTX_MEGA_GEOMETRY",
        "DX12_RENDERGRAPH_ASYNC", "DX12_TRANSIENT_ALIAS", "DX12_MATERIAL_SHADING_RATE",
        "DX12_USE_ACL_ANIMATION"};
    for (const char* feature : releaseFeatures)
    {
        if (GetEnvironmentVariableA(feature, nullptr, 0) == 0 &&
            GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        {
            SetEnvironmentVariableA(feature, "1");
        }
    }
#endif
    const bool automatedBenchmark = IsAutomatedBenchmark();
    char rayTelemetry[8]{};
    GetEnvironmentVariableA("DX12_RAY_TELEMETRY", rayTelemetry, sizeof(rayTelemetry));
    RayTelemetry::SetEnabled(atoi(rayTelemetry) != 0);
    char startupSmokeValue[16]{};
    GetEnvironmentVariableA("DX12_STARTUP_SMOKE_FRAMES", startupSmokeValue,
                            static_cast<DWORD>(size(startupSmokeValue)));
    const int startupSmokeFrames = (max)(0, atoi(startupSmokeValue));
    const bool thumbnailValidation = ThumbnailValidation::Enabled();
    char resizeSmokeValue[8]{};
    GetEnvironmentVariableA("DX12_RESIZE_SMOKE_TEST", resizeSmokeValue, static_cast<DWORD>(size(resizeSmokeValue)));
    const bool resizeSmoke = startupSmokeFrames > 0 && atoi(resizeSmokeValue) != 0;
    const bool renderingBenchmark = RenderBenchmark::IsEnabled();
    if (renderingBenchmark)
    {
        SetEnvironmentVariableA("DX12_VALIDATION_MODE", "1");
    }
    const bool automatedRun =
        automatedBenchmark || renderingBenchmark || IsPhysicsSmokeTest() || startupSmokeFrames > 0;
    if (automatedRun)
    {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    }
    char exePath[MAX_PATH]{};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);

    filesystem::path dir = filesystem::path(exePath).parent_path();
    filesystem::path runtimeRoot;
    for (int i = 0; i < 8 && !dir.empty(); ++i)
    {
        if (filesystem::exists(dir / "shader" / "hlsl" / "build") && filesystem::exists(dir / "asset"))
        {
            runtimeRoot = dir;
            break;
        }
        dir = dir.parent_path();
    }
    if (!runtimeRoot.empty())
    {
        SetCurrentDirectoryW(runtimeRoot.c_str());
    }
    filesystem::create_directories("Data/Logs");
    {
        char unaSmokeValue[8]{};
        if (GetEnvironmentVariableA("DX12_UNA_SMOKE_TEST", unaSmokeValue, sizeof(unaSmokeValue)) > 0 &&
            atoi(unaSmokeValue) != 0)
        {
            World::Init();
            ProjectManager::Init();
            World::Update();
            std::string unaReport;
            const bool unaPassed = ScriptSystem::RunSelfTests(unaReport);
            std::ofstream logFile("Data/Logs/una_smoke_test.log", std::ios::binary | std::ios::trunc);
            if (logFile.is_open())
            {
                logFile << (unaPassed ? "UNA_SMOKE_RESULT: PASS\n" : "UNA_SMOKE_RESULT: FAIL\n") << unaReport;
            }
            return unaPassed ? 0 : 1;
        }
    }
    CachePaths::Initialize();
    const bool cookShaders = commandLine && strstr(commandLine, "--cook-shaders") != nullptr;
    if (cookShaders)
    {
        return RunShaderCook();
    }
    WriteGraphicsLog("Step: WinMain begin\n");
    // 前回の起動で使ったシェーダーを、デバイス作成などと並行してワーカースレッドで先にコンパイルする。
    DxcShaderWarmup::Start();
    StartupSplash splash(hInstance, !automatedRun);

    const char className[] = "DX12AI_WindowClass";
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = className;
    wc.hIcon =
        static_cast<HICON>(LoadImageA(hInstance, MAKEINTRESOURCEA(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    RegisterClass(&wc);

    RECT rc = {0, 0, SCREEN_WIDTH, SCREEN_HEIGHT};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowEx(0, className, "DirectX12Window", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hInstance, nullptr);

    if (hwnd == nullptr)
    {
        return 0;
    }
    HICON appIcon =
        static_cast<HICON>(LoadImageA(hInstance, MAKEINTRESOURCEA(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    if (appIcon)
    {
        SendMessage(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIcon));
        SendMessage(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIcon));
    }
    WriteGraphicsLog("Step: window created\n");
    DragAcceptFiles(hwnd, TRUE);
    splash.SetProgress(5);

    // 反射 / Realtime GI のパイプライン（コールドスタートで約 2 分かかる）は、対話的な起動とスモークテストでは
    // ウィンドウ表示を待たせずバックグラウンドで作る。画像やフレームを比べる検証では、従来どおり同期で作る。
    char validationModeValue[8]{};
    GetEnvironmentVariableA("DX12_VALIDATION_MODE", validationModeValue, static_cast<DWORD>(size(validationModeValue)));
    char syncPipelinesValue[8]{};
    GetEnvironmentVariableA("DX12_SYNC_PIPELINES", syncPipelinesValue, static_cast<DWORD>(size(syncPipelinesValue)));
    const bool comparesRenderedFrames = automatedBenchmark || renderingBenchmark || thumbnailValidation ||
                                        RenderingValidation::IsEnabled() || atoi(validationModeValue) != 0;
    const bool forceSyncPipelines = atoi(syncPipelinesValue) != 0;
    RayReflections::SetAsyncPipelineCreation(!comparesRenderedFrames && !forceSyncPipelines);
    if (!GraphicsDevice::Init(hwnd))
    {
        splash.Close();
        if (!automatedRun)
        {
            MessageBoxA(hwnd, "Failed to initialize renderer.", "Error", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
    splash.SetProgress(40);

    RenderProfiler::SetPipelineStatisticsForced(automatedRun);
    if (renderingBenchmark)
    {
        RenderProfiler::SetEnabled(true);
    }
    // 自動テストは固定品質で比較するため、品質の自動調整を止める。
    PerformanceGovernor::GetOptions().Enabled = !automatedRun;
    WriteGraphicsLog("Step: Engine::Init\n");
    Engine::Init();
    WriteGraphicsLog("TMPDBG after Engine::Init\n");
    splash.SetProgress(75);
    MSG msg = {0};
    // Validation sequences own their frames. Normal startup and its smoke test
    // prepare the restored editor while the main window is still hidden.
    char validationMode[8]{};
    GetEnvironmentVariableA("DX12_VALIDATION_MODE", validationMode, static_cast<DWORD>(size(validationMode)));
    if ((!automatedRun || startupSmokeFrames > 0) && atoi(validationMode) == 0)
    {
        MaterialManager::PrepareStartupAssets();
        WriteGraphicsLog("TMPDBG after MM\n");
        const bool deformationReady = VertexDeformation::PreparePipeline();
        WriteGraphicsLog("TMPDBG after VD\n");
        const bool opaqueMeshReady = PsoManager::PrepareOpaqueMeshPipeline();
        WriteGraphicsLog("TMPDBG after PsoOpaque\n");
        MeshShaderRenderer::PreparePipelines();
        WriteGraphicsLog("TMPDBG after MSR\n");
        if (!deformationReady || !opaqueMeshReady)
        {
            WriteGraphicsLog("WARNING: startup mesh displacement pipeline preparation failed\n");
        }
        if (!MaterialPreview::PrepareStartupAssets())
        {
            WriteGraphicsLog("ERROR: startup asset preparation failed\n");
            Engine::Uninit();
            return 1;
        }
        // Initialize the graph preview compute pipeline before the first double click.
        // Its existing CPU fallback remains available if the GPU path cannot initialize.
        if (!MaterialGraphGpu::PrepareStartupAssets())
        {
            WriteGraphicsLog("Startup material graph preview: CPU fallback (%s)\n", MaterialGraphGpu::LastError());
        }
        WriteGraphicsLog("Step: startup assets prepared\n");
        splash.SetProgress(90);
        const auto preparationStart = std::chrono::steady_clock::now();
        unsigned preparedFrames = 0;
        // 裏の処理が途切れなく終わったと判断するまでの連続フレーム数。反射 / GI が有効になった直後の
        // フレームで作られる追加のパイプライン（NRD など）も、ウィンドウ表示前に作り終えるため。
        constexpr unsigned kQuietFramesBeforeShow = 3;
        unsigned quietFrames = 0;
        bool readyLastFrame = false;
        bool waitingForBackgroundWorkLogged = false;
        for (;;)
        {
            while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
                if (msg.message == WM_QUIT)
                {
                    Engine::Uninit();
                    return 1;
                }
            }
            Engine::Run();
            ++preparedFrames;
            if (HasStartupBackgroundWork())
            {
                quietFrames = 0;
            }
            else
            {
                ++quietFrames;
            }
            const bool assetsReady = preparedFrames >= 3 && ImGuiManager::StartupAssetBrowserReady() &&
                                     !AssetThumbnailManager::HasPendingVisibleAssets();
            const bool backgroundWorkDone = quietFrames >= kQuietFramesBeforeShow;
            if (assetsReady && !backgroundWorkDone && !waitingForBackgroundWorkLogged)
            {
                WriteGraphicsLog("Step: startup assets ready; waiting for background shader work\n");
                splash.SetProgress(95);
                waitingForBackgroundWorkLogged = true;
            }
            // Compose completed thumbnails once more before showing the window.
            // Run that frame through the same checks: restoring a tab can start new work.
            const bool ready = assetsReady && backgroundWorkDone;
            if (ready && readyLastFrame)
            {
                GraphicsDevice::WaitForGpuIdle();
                WriteGraphicsLog("Step: startup assets ready\n");
                break;
            }
            readyLastFrame = ready;
            // シェーダーをすべて作り直す初回起動でも、裏の処理を待つのは最大 5 分まで。
            if (std::chrono::steady_clock::now() - preparationStart > std::chrono::seconds(300))
            {
                // 初回起動などでシェーダーのコンパイルが長引いても終了せず、
                // ウィンドウを表示して残りの準備はメインループ側で続ける。
                WriteGraphicsLog("WARNING: startup assets not ready after timeout; showing window anyway\n");
                break;
            }
            MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }
    splash.Complete();
    WINDOWPLACEMENT placement{};
    placement.length = sizeof(placement);
    if (automatedRun || nCmdShow == SW_HIDE || !GetWindowPlacement(hwnd, &placement))
    {
        ShowWindow(hwnd, nCmdShow);
    }
    else
    {
        placement.showCmd = SW_SHOWMAXIMIZED;
        if (!SetWindowPlacement(hwnd, &placement))
        {
            ShowWindow(hwnd, nCmdShow);
        }
    }
    WriteGraphicsLog("Step: window shown\n");
    WriteGraphicsLog("Step: initialization complete; entering main loop\n");

    UINT64 completedFrames = 0;
    bool shaderWarmupFinished = false;
    while (msg.message != WM_QUIT)
    {
        // 起動時のシェーダー要求の記録は、バックグラウンドのパイプライン作成が終わるまで続ける
        // （その要求も次回の先行コンパイルの対象にするため）。
        if (!shaderWarmupFinished && !RayReflections::ArePipelinesPending())
        {
            DxcShaderWarmup::FinishStartup();
            shaderWarmupFinished = true;
        }
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT)
            {
                break;
            }
        }

        if (msg.message == WM_QUIT)
        {
            break;
        }

        if (!automatedRun && (IsIconic(hwnd) || !IsWindowVisible(hwnd)))
        {
            MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }

        if (!automatedRun && GetForegroundWindow() != hwnd)
        {
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }

        if (completedFrames == 0)
        {
            WriteGraphicsLog("Step: first frame begin\n");
        }
        if (resizeSmoke &&
            (completedFrames == 8 || completedFrames == 40 || completedFrames == 72 || completedFrames == 104))
        {
            const UINT resizeWidths[] = {1919, 1200, 1920, 1200};
            const UINT resizeHeights[] = {677, 600, 1080, 600};
            const UINT step = static_cast<UINT>((completedFrames - 8) / 32);
            WriteGraphicsLog("Resize smoke: frame=%llu extent=%ux%u\n", completedFrames, resizeWidths[step],
                             resizeHeights[step]);
            RenderConfiguration::Resize(resizeWidths[step], resizeHeights[step]);
        }
        if (renderingBenchmark)
        {
            RenderBenchmark::BeforeFrame(completedFrames);
        }
        else
        {
            RenderingValidation::BeforeFrame(completedFrames);
        }
        bool deviceLost = false;
        try
        {
            Engine::Run();
        }
        catch (const std::exception& error)
        {
            // デバイス削除後は D3D12 の呼び出しがすべて失敗し、各所の ThrowIfFailed が例外を投げる。
            // それ以外の例外は従来どおり上へ投げる
            if (!GraphicsDevice::IsDeviceRemoved())
            {
                throw;
            }
            WriteGraphicsLog("Device removed; exception during frame: %s\n", error.what());
            deviceLost = true;
        }
        catch (...)
        {
            if (!GraphicsDevice::IsDeviceRemoved())
            {
                throw;
            }
            deviceLost = true;
        }
        if (deviceLost || GraphicsDevice::IsDeviceRemoved())
        {
            // GPU がハング / 削除された：これ以上フレームを回さず、ログを残して終了する
            WriteGraphicsLog("Device removed; leaving main loop (see Data/Logs/device_removed.log)\n");
            if (!automatedRun)
            {
                MessageBoxW(hwnd,
                            L"GPU がハングしたため（DXGI_ERROR_DEVICE_HUNG）、終了します。\n"
                            L"詳細は Data/Logs/device_removed.log を参照してください。",
                            L"デバイスが削除されました", MB_OK | MB_ICONERROR);
            }
            break;
        }
        if (renderingBenchmark)
        {
            RenderBenchmark::AfterFrame();
        }
        else
        {
            RenderingValidation::AfterFrame(completedFrames);
        }
        if (completedFrames == 0)
        {
            WriteGraphicsLog("Step: first frame complete\n");
        }
        ++completedFrames;
        if (RenderBenchmark::ShouldStop(completedFrames))
        {
            PostQuitMessage(0);
        }
        if (startupSmokeFrames > 0 && completedFrames >= static_cast<UINT64>(startupSmokeFrames))
        {
            PostQuitMessage(0);
        }
        if (thumbnailValidation && ThumbnailValidation::IsComplete())
        {
            PostQuitMessage(0);
        }
    }
    // 終了が決まったら、後片付け（ワーカーの完了待ち・設定の保存・GPU 資源の解放）より先にウィンドウを消す。
    // 以前は Uninit が終わるまで応答しないウィンドウが残り、×ボタン後に「待たされている」状態に見えていた。
    g_IsShuttingDown = true;
    if (!automatedRun && IsWindow(hwnd))
    {
        ShowWindow(hwnd, SW_HIDE);
    }
    DxcShaderWarmup::Shutdown();
    const bool featuresPassed = renderingBenchmark ? RenderBenchmark::Finish() : RenderingValidation::Finish();
    // 対話的な終了は高速終了にする。
    // 以前は Engine::Uninit と、WinMain から戻った後の静的オブジェクトの破棄で、バックグラウンドの計算
    // （VG の BuildQueue の join、雲のノイズ / VG / メッシュレットの std::async の future、シェーダーのコンパイル、
    //  プロシージャル生成、サムネイルの準備など）が終わるまで待っていた。ウィンドウは消えてもプロセスが残り、
    // デバッガーのセッション（ビルドの実行）が止まらなかった。
    // 保存が必要なもの（設定・ワークスペース・グラフの復旧・保存中のシーン）だけを書き、GPU の完了を待ってから
    // TerminateProcess で終了する。キャッシュの書き込みは一時ファイル → 置換なので、途中で終わっても壊れない。
    // 自動テスト / 検証、または DX12_FULL_SHUTDOWN=1 のときは従来どおり全部解放する（リーク確認用）。
    char fullShutdownValue[8]{};
    const bool fullShutdown =
        automatedRun ||
        (GetEnvironmentVariableA("DX12_FULL_SHUTDOWN", fullShutdownValue, sizeof(fullShutdownValue)) > 0 &&
         atoi(fullShutdownValue) != 0);
    if (!fullShutdown)
    {
        Engine::PrepareForFastExit();
        const UINT exitCode = featuresPassed ? 0u : 1u;
        TerminateProcess(GetCurrentProcess(), exitCode);
        return static_cast<int>(exitCode); // TerminateProcess が失敗したときだけ到達する
    }
    Engine::Uninit();
    if (IsWindow(hwnd))
    {
        DestroyWindow(hwnd); // プロセス終了（静的オブジェクトの破棄）を待たずにウィンドウを破棄する
    }
    if (!featuresPassed)
    {
        return 1;
    }
    if (startupSmokeFrames > 0)
    {
        if (completedFrames < static_cast<UINT64>(startupSmokeFrames) &&
            !(thumbnailValidation && ThumbnailValidation::IsComplete()))
        {
            WriteGraphicsLog("ERROR: startup smoke test interrupted before target frame count\n");
            return 1;
        }
        WriteGraphicsLog("Step: startup smoke test complete; shutdown complete\n");
    }
    return 0;
}



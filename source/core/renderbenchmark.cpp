#include "pch.h"
#include "renderbenchmark.h"
#include "rendermeasurementwindow.h"
#include "renderprofiler.h"
#include "graphicsdevice.h"
#include "renderconfiguration.h"
#include "performancegovernor.h"
#include "imguimanager.h"
#include "projectmanager.h"
#include "componentmanager.h"
#include "world.h"
#include "camera.h"
#include "daynightcycle.h"
#include "raytracing.h"
#include "nrddenoiser.h"
#include "graphicslog.h"
#include "rendercapture.h"
#include "megalights.h"
#include "renderquality.h"
#include "renderersettings.h"
#include "virtualgeometry/virtualgeometrystreaming.h"
#include "virtualgeometry/virtualgeometrytraversal.h"
#include "meshshader/meshshaderrenderer.h"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <unordered_map>
#include <cctype>

namespace
{
    struct Metadata
    {
        uint64_t SceneSignature = 0;
        uint64_t LocalUsage = 0;
        uint64_t LocalBudget = 0;
        bool MemoryValid = false;
        int DirectLighting = 0;
        UINT LocalLights = 0;
        bool RtxdiHistory = false;
        double RtxdiBufferMB = 0.0;
        int GiResampling = 0;
        bool GiActive = false;
        UINT LightSamples = 0;
        UINT LightSampleScale = 1;
        VirtualGeometryStreaming::Statistics GeometryStreaming{};
        UINT ClusteredBlas = 0;
        UINT InputWidth = 0, InputHeight = 0, OutputWidth = 0, OutputHeight = 0;
    };

    std::unique_ptr<RenderMeasurement::Window> g_Window;
    std::unordered_map<uint64_t, Metadata> g_Metadata;
    std::filesystem::path g_Directory;
    std::ofstream g_Frames, g_Passes, g_ApiCalls;
    std::ofstream g_Streaming, g_Captures;
    bool g_FixedCamera = false;
    uint64_t g_PeakLocalUsage = 0;
    ComPtr<IDXGIAdapter3> g_Adapter;
    RenderBenchmark::CapturePlan g_Plan;
    uint32_t g_SavedCaptures = 0;
    uint64_t g_FirstSerial = 0;
    uint64_t g_LastRecorded = 0;
    XMFLOAT3 g_CameraOrigin{}, g_CameraTarget{};
    bool g_HasCameraOverride = false;
    XMFLOAT3 g_OverrideOrigin{}, g_OverrideTarget{};
    bool g_DebugMeshletColors = false;
    bool g_DebugVgStats = false;
    bool g_Failed = false;
    bool g_SettingsCaptured = false;
    std::string g_LightingWorkload = "saved";
    bool g_DynamicLights = false;
    struct MovingLight
    {
        EntityID Entity;
        XMFLOAT3 Position;
        float Intensity;
    };
    std::vector<MovingLight> g_MovingLights;
    bool g_MovingLightsCaptured = false;

    void ApplyLightingWorkload(uint64_t frame)
    {
        if (g_LightingWorkload != "saved")
        {
            auto& rays = Raytracing::GetSettings();
            rays.Enabled = true;
            rays.RenderMode = Raytracing::Mode::Full;
            rays.Shadows = true;
            rays.Reflections = g_LightingWorkload != "direct";
            rays.AmbientOcclusion = g_LightingWorkload != "direct";
            MegaLights::GetSettings().Enabled = true;
            RenderQuality::Get().ReSTIRGI = g_LightingWorkload == "restir";
            if (g_LightingWorkload == "direct")
            {
                RendererSettings::SetGiMode(GlobalIlluminationMode::Off);
            }
            else
            {
                RendererSettings::SetGiMode(GlobalIlluminationMode::Realtime);
                RendererSettings::SetGiRadianceCacheEnabled(false);
            }
        }
        if (!g_DynamicLights || frame == 0)
        {
            return;
        }
        if (!g_MovingLightsCaptured)
        {
            for (EntityID entity : World::GetView<LightComponent, TransformComponent>())
            {
                const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
                if (!light.IsActive || (light.Type != LightType::Point && light.Type != LightType::Spot && light.Type != LightType::Rect))
                {
                    continue;
                }
                const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
                g_MovingLights.push_back({entity, transform.Position, light.Intensity});
            }
            g_MovingLightsCaptured = true;
            if (g_MovingLights.empty())
            {
                throw std::runtime_error("Dynamic-light workload has no active local lights");
            }
        }
        const float time = static_cast<float>(frame) / 60.0f;
        for (const auto& moving : g_MovingLights)
        {
            auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(moving.Entity);
            auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(moving.Entity);
            const float phase = static_cast<float>(moving.Entity % 29u) * 0.21666156f;
            transform.Position = moving.Position;
            transform.Position.x += 1.5f * sinf(time * 1.2f + phase);
            transform.Position.z += 1.5f * cosf(time * 1.2f + phase);
            transform.IsDirty = true;
            light.Intensity = moving.Intensity * (0.65f + 0.35f * sinf(time * 2.3f + phase));
        }
    }

    uint32_t ReadCount(const char* name, uint32_t fallback, uint32_t minimum, uint32_t maximum = 100000)
    {
        char value[32]{};
        const DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
        if (!length)
        {
            return fallback;
        }
        if (length >= sizeof(value) || value[0] == '-')
        {
            throw std::runtime_error(std::string("Invalid benchmark count: ") + name);
        }
        char* end = nullptr;
        const unsigned long parsed = strtoul(value, &end, 10);
        if (!end || end == value || *end || parsed < minimum || parsed > maximum)
        {
            throw std::runtime_error(std::string("Invalid benchmark count: ") + name);
        }
        return static_cast<uint32_t>(parsed);
    }

    void Hash(uint64_t& hash, const void* data, size_t bytes)
    {
        const auto* input = static_cast<const uint8_t*>(data);
        for (size_t index = 0; index < bytes; ++index)
        {
            hash ^= input[index];
            hash *= 1099511628211ull;
        }
    }

    uint64_t SceneSignature()
    {
        uint64_t hash = 14695981039346656037ull;
        for (EntityID entity : World::GetView<TransformComponent>())
        {
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            Hash(hash, &entity, sizeof(entity));
            Hash(hash, &transform.Position, sizeof(transform.Position));
            Hash(hash, &transform.Rotation, sizeof(transform.Rotation));
            Hash(hash, &transform.Scale, sizeof(transform.Scale));
        }
        if (g_DynamicLights)
        {
            for (const auto& moving : g_MovingLights)
            {
                const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(moving.Entity);
                Hash(hash, &light.Intensity, sizeof(light.Intensity));
            }
        }
        return hash;
    }

    void Nullable(std::ostream& stream, const std::optional<double>& value)
    {
        if (value && std::isfinite(*value))
        {
            stream << *value;
        }
        else
        {
            stream << "null";
        }
    }

    void CsvName(std::ostream& stream, const std::string& name)
    {
        stream << '"';
        for (char c : name)
        {
            if (c == '"')
            {
                stream << '"';
            }
            stream << c;
        }
        stream << '"';
    }

    void Initialize()
    {
        char workload[32]{};
        GetEnvironmentVariableA("DX12_BENCHMARK_LIGHTING_WORKLOAD", workload, sizeof(workload));
        if (workload[0])
        {
            g_LightingWorkload = workload;
        }
        if (g_LightingWorkload != "saved" && g_LightingWorkload != "direct" &&
            g_LightingWorkload != "raytracing" && g_LightingWorkload != "restir")
        {
            throw std::runtime_error("Unknown lighting benchmark workload");
        }
        char dynamicLights[8]{};
        g_DynamicLights = GetEnvironmentVariableA("DX12_BENCHMARK_DYNAMIC_LIGHTS", dynamicLights, sizeof(dynamicLights)) && atoi(dynamicLights) != 0;
        ApplyLightingWorkload(0);
        char native[8]{};
        g_Plan.Native = GetEnvironmentVariableA("DX12_RENDER_BENCHMARK_NATIVE", native, sizeof(native)) > 0 &&
                        atoi(native) != 0;
        char lowResolution[8]{};
        g_Plan.Low250p = GetEnvironmentVariableA("DX12_RENDER_BENCHMARK_250P", lowResolution,
                                                sizeof(lowResolution)) > 0 && atoi(lowResolution) != 0;
        g_Plan.FullHd = ReadCount("DX12_RENDER_BENCHMARK_1080P", 0, 0, 1) != 0;
        g_Plan.Warmup = ReadCount("DX12_RENDER_BENCHMARK_WARMUP", g_Plan.Warmup, 2);
        g_Plan.Samples = ReadCount("DX12_RENDER_BENCHMARK_SAMPLES", g_Plan.Samples, 2);
        g_Plan.Captures = ReadCount("DX12_RENDER_BENCHMARK_CAPTURE_FRAMES", 1, 1, 32);
        char label[128]{};
        GetEnvironmentVariableA("DX12_RENDER_BENCHMARK_RUN", label, sizeof(label));
        std::string name = label[0] ? label : "run-" + std::to_string(GetCurrentProcessId());
        if (!std::all_of(name.begin(), name.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '-' || c == '_';
            }))
        {
            throw std::runtime_error("Benchmark run ID must be a simple directory name");
        }
        g_Directory = std::filesystem::path("bin/validation/render-benchmark") / name;
        if (std::filesystem::exists(g_Directory))
        {
            throw std::runtime_error("Benchmark run directory already exists");
        }
        std::filesystem::create_directories(g_Directory);
        g_Frames.open(g_Directory / "frames.csv");
        g_Passes.open(g_Directory / "passes.csv");
        g_ApiCalls.open(g_Directory / "api_calls.csv");
        g_Streaming.open(g_Directory / "streaming.csv");
        if (g_Plan.Captures > 1)
        {
            g_Captures.open(g_Directory / "captures.csv");
            g_Captures << "FrameIndex,SceneSignature,CameraTargetHash\n";
            if (!g_Captures)
            {
                throw std::runtime_error("Cannot open benchmark capture list");
            }
        }
        g_Streaming << "Serial,ResidentPages,RequestedPages,LoadingPages,EvictedPages,IoErrors,DiskBytes,PoolBytes,"
                       "StagingBytes,IoMilliseconds,CopyMilliseconds,ClusteredBlas\n";
        g_FixedCamera = ReadCount("DX12_RENDER_BENCHMARK_FIXED_CAMERA", 0, 0) != 0;
        char cameraOverride[128]{};
        if (GetEnvironmentVariableA("DX12_BENCHMARK_CAMERA", cameraOverride, sizeof(cameraOverride)) > 0 &&
            cameraOverride[0] != '\0')
        {
            float ox = 0.0f;
            float oy = 0.0f;
            float oz = 0.0f;
            float tx = 0.0f;
            float ty = 0.0f;
            float tz = 0.0f;
            if (sscanf_s(cameraOverride, "%f,%f,%f,%f,%f,%f", &ox, &oy, &oz, &tx, &ty, &tz) == 6)
            {
                g_HasCameraOverride = true;
                g_OverrideOrigin = {ox, oy, oz};
                g_OverrideTarget = {tx, ty, tz};
            }
        }
        g_DebugMeshletColors = ReadCount("DX12_BENCHMARK_MESHLET_COLORS", 0, 0) != 0;
        g_DebugVgStats = ReadCount("DX12_BENCHMARK_VG_STATS", 0, 0) != 0 || g_DebugMeshletColors;
        g_Frames << std::setprecision(17);
        g_Passes << std::setprecision(17);
        g_Frames
            << "Serial,FrameIndex,FrameMs,CpuFrameMs,CpuRenderMs,GpuMs,GpuValid,SceneSignature,InputWidth,InputHeight,OutputWidth,OutputHeight,ProcessLocalUsageBytes,LocalBudgetBytes,ManagedAllocationBytes,RayCount,HistoryRejectionRate,ReflectionRays,GiRays,RadianceShadowRays,ReSTIRVisibilityRays,ShadowRays,AoRays,RayTelemetryValid,RayActiveProviders,RayMeasuredProviders,DirectLightingMode,LocalLights,RtxdiHistoryValid,RtxdiBufferMB,GiResamplingMode,GiActive,LightSamplesPerPixel,LightSampleScale\n";
        g_Passes << "Serial,Name,CpuInclusiveMs,GpuInclusiveMs,GpuExclusiveMs,Events,ValidGpuEvents,DroppedGpuEvents\n";
        g_ApiCalls << "Serial,DrawCalls,IndexedDrawCalls,DrawnInstances,DispatchCalls,DispatchThreadGroups,"
                      "ExecuteIndirectCalls,IndirectMaxCommands,PipelineStateBinds,GraphicsDescriptorTableBinds,"
                      "ComputeDescriptorTableBinds,ResourceBarrierCalls,ResourceBarrierCount,CullCandidates,"
                      "CullVisible,CullDispatches\n";
        if (!g_Frames || !g_Passes || !g_ApiCalls || !g_Streaming)
        {
            throw std::runtime_error("Cannot open benchmark output files");
        }
        ComPtr<IDXGIFactory4> factory;
        if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        {
            factory->EnumAdapterByLuid(GraphicsDevice::GetDevice()->GetAdapterLuid(), IID_PPV_ARGS(&g_Adapter));
        }
        std::ofstream metadata(g_Directory / "metadata.txt");
        metadata << "scenario=startup-camera-path-v1\nfixed_step_seconds=0.016666666666666666\nwarmup=" << g_Plan.Warmup
                 << "\nsamples=" << g_Plan.Samples << "\ndxr=" << Raytracing::IsAvailable()
                 << "\nnrd=" << NrdDenoiser::IsCompiled() << '\n';
        metadata
            << "requested_input_width=" << g_Plan.InputWidth() << "\nrequested_input_height=" << g_Plan.InputHeight()
            << "\nrequested_output_width=" << g_Plan.OutputWidth() << "\nrequested_output_height=" << g_Plan.OutputHeight() << '\n';
        if (g_Plan.Captures > 1)
        {
            metadata << "capture_frames=" << g_Plan.Captures << '\n';
        }
        metadata << "gpu_scope=direct-frame-commands\n";
        metadata << "direct_lighting=" << static_cast<int>(MegaLights::GetRequestedMode()) << '\n';
        metadata << "gi_resampling=" << RenderQuality::GetGiResamplingMode()
                 << "\nlighting_workload=" << g_LightingWorkload << "\ndynamic_lights=" << g_DynamicLights << '\n';
        metadata << "ray_telemetry_requested=" << RayTelemetry::Requested()
                 << "\nray_telemetry_scope=radiance-and-shadow-ao\n";
        metadata << "final_capture=png\n";
        const auto& capabilities = GraphicsDevice::GetFeatureCapabilities();
        metadata << "hardware_mesh_shaders=" << capabilities.MeshShader
                 << "\nhardware_dxr11=" << capabilities.Raytracing
                 << "\nhardware_sampler_feedback=" << capabilities.SamplerFeedback
                 << "\nhardware_reserved_texture_tiles=" << capabilities.ReservedResources << '\n';
#ifdef _DEBUG
        metadata << "configuration=Debug\n";
#else
        metadata << "configuration=Release\n";
#endif
        const LUID luid = GraphicsDevice::GetDevice()->GetAdapterLuid();
        metadata << "adapter_luid_high=" << luid.HighPart << "\nadapter_luid_low=" << luid.LowPart << '\n';
        if (g_Adapter)
        {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(g_Adapter->GetDesc1(&desc)))
            {
                metadata << "vendor_id=" << desc.VendorId << "\ndevice_id=" << desc.DeviceId
                         << "\ndedicated_video_bytes=" << desc.DedicatedVideoMemory << '\n';
            }
        }
        World::SetVSyncEnabled(false);
        World::SetFixedFrameRateEnabled(false);
        PerformanceGovernor::GetOptions().Enabled = false;
        if (ProjectManager::IsPlaying())
        {
            ProjectManager::Stop();
        }
        auto& cycle = DayNightCycle::GetSettings();
        cycle.Running = false;
        cycle.PreviewInEditor = false;
        RenderConfiguration::Resize(g_Plan.OutputWidth(), g_Plan.OutputHeight());
        RenderConfiguration::SetResolutionScale(g_Plan.Scale());
        const auto camera = Camera::GetCameraEntity();
        g_CameraOrigin = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
        g_CameraTarget = ComponentManager::GetComponentUnchecked<CameraComponent>(camera).Target;
        g_FirstSerial = RenderProfiler::GetFrameSerial() + 1;
        g_Window = std::make_unique<RenderMeasurement::Window>(g_FirstSerial, g_Plan.Warmup, g_Plan.Samples);
    }

    void Record(const RenderProfiler::FrameSnapshot& snapshot)
    {
        if (!g_Window || snapshot.Serial == g_LastRecorded)
        {
            return;
        }
        g_LastRecorded = snapshot.Serial;
        const RenderMeasurement::Sample sample{snapshot.Serial, snapshot.FrameIntervalMs, snapshot.CpuFrameMs,
                                               snapshot.GpuRenderMs, snapshot.GpuTimingValid};
        if (!g_Window->Record(sample))
        {
            return;
        }
        const auto found = g_Metadata.find(snapshot.Serial);
        if (found == g_Metadata.end())
        {
            g_Failed = true;
            return;
        }
        const auto& metadata = found->second;
        g_Frames << sample.Serial << ',' << sample.Serial - g_FirstSerial << ',' << sample.FrameMs << ','
                 << sample.CpuMs << ',' << snapshot.CpuRenderMs << ',';
        Nullable(g_Frames, sample.GpuValid ? std::optional<double>(sample.GpuMs) : std::nullopt);
        g_Frames << ',' << sample.GpuValid << ',' << metadata.SceneSignature << ',' << metadata.InputWidth << ','
                 << metadata.InputHeight << ',' << metadata.OutputWidth << ',' << metadata.OutputHeight << ',';
        if (metadata.MemoryValid)
        {
            g_Frames << metadata.LocalUsage << ',' << metadata.LocalBudget;
        }
        else
        {
            g_Frames << "null,null";
        }
        // 他の DXR ソースと NRD 内部の棄却情報はまだ取得できない。
        g_Frames << ",null,null,null";
        for (UINT channel = RAY_TELEMETRY_REFLECTION; channel <= RAY_TELEMETRY_AO; ++channel)
        {
            const uint32_t provider =
                channel <= RAY_TELEMETRY_RESTIR_VISIBILITY ? RayTelemetry::Radiance : RayTelemetry::ShadowAo;
            g_Frames << ',';
            if (snapshot.Rays.ProviderKnown(provider))
            {
                g_Frames << snapshot.Rays.Rays[channel];
            }
            else
            {
                g_Frames << "null";
            }
        }
        g_Frames << ',' << snapshot.Rays.Valid << ',' << snapshot.Rays.ActiveProviders << ','
                 << snapshot.Rays.MeasuredProviders << ',' << metadata.DirectLighting << ',' << metadata.LocalLights
                 << ',' << metadata.RtxdiHistory << ',' << metadata.RtxdiBufferMB << ',' << metadata.GiResampling
                 << ',' << metadata.GiActive << ',' << metadata.LightSamples << ',' << metadata.LightSampleScale << '\n';
        const auto& streaming = metadata.GeometryStreaming;
        g_Streaming << sample.Serial << ',' << streaming.Resident << ',' << streaming.Requested << ','
                    << streaming.Loading << ',' << streaming.Evicted << ',' << streaming.IoErrors << ','
                    << streaming.DiskBytes << ',' << streaming.PoolBytes << ',' << streaming.StagingBytes << ','
                    << streaming.IoMilliseconds << ',' << streaming.CopyMilliseconds << ',' << metadata.ClusteredBlas
                    << '\n';
        const auto& calls = snapshot.Calls;
        g_ApiCalls << sample.Serial << ',' << calls.DrawCalls << ',' << calls.IndexedDrawCalls << ','
                   << calls.DrawnInstances << ',' << calls.DispatchCalls << ',' << calls.DispatchThreadGroups << ','
                   << calls.ExecuteIndirectCalls << ',' << calls.IndirectMaxCommands << ',' << calls.PipelineStateBinds
                   << ',' << calls.GraphicsDescriptorTableBinds << ',' << calls.ComputeDescriptorTableBinds << ','
                   << calls.ResourceBarrierCalls << ',' << calls.ResourceBarrierCount << ',' << calls.CullCandidates
                   << ',' << calls.CullVisible << ',' << calls.CullDispatches << '\n';
        for (const auto& pass : snapshot.Passes)
        {
            g_Passes << sample.Serial << ',';
            CsvName(g_Passes, pass.Name);
            g_Passes << ',' << pass.CpuMs << ',';
            Nullable(g_Passes,
                     RenderMeasurement::IsGpuTimingComplete(pass.GpuEvents, pass.GpuSamples, snapshot.DroppedGpuEvents)
                         ? std::optional<double>(pass.GpuMs)
                         : std::nullopt);
            g_Passes << ',';
            Nullable(g_Passes, RenderMeasurement::IsGpuTimingComplete(pass.GpuEvents, pass.GpuExclusiveSamples,
                                                                      snapshot.DroppedGpuEvents)
                                   ? std::optional<double>(pass.GpuExclusiveMs)
                                   : std::nullopt);
            g_Passes << ',' << pass.GpuEvents << ',' << pass.GpuSamples << ',' << snapshot.DroppedGpuEvents << '\n';
        }
    }
}

bool RenderBenchmark::IsEnabled()
{
    static const bool enabled = [] {
        char value[8]{};
        return GetEnvironmentVariableA("DX12_RENDER_BENCHMARK", value, sizeof(value)) > 0 && atoi(value) != 0;
    }();
    return enabled;
}

void RenderBenchmark::BeforeFrame(uint64_t frame)
{
    if (!IsEnabled() || g_Failed)
    {
        return;
    }
    try
    {
        if (!g_Window)
        {
            Initialize();
        }
        // エディターは最初の UI フレームで保存設定を読み込む。
        // その後にベンチマーク条件を再適用し、測定条件のずれを検出したら拒否する。
        World::SetVSyncEnabled(false);
        World::SetFixedFrameRateEnabled(false);
        PerformanceGovernor::GetOptions().Enabled = false;
        RenderProfiler::SetEnabled(true);
        RenderConfiguration::SetResolutionScale(g_Plan.Scale());
        auto& cycle = DayNightCycle::GetSettings();
        cycle.Running = false;
        cycle.PreviewInEditor = false;
        if (frame == 1)
        {
            if (ProjectManager::IsPlaying())
            {
                ProjectManager::Stop();
            }
            if (g_HasCameraOverride)
            {
                g_CameraOrigin = g_OverrideOrigin;
                g_CameraTarget = g_OverrideTarget;
            }
            else
            {
                g_CameraOrigin =
                    ComponentManager::GetComponentUnchecked<TransformComponent>(Camera::GetCameraEntity()).Position;
                g_CameraTarget =
                    ComponentManager::GetComponentUnchecked<CameraComponent>(Camera::GetCameraEntity()).Target;
            }
            RenderConfiguration::Resize(g_Plan.OutputWidth(), g_Plan.OutputHeight());
        }
        if (g_DebugMeshletColors)
        {
            VirtualGeometryTraversal::GetSettings().View = VirtualGeometryTraversal::DebugView::Cluster;
            VirtualGeometryTraversal::GetSettings().LevelColors = true;
            MeshShaderRenderer::GetSettings().Colors = true;
        }
        if (g_DebugVgStats)
        {
            VirtualGeometryTraversal::GetSettings().DebugReadback = true;
        }
        ApplyLightingWorkload(frame);
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(Camera::GetCameraEntity());
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(Camera::GetCameraEntity());
        transform.Position = g_CameraOrigin;
        if (!g_FixedCamera)
        {
            transform.Position.x += 2.0f * std::sin(static_cast<float>(frame) / 120.0f);
        }
        transform.IsDirty = true;
        camera.Target = g_CameraTarget;
        camera.AllowUserControl = false;
        camera.LockOnTarget = g_kINVALID_ENTITY;
        if (frame + 1 == g_Plan.Warmup)
        {
            std::ofstream settings(g_Directory / "settings.cfg", std::ios::binary);
            settings << ImGuiManager::SerializeProjectSettings();
            g_SettingsCaptured = static_cast<bool>(settings);
        }
    }
    catch (const std::exception& error)
    {
        g_Failed = true;
        WriteGraphicsLog("Render benchmark: %s\n", error.what());
    }
}

void RenderBenchmark::AfterFrame()
{
    if (!IsEnabled() || g_Failed || !g_Window)
    {
        return;
    }
    Metadata metadata;
    const auto& lighting = MegaLights::GetStats();
    const auto requestedLighting = MegaLights::GetRequestedMode();
    metadata.DirectLighting = static_cast<int>(lighting.ActiveMode);
    if (lighting.RtxdiActive)
    {
        metadata.DirectLighting = static_cast<int>(MegaLights::Mode::Rtxdi);
    }
    metadata.LocalLights = lighting.SubmittedLights;
    metadata.RtxdiHistory = lighting.RtxdiHistoryValid;
    metadata.RtxdiBufferMB = lighting.RtxdiBufferMB;
    metadata.GiResampling = RenderQuality::GetGiResamplingMode();
    metadata.GiActive = Raytracing::IsGiActive();
    metadata.LightSamples = lighting.SamplesPerPixel;
    metadata.LightSampleScale = lighting.SampleScale;
    metadata.GeometryStreaming = VirtualGeometryStreaming::GetStatistics();
    metadata.ClusteredBlas = Raytracing::GetBlasStatistics().ClusteredBottomLevels;
    const auto serial = RenderProfiler::GetFrameSerial();
    if (serial >= g_FirstSerial + g_Plan.Warmup &&
        MegaLights::GetSettings().Enabled &&
        ((requestedLighting == MegaLights::Mode::Rtxdi && !lighting.RtxdiActive) ||
         (requestedLighting == MegaLights::Mode::Stochastic && lighting.ActiveMode != MegaLights::Mode::Stochastic)))
    {
        g_Failed = true;
        WriteGraphicsLog("Render benchmark: requested direct lighting unavailable: %s\n",
                         lighting.FallbackReason ? lighting.FallbackReason : "path did not execute");
        return;
    }
    metadata.SceneSignature = SceneSignature();
    metadata.InputWidth = GraphicsDevice::GetSceneWidth();
    metadata.InputHeight = GraphicsDevice::GetSceneHeight();
    metadata.OutputWidth = GraphicsDevice::GetWidth();
    metadata.OutputHeight = GraphicsDevice::GetHeight();
    if (serial >= g_FirstSerial + g_Plan.Warmup &&
        (metadata.InputWidth != g_Plan.InputWidth() || metadata.InputHeight != g_Plan.InputHeight() ||
         metadata.OutputWidth != g_Plan.OutputWidth() || metadata.OutputHeight != g_Plan.OutputHeight()))
    {
        g_Failed = true;
        WriteGraphicsLog("Render benchmark: resolution drift, input=%ux%u output=%ux%u\n", metadata.InputWidth,
                         metadata.InputHeight, metadata.OutputWidth, metadata.OutputHeight);
        return;
    }
    const uint64_t firstCapture = g_FirstSerial + g_Plan.FirstCapture();
    if (g_Adapter && serial <= firstCapture)
    {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        metadata.MemoryValid = SUCCEEDED(g_Adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info));
        if (metadata.MemoryValid)
        {
            metadata.LocalUsage = info.CurrentUsage;
            g_PeakLocalUsage = (std::max)(g_PeakLocalUsage, metadata.LocalUsage);
            metadata.LocalBudget = info.Budget;
        }
    }
    g_Metadata[serial] = metadata;
    if (RenderProfiler::HasLatest())
    {
        Record(RenderProfiler::GetLatest());
    }
    // The first readback follows the last timed frame. Window::Record rejects every later serial.
    if (serial >= firstCapture && serial < g_FirstSerial + g_Plan.TotalFrames())
    {
        const auto index = serial - firstCapture;
        const auto capture = g_Directory / (index == 0 ? "final.png" : "capture-" + std::to_string(index) + ".png");
        if (index != g_SavedCaptures || !RenderCapture::SaveScenePng(capture.c_str()))
        {
            g_Failed = true;
            WriteGraphicsLog("Render benchmark: scene capture failed at serial %llu\n", serial);
            return;
        }
        if (g_Plan.Captures > 1)
        {
            uint64_t targetHash = 14695981039346656037ull;
            const auto& target = ComponentManager::GetComponentUnchecked<CameraComponent>(Camera::GetCameraEntity()).Target;
            Hash(targetHash, &target, sizeof(target));
            g_Captures << serial - g_FirstSerial << ',' << metadata.SceneSignature << ',' << targetHash << '\n';
        }
        ++g_SavedCaptures;
    }
}

bool RenderBenchmark::Finish()
{
    if (!IsEnabled())
    {
        return true;
    }
    if (!g_Window || !GraphicsDevice::WaitForGpuIdle())
    {
        return false;
    }
    RenderProfiler::DrainCompletedFrames(Record);
    const auto summary = RenderMeasurement::Summarize(g_Window->Samples());
    if (g_Captures.is_open())
    {
        g_Captures.close();
        g_Failed |= !g_Captures.good();
    }
    const bool complete = !g_Failed && g_SettingsCaptured && g_Window->Complete() &&
                          g_SavedCaptures == g_Plan.Captures && summary.FrameSamples == g_Plan.Samples &&
                          summary.CpuSamples == g_Plan.Samples && summary.GpuSamples == g_Plan.Samples;
    std::ofstream output(g_Directory / "summary.json");
    output << std::setprecision(17) << "{\"complete\":" << (complete ? "true" : "false")
           << ",\"frames\":" << summary.FrameSamples << ",\"gpuSamples\":" << summary.GpuSamples << ",\"frameMeanMs\":";
    Nullable(output, summary.FrameMeanMs);
    output << ",\"cpuFrameMeanMs\":";
    Nullable(output, summary.CpuMeanMs);
    output << ",\"gpuMeanMs\":";
    Nullable(output, summary.GpuMeanMs);
    output << ",\"lowOnePercentFps\":";
    Nullable(output, summary.LowOnePercentFps);
    output << ",\"fixedCamera\":" << (g_FixedCamera ? "true" : "false") << ",\"peakLocalUsageBytes\":";
    if (g_PeakLocalUsage > 0)
    {
        output << g_PeakLocalUsage;
    }
    else
    {
        output << "null";
    }
    output << "}\n";
    g_Frames.close();
    g_Passes.close();
    g_ApiCalls.close();
    g_Streaming.close();
    output.close();
    const bool written = g_Frames.good() && g_Passes.good() && g_ApiCalls.good() && g_Streaming.good() && output.good();
    if (g_DebugVgStats)
    {
        const auto& counters = VirtualGeometryTraversal::DebugCounters();
        const auto& temporal = VirtualGeometryTraversal::GetTemporalStatistics();
        std::ofstream vgStats(g_Directory / "vg_stats.txt");
        vgStats << "visibleClusters=" << counters[1]
                << " succeededObjects=" << counters[4]
                << " culledClusters=" << counters[5]
                << " visibleTriangles=" << counters[6]
                << " level0Clusters=" << counters[8]
                << " firstVisible=" << temporal.FirstVisible
                << " candidates=" << temporal.Candidates
                << " secondVisible=" << temporal.SecondVisible << '\n';
    }
    WriteGraphicsLog("Render benchmark: complete=%u frames=%zu GPU=%zu path=%s\n", complete && written,
                     summary.FrameSamples, summary.GpuSamples, g_Directory.string().c_str());
    return complete && written;
}

bool RenderBenchmark::ShouldStop(uint64_t completedFrames)
{
    return IsEnabled() && (g_Failed || completedFrames >= g_Plan.TotalFrames());
}

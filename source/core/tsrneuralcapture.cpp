#include "pch.h"
#include "tsrneuralcapture.h"
#include "world.h"
#include "camera.h"
#include "daynightcycle.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "performancegovernor.h"
#include "rendertargets.h"
#include "rendercapture.h"
#include "graphicsdevice.h"
#include "graphicslog.h"
#include "imguimanager.h"
#include "temporalupscaler.h"
#include "texturemipbias.h"
#include "materialmanager.h"
#include "renderprofiler.h"
#include <fstream>
#include <iomanip>

using namespace std;

// 各視点で次の 2 段階を行う。
//   1. 参照：解像度 100%、ジッター 64 位相。TSR の入力（PostProcess）を平均し、64 spp の参照画像を作る。
//   2. 評価：各解像度スケールで TSR とニューラル補助を収束させ、補助の入力レコードと出力の誤差を記録する。
// カメラは静止させる。動きのある画素（motion 特徴量）はこのデータに含まれない。
// DX12_TSR_CAPTURE_LIVE=1 では検証モードを使わずに起動し、エディターが復元した表示中のカメラをそのまま使う。
// 視点 0 は表示中の構図そのもので、残りは注視点の周りに小さく回した構図。
namespace
{
    constexpr UINT OutputWidth = 1280, OutputHeight = 720;
    constexpr UINT ViewCount = 3;
    constexpr float SceneViewYawDegrees[ViewCount] = {0.f, -20.f, 20.f};
    constexpr float LiveViewYawDegrees[ViewCount] = {0.f, -8.f, 8.f};
    // 0.25 はプロジェクト設定（project_environment.release.cfg）で実際に使っている解像度スケール。
    constexpr float CaseScales[] = {.25f, .5f};
    constexpr UINT CaseCount = UINT(size(CaseScales));
    constexpr UINT ReferencePhases = 64;
    constexpr UINT ReferenceWarmup = 24, ReferenceFrames = 2 * ReferencePhases;
    constexpr UINT CaseWarmup = 96, CaseFrames = 4;
    constexpr UINT ReferenceSegmentFrames = ReferenceWarmup + ReferenceFrames;
    constexpr UINT CaseSegmentFrames = CaseWarmup + CaseFrames;
    constexpr UINT ViewFrames = ReferenceSegmentFrames + CaseCount * CaseSegmentFrames;
    // シーンの読み込みや復元が落ち着くまで待つフレーム数。
    constexpr UINT StartFrames = 60;
    constexpr UINT TotalFrames = StartFrames + ViewCount * ViewFrames;
    // 学習用に残すレコードの割合（1/RecordStride）。全画素の誤差は間引かずに測る。
    constexpr UINT RecordStride = 8;
    constexpr UINT RecordFloats = 26;

    struct Segment
    {
        UINT View = 0;
        bool Reference = false;
        UINT Case = 0;
        UINT Local = 0;
        UINT Warmup = 0;
    };

    struct CaseError
    {
        double AllSquared = 0, AssistSquared = 0;
        uint64_t AllPixels = 0, AssistPixels = 0, Records = 0;
        UINT Frames = 0;
        // ちらつき：静止カメラで連続するフレームの出力差（Reinhard 後の輝度）。履歴に頼らない安定性の指標。
        double FlickerSquared = 0;
        uint64_t FlickerPixels = 0;
    };

    UINT failures = 0;
    uint64_t lastFrame = 0;
    filesystem::path directory, scenePath;
    double displayDetailGpuMs = 0, displayDetailIdsGpuMs = 0;
    uint32_t displayDetailSamples = 0;
    bool liveCamera = false;
    ofstream records;
    XMFLOAT3 basePosition{}, baseTarget{};
    vector<double> referenceSum;
    UINT referenceCount = 0;
    vector<float> reference;
    // 評価中の直前フレームの出力（Reinhard 後の輝度）。ケースの最初の評価フレームでは比較しない。
    vector<float> previousOutput;
    // 画素ごとのちらつきの最大値（評価ケースごと）。ケースの終わりに PGM で書き出し、発生箇所を確認する。
    vector<float> flickerPeak;
    array<array<CaseError, CaseCount>, ViewCount> errors{};

    void Check(bool valid, const char* message)
    {
        if (!valid)
        {
            ++failures;
        }
        WriteGraphicsLog("TSR neural capture: %s %s\n", valid ? "PASS" : "FAIL", message);
    }

    Segment Locate(uint64_t frame)
    {
        frame -= StartFrames;
        Segment segment;
        segment.View = UINT(frame / ViewFrames);
        UINT local = UINT(frame % ViewFrames);
        if (local < ReferenceSegmentFrames)
        {
            segment.Reference = true;
            segment.Local = local;
            segment.Warmup = ReferenceWarmup;
            return segment;
        }
        local -= ReferenceSegmentFrames;
        segment.Case = local / CaseSegmentFrames;
        segment.Local = local % CaseSegmentFrames;
        segment.Warmup = CaseWarmup;
        return segment;
    }

    // RGBA16F と RGBA8 の読み戻しを線形の float3 として返す（どちらも TSR と同じ色空間の値）。
    bool ReadPixel(const RenderCapture::TextureData& image, UINT x, UINT y, float rgb[3])
    {
        const auto* row = image.Bytes.data() + size_t(y) * image.RowPitch;
        if (image.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
        {
            const auto* pixel = reinterpret_cast<const uint16_t*>(row) + size_t(x) * 4;
            for (UINT c = 0; c < 3; ++c)
            {
                rgb[c] = RenderCapture::HalfToFloat(pixel[c]);
            }
            return true;
        }
        if (image.Format == DXGI_FORMAT_R8G8B8A8_UNORM)
        {
            const auto* pixel = row + size_t(x) * 4;
            for (UINT c = 0; c < 3; ++c)
            {
                rgb[c] = pixel[c] / 255.f;
            }
            return true;
        }
        return false;
    }

    float Luma(const float rgb[3])
    {
        return .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    }

    // 誤差は表示に近い空間（Reinhard 後）で測る。高輝度の画素が平均を支配しないようにする。
    float Display(float value)
    {
        value = (std::max)(value, 0.f);
        return value / (1.f + value);
    }

    void Initialize()
    {
        char output[1024]{}, scene[1024]{};
        GetEnvironmentVariableA("DX12_TSR_CAPTURE_OUTPUT", output, sizeof(output));
        GetEnvironmentVariableA("DX12_TSR_CAPTURE_SCENE", scene, sizeof(scene));
        directory = output[0] ? filesystem::path(output) : filesystem::path("build/tsr-neural/manual");
        filesystem::create_directories(directory);
        records.open(directory / "records.bin", ios::binary);
        Check(bool(records), "open record output");
        char live[8]{};
        liveCamera = GetEnvironmentVariableA("DX12_TSR_CAPTURE_LIVE", live, sizeof(live)) && atoi(live) != 0;
        scenePath = liveCamera ? filesystem::path() : filesystem::path(scene);
        RenderConfiguration::Resize(OutputWidth, OutputHeight);
        TemporalUpscaler::SetNeuralAssistEnabled(true);
        TemporalUpscaler::SetNeuralCaptureEnabled(true);
        TemporalUpscaler::Sharpness() = 0;
        // DX12_TEXTURE_GRAZING=0 で浅い角度の安定化を切り、同じ視点で比較する。
        char grazing[8]{};
        if (GetEnvironmentVariableA("DX12_TEXTURE_GRAZING", grazing, sizeof(grazing)))
        {
            TextureMipBias::GetSettings().GrazingStabilization = atoi(grazing) != 0;
        }
        // DX12_DISPLAY_MATERIAL_DETAIL=0 で表示解像度のマテリアル再評価を切り、同じ視点で比較する。
        char displayDetail[8]{};
        if (GetEnvironmentVariableA("DX12_DISPLAY_MATERIAL_DETAIL", displayDetail, sizeof(displayDetail)))
        {
            TemporalUpscaler::DisplayMaterialDetail() = atoi(displayDetail) != 0;
        }
        // DX12_TSR_CAPTURE_FREEZE_TIME=1 でマテリアルグラフの時刻を止め、アニメーションを除いたちらつきを測る。
        char freezeTime[8]{};
        if (GetEnvironmentVariableA("DX12_TSR_CAPTURE_FREEZE_TIME", freezeTime, sizeof(freezeTime)) &&
            atoi(freezeTime) != 0)
        {
            MaterialManager::SetGraphTimeOverride(10.0f);
        }
        // DX12_TEXTURE_MIP_BIAS=0 でテクスチャの負のバイアス自体を切る（ちらつきの原因の切り分け用）。
        char mipBias[8]{};
        if (GetEnvironmentVariableA("DX12_TEXTURE_MIP_BIAS", mipBias, sizeof(mipBias)))
        {
            TextureMipBias::GetSettings().Enabled = atoi(mipBias) != 0;
        }
    }

    // シーンの読み込み後に、基準にするカメラの位置と注視点を記録する。
    // 描画に使うアクティブなカメラはエディターのカメラなので、シーンに保存されたカメラがあればその視点を使う。
    void CaptureBaseCamera()
    {
        const EntityID active = Camera::GetCameraEntity();
        Check(ComponentManager::HasComponent<CameraComponent>(active), "scene has an active camera");
        EntityID viewpoint = active;
        size_t entities = 0;
        for (EntityID entity : World::GetView<TransformComponent>())
        {
            ++entities;
            if (!liveCamera && viewpoint == active && entity != active &&
                ComponentManager::HasComponent<CameraComponent>(entity))
            {
                viewpoint = entity;
            }
        }
        basePosition = ComponentManager::GetComponentUnchecked<TransformComponent>(viewpoint).Position;
        baseTarget = ComponentManager::GetComponentUnchecked<CameraComponent>(viewpoint).Target;
        WriteGraphicsLog("TSR neural capture: %zu entities, camera (%.3f, %.3f, %.3f) -> (%.3f, %.3f, %.3f)\n",
                         entities, basePosition.x, basePosition.y, basePosition.z, baseTarget.x, baseTarget.y,
                         baseTarget.z);
        Check(entities > 1, "capture scene has content");
    }

    void PlaceCamera(UINT view)
    {
        const EntityID entity = Camera::GetCameraEntity();
        auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        auto& camera = ComponentManager::GetComponentUnchecked<CameraComponent>(entity);
        // 注視点を中心に Y 軸回りで回す。
        const float yaw = XMConvertToRadians(liveCamera ? LiveViewYawDegrees[view] : SceneViewYawDegrees[view]);
        const float dx = basePosition.x - baseTarget.x, dz = basePosition.z - baseTarget.z;
        transform.Position = {baseTarget.x + dx * cosf(yaw) - dz * sinf(yaw), basePosition.y,
                              baseTarget.z + dx * sinf(yaw) + dz * cosf(yaw)};
        transform.IsDirty = true;
        camera.Target = baseTarget;
        camera.AllowUserControl = false;
        camera.LockOnTarget = g_kINVALID_ENTITY;
        RendererState::m_TaaFrameIndex = 0;
        Camera::NotifyCut();
    }

    void AccumulateReference()
    {
        RenderCapture::TextureData input;
        if (!RenderCapture::ReadTexture(RenderTargets::GetPostProcessResource(), input) ||
            input.Width < OutputWidth || input.Height < OutputHeight)
        {
            Check(false, "read native-resolution TSR input");
            return;
        }
        if (referenceSum.empty())
        {
            referenceSum.assign(size_t(OutputWidth) * OutputHeight * 3, 0.);
        }
        for (UINT y = 0; y < OutputHeight; ++y)
        {
            for (UINT x = 0; x < OutputWidth; ++x)
            {
                float rgb[3];
                if (!ReadPixel(input, x, y, rgb))
                {
                    Check(false, "supported TSR input format");
                    return;
                }
                for (UINT c = 0; c < 3; ++c)
                {
                    referenceSum[(size_t(y) * OutputWidth + x) * 3 + c] += rgb[c];
                }
            }
        }
        ++referenceCount;
    }

    void FinishReference(UINT view)
    {
        Check(referenceCount == ReferenceFrames, "complete reference accumulation");
        reference.resize(referenceSum.size());
        for (size_t i = 0; i < referenceSum.size(); ++i)
        {
            reference[i] = float(referenceSum[i] / (std::max)(referenceCount, 1u));
        }
        referenceSum.clear();
        referenceCount = 0;
        RenderCapture::SaveTexturePng(RenderTargets::GetPostProcessResource(),
                                      (directory / ("view" + to_string(view) + "_input.png")).c_str());
    }

    void MeasureCase(const Segment& segment)
    {
        RenderCapture::TextureData output;
        vector<uint8_t> capture;
        if (!RenderCapture::ReadTexture(RenderTargets::GetEditorSceneResource(), output) ||
            output.Width < OutputWidth || output.Height < OutputHeight ||
            TemporalUpscaler::GetNeuralCaptureBytes() !=
                uint64_t(OutputWidth) * OutputHeight * TemporalUpscaler::kNeuralCaptureStride * sizeof(XMFLOAT4) ||
            !RenderCapture::ReadBuffer(TemporalUpscaler::GetNeuralCaptureBuffer(), D3D12_RESOURCE_STATE_COMMON,
                                       TemporalUpscaler::GetNeuralCaptureBytes(), capture))
        {
            Check(false, "read TSR output and neural capture");
            return;
        }
        auto& error = errors[segment.View][segment.Case];
        const auto* data = reinterpret_cast<const float*>(capture.data());
        const bool hasPrevious = segment.Local > segment.Warmup && !previousOutput.empty();
        previousOutput.resize(size_t(OutputWidth) * OutputHeight);
        if (segment.Local == segment.Warmup)
        {
            flickerPeak.assign(size_t(OutputWidth) * OutputHeight, 0.f);
        }
        for (UINT y = 0; y < OutputHeight; ++y)
        {
            for (UINT x = 0; x < OutputWidth; ++x)
            {
                const size_t pixel = size_t(y) * OutputWidth + x;
                const float* expected = &reference[pixel * 3];
                float actual[3];
                if (!ReadPixel(output, x, y, actual))
                {
                    Check(false, "supported TSR output format");
                    return;
                }
                const float displayed = Display(Luma(actual));
                const double difference = displayed - Display(Luma(expected));
                if (hasPrevious)
                {
                    const double flicker = displayed - previousOutput[pixel];
                    error.FlickerSquared += flicker * flicker;
                    ++error.FlickerPixels;
                    flickerPeak[pixel] = (std::max)(flickerPeak[pixel], float(abs(flicker)));
                }
                previousOutput[pixel] = displayed;
                const float* record = data + pixel * TemporalUpscaler::kNeuralCaptureStride * 4;
                const bool assisted = record[15] > .5f;
                error.AllSquared += difference * difference;
                ++error.AllPixels;
                if (!assisted)
                {
                    continue;
                }
                error.AssistSquared += difference * difference;
                ++error.AssistPixels;
                // 画素位置とフレームから決まる間引き。実行ごとに同じ画素を残す。
                if ((pixel * 2654435761ull + segment.Local) % RecordStride != 0)
                {
                    continue;
                }
                // 形式：case, view, scale, x, y, features[4], motion, confidence, sampleConfidence, weight,
                //       temporalSample[3], historyLimit, current[3], clippedHistory[3], reference[3]（float32 × 26）
                const float header[5] = {float(segment.Case), float(segment.View), CaseScales[segment.Case], float(x),
                                         float(y)};
                records.write(reinterpret_cast<const char*>(header), sizeof(header));
                records.write(reinterpret_cast<const char*>(record), 8 * sizeof(float));      // r0, r1
                records.write(reinterpret_cast<const char*>(record + 8), 4 * sizeof(float));  // r2
                records.write(reinterpret_cast<const char*>(record + 12), 3 * sizeof(float)); // r3.rgb
                records.write(reinterpret_cast<const char*>(record + 16), 3 * sizeof(float)); // r4.rgb
                records.write(reinterpret_cast<const char*>(expected), 3 * sizeof(float));
                ++error.Records;
            }
        }
        ++error.Frames;
        if (segment.Local + 1 == CaseSegmentFrames && flickerPeak.size() == size_t(OutputWidth) * OutputHeight)
        {
            // 8 ビットの PGM。表示輝度の差 0.05 を白にする。
            ofstream map(directory / ("view" + to_string(segment.View) + "_case" + to_string(segment.Case) +
                                      "_flicker.pgm"),
                         ios::binary);
            map << "P5\n" << OutputWidth << ' ' << OutputHeight << "\n255\n";
            for (float value : flickerPeak)
            {
                map.put(char(uint8_t((std::min)(value / .05f, 1.f) * 255.f + .5f)));
            }
        }
        if (segment.Local + 1 == CaseSegmentFrames)
        {
            RenderCapture::SaveTexturePng(RenderTargets::GetEditorSceneResource(),
                                          (directory / ("view" + to_string(segment.View) + "_case" +
                                                        to_string(segment.Case) + ".png"))
                                              .c_str());
        }
    }
    static_assert(RecordFloats == 5 + 8 + 4 + 3 + 3 + 3);
}

bool TsrNeuralCapture::OpenScene(const filesystem::path& path)
{
    return ImGuiManager::LoadScene(path);
}

bool TsrNeuralCapture::Enabled()
{
    char mode[16]{};
    return GetEnvironmentVariableA("DX12_GI_TEST", mode, sizeof(mode)) && atoi(mode) == 6;
}

void TsrNeuralCapture::BeforeFrame(uint64_t frame)
{
    lastFrame = frame;
    if (frame == 0)
    {
        Initialize();
        if (!scenePath.empty())
        {
            Check(filesystem::exists(scenePath) && OpenScene(scenePath), "load capture scene");
        }
    }
    if (frame < StartFrames || frame >= TotalFrames)
    {
        return;
    }
    if (frame == StartFrames)
    {
        CaptureBaseCamera();
    }
    const Segment segment = Locate(frame);
    PerformanceGovernor::GetOptions().Enabled = false;
    World::SetVSyncEnabled(false);
    World::SetFixedFrameRateEnabled(false);
    DayNightCycle::GetSettings().Running = false;
    RendererSettings::SetUpscaleQuality(UpscaleQuality::Custom);
    RendererSettings::SetUpscaleMode(UpscaleMode::Tsr);
    TemporalUpscaler::SetInputTaaEnabled(false);
    // DX12_TSR_CAPTURE_CASE_SCALE=1 で評価のケースもネイティブ解像度で描く（同じフレーム・同じ時刻の正解画像を作る）。
    static const float caseScaleOverride = [] {
        char value[16]{};
        return GetEnvironmentVariableA("DX12_TSR_CAPTURE_CASE_SCALE", value, sizeof(value)) ? float(atof(value)) : 0.0f;
    }();
    const float caseScale = caseScaleOverride > 0.0f ? caseScaleOverride : CaseScales[segment.Case];
    RenderConfiguration::SetResolutionScale(segment.Reference ? 1.f : caseScale);
    // DX12_TSR_CAPTURE_CASE_PHASES=1 で評価中のジッターを止め、ジッター以外（確率的な照明など）のちらつきを測る。
    static const UINT casePhases = [] {
        char value[8]{};
        return GetEnvironmentVariableA("DX12_TSR_CAPTURE_CASE_PHASES", value, sizeof(value)) ? UINT((std::max)(0, atoi(value))) : 0u;
    }();
    TemporalUpscaler::SetJitterPhaseCountOverride(segment.Reference ? ReferencePhases : casePhases);
    // DX12_TSR_CAPTURE_TIME_STEP=秒 で、グラフの時刻をフレーム番号から決める（実行ごとに同じアニメーションで比べる）。
    static const float timeStep = [] {
        char value[16]{};
        return GetEnvironmentVariableA("DX12_TSR_CAPTURE_TIME_STEP", value, sizeof(value)) ? float(atof(value)) : 0.0f;
    }();
    if (timeStep > 0.0f)
    {
        MaterialManager::SetGraphTimeOverride(10.0f + float(frame) * timeStep);
    }
    if (segment.Local == 0)
    {
        PlaceCamera(segment.View);
    }
}

void TsrNeuralCapture::AfterFrame(uint64_t frame)
{
    if (frame < StartFrames || frame >= TotalFrames)
    {
        return;
    }
    const Segment segment = Locate(frame);
    if (segment.Local < segment.Warmup)
    {
        return;
    }
    if (segment.Reference)
    {
        AccumulateReference();
        if (segment.Local + 1 == ReferenceSegmentFrames)
        {
            FinishReference(segment.View);
        }
        return;
    }
    // 表示解像度のマテリアル再評価の GPU 時間（評価フレームの平均。入れ子の区間はそれぞれの合計）
    for (const auto& pass : RenderProfiler::GetLatest().Passes)
    {
        if (segment.Local == segment.Warmup && pass.GpuMs > 0.15) // TEMP-PASSLOG
        {
            WriteGraphicsLog("PASS view=%u case=%u %s gpu=%.3f\n", segment.View, segment.Case, pass.Name.c_str(), pass.GpuMs);
        }
        if (pass.Name == "Display Material Detail")
        {
            displayDetailGpuMs += pass.GpuMs;
            ++displayDetailSamples;
        }
        else if (pass.Name == "Display Detail Triangle IDs")
        {
            displayDetailIdsGpuMs += pass.GpuMs;
        }
    }
    if (reference.empty())
    {
        Check(false, "reference available before evaluation");
        return;
    }
    MeasureCase(segment);
}

bool TsrNeuralCapture::Finish()
{
    TemporalUpscaler::SetJitterPhaseCountOverride(0);
    TemporalUpscaler::SetNeuralCaptureEnabled(false);
    records.close();
    Check(lastFrame + 1 >= TotalFrames, "complete capture sequence");
    WriteGraphicsLog("Display material detail timing: frames=%u total=%.4fms triangle_ids=%.4fms\n",
                     displayDetailSamples, displayDetailSamples ? displayDetailGpuMs / displayDetailSamples : 0.0,
                     displayDetailSamples ? displayDetailIdsGpuMs / displayDetailSamples : 0.0);
    ofstream summary(directory / "summary.csv");
    summary << "view,scale,frames,pixels,assist_pixels,records,rmse_all,rmse_assist,flicker_rms\n" << setprecision(10);
    double allSquared = 0, assistSquared = 0, flickerSquared = 0;
    uint64_t allPixels = 0, assistPixels = 0, flickerPixels = 0;
    for (UINT view = 0; view < ViewCount; ++view)
    {
        for (UINT c = 0; c < CaseCount; ++c)
        {
            const auto& error = errors[view][c];
            Check(error.Frames == CaseFrames, "complete evaluation window");
            summary << view << ',' << CaseScales[c] << ',' << error.Frames << ',' << error.AllPixels << ','
                    << error.AssistPixels << ',' << error.Records << ','
                    << sqrt(error.AllSquared / (std::max<uint64_t>)(error.AllPixels, 1)) << ','
                    << sqrt(error.AssistSquared / (std::max<uint64_t>)(error.AssistPixels, 1)) << ','
                    << sqrt(error.FlickerSquared / (std::max<uint64_t>)(error.FlickerPixels, 1)) << '\n';
            allSquared += error.AllSquared;
            flickerSquared += error.FlickerSquared;
            flickerPixels += error.FlickerPixels;
            assistSquared += error.AssistSquared;
            allPixels += error.AllPixels;
            assistPixels += error.AssistPixels;
        }
    }
    summary << "all,all,,"
            << allPixels << ',' << assistPixels << ",," << sqrt(allSquared / (std::max<uint64_t>)(allPixels, 1)) << ','
            << sqrt(assistSquared / (std::max<uint64_t>)(assistPixels, 1)) << ','
            << sqrt(flickerSquared / (std::max<uint64_t>)(flickerPixels, 1)) << '\n';
    failures += RenderCapture::ReportGraphicsErrors();
    WriteGraphicsLog("TSR neural capture: %s (%u failures)\n", failures ? "FAILED" : "PASSED", failures);
    return failures == 0;
}

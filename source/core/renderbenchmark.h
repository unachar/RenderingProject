#pragma once
#include <cstdint>

class RenderProfiler;

namespace RenderBenchmark
{
    struct CapturePlan
    {
        uint32_t Warmup = 120;
        uint32_t Samples = 600;
        uint32_t Captures = 1;
        bool FullHd = false;
        bool Native = false;
        bool Low250p = false;

        uint32_t OutputWidth() const { return FullHd ? 1920u : 1280u; }
        uint32_t OutputHeight() const { return FullHd ? 1080u : 720u; }
        uint32_t InputWidth() const { return Low250p ? 448u : (Native ? OutputWidth() : OutputWidth() * 3 / 10); }
        uint32_t InputHeight() const { return Low250p ? 252u : (Native ? OutputHeight() : OutputHeight() * 3 / 10); }
        float Scale() const { return static_cast<float>(InputWidth()) / OutputWidth(); }

        // final.png は測定最終フレームの描画完了後に取得。追加の読み戻しはすべて測定区間外。
        uint64_t FirstCapture() const { return static_cast<uint64_t>(Warmup) + Samples - 1; }
        uint64_t TotalFrames() const { return FirstCapture() + Captures; }
    };

    bool IsEnabled();
    void BeforeFrame(uint64_t frame);
    void AfterFrame();
    bool ShouldStop(uint64_t completedFrames);
    bool Finish();
} // 名前空間 RenderBenchmark の終わり。

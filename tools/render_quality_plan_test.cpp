// cl /std:c++20 /EHsc /utf-8 tools\render_quality_plan_test.cpp
#include "../source/core/renderbenchmark.h"
#include "../source/rendering/rendermeasurementwindow.h"
#include <cstdio>

int main()
{
    RenderBenchmark::CapturePlan plan;
    if (plan.OutputWidth() != 1280 || plan.OutputHeight() != 720 || plan.InputWidth() != 384 ||
        plan.InputHeight() != 216 || plan.FirstCapture() != 719 || plan.TotalFrames() != 720)
    {
        return 1;
    }
    plan.FullHd = true;
    if (plan.OutputWidth() != 1920 || plan.OutputHeight() != 1080 || plan.InputWidth() != 576 ||
        plan.InputHeight() != 324)
    {
        return 2;
    }
    plan.Native = true;
    if (plan.InputWidth() != 1920 || plan.InputHeight() != 1080)
    {
        return 3;
    }
    plan.Low250p = true; // Preserve the existing precedence and the absolute 448x252 fixture.
    for (bool fullHd : {false, true})
    {
        plan.FullHd = fullHd;
        if (plan.InputWidth() != 448 || plan.InputHeight() != 252 ||
            std::round(plan.OutputWidth() * plan.Scale()) != 448 ||
            std::round(plan.OutputHeight() * plan.Scale()) != 252)
        {
            return 4;
        }
    }

    plan.Warmup = 2;
    plan.Samples = 4;
    plan.Captures = 3;
    if (plan.FirstCapture() != 5 || plan.TotalFrames() != 8)
    {
        return 5;
    }
    RenderMeasurement::Window window(17, plan.Warmup, plan.Samples);
    for (uint64_t i = 0; i < plan.TotalFrames(); ++i)
    {
        const double ms = i > plan.FirstCapture() ? 999.0 : 1.0;
        window.Record({17 + i, ms, ms, ms, true});
    }
    const auto summary = RenderMeasurement::Summarize(window.Samples());
    if (!window.Complete() || summary.FrameSamples != 4 || summary.FrameMeanMs != 1.0 ||
        summary.CpuMeanMs != 1.0 || summary.GpuMeanMs != 1.0)
    {
        return 6;
    }
    std::puts("720p/1080p extents and capture timing isolation OK");
    return 0;
}

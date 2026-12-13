// Standalone: use Release x64 project includes with ecs.cpp, componentmanager.cpp, user32.lib,
// /O2 /Gy /Gw /link /OPT:REF /NODEFAULTLIB:DirectXTex.lib.
// Include world.cpp only here, not as another TU. Replace the Win32 clock and
// timer calls so the real scheduling loop can be checked without wall-time noise.
#include "pch.h"
#include "world.h"
#include "renderbenchmark.h"
#include "renderingvalidation.h"
#include "unaapi.h"

// No renderer or script startup is needed for the frame scheduler.
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }
bool RenderBenchmark::IsEnabled() { return false; }
bool RenderingValidation::IsEnabled() { return false; }

static long long nowMs = 1000;
// A 1 kHz clock makes the sub-millisecond spin tail zero; Sleep advances time.
#define QueryPerformanceFrequency(out) ((out)->QuadPart = 1000)
#define QueryPerformanceCounter(out) ((out)->QuadPart = nowMs)
#define CreateWaitableTimerExW(...) nullptr
#define Sleep(ms) (nowMs += (ms))
#include "../source/core/world.cpp"
#undef Sleep
#undef CreateWaitableTimerExW
#undef QueryPerformanceCounter
#undef QueryPerformanceFrequency

int main()
{
    int failures = 0;
    auto frame = [&](const char* label, int work, int expectedWait) {
        World::Update();
        nowMs += work;
        const auto start = nowMs;
        World::WaitForFrameLimit();
        if (nowMs - start != expectedWait)
        {
            std::fprintf(stderr, "%s: waited %lld ms, expected %d ms\n", label, nowMs - start, expectedWait);
            ++failures;
        }
    };

    World::SetTargetFrameRate(50);
    frame("over-budget first frame", 22, 0);
    frame("normal", 3, 17);
    frame("long GPU stall", 48, 0);
    frame("normal pacing resumes", 3, 17);
    frame("two periods exactly", 40, 0);
    frame("no catch-up burst", 3, 17);
    frame("small miss", 23, 0);
    frame("keep phase after small miss", 3, 14);

    World::SetTargetFrameRate(100);
    frame("raise cap", 2, 8);
    World::SetTargetFrameRate(50);
    frame("lower cap", 2, 18);
    World::SetFixedFrameRateEnabled(false);
    frame("disabled", 1, 0);
    World::SetFixedFrameRateEnabled(true);
    frame("re-enabled", 4, 16);
    frame("miss by multiple periods", 101, 0);
    frame("recover", 5, 15);
    World::SetVSyncEnabled(true);
    frame("vsync consumed full budget", 20, 0);
    frame("vsync below target period", 12, 8);
    std::printf("frame limiter: %d failures\n", failures);
    return failures ? 1 : 0;
}

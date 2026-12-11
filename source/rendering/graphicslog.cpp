#include "pch.h"
#include "graphicslog.h"
#include <mutex>
#include <atomic>
#include <chrono>
#include <cstdlib>

bool IsStartupTimingEnabled()
{
    static const bool enabled = [] {
        char value[8]{};
        return GetEnvironmentVariableA("DX12_STARTUP_TIMING", value, sizeof(value)) > 0 && atoi(value) != 0;
    }();
    return enabled;
}

namespace
{
    const char* g_GraphicsLogPath = "Data/Logs/init_log.txt";
}

void SetGraphicsLogFile(const char* path)
{
    g_GraphicsLogPath = path;
}

void WriteGraphicsLog(const char* format, ...)
{
    // シェーダーの先行コンパイルや非同期のパイプライン作成など、複数のスレッドから書かれる。
    // fopen_s は書き込み中のファイルを他から開けないので、ロックしないと行が抜け落ちる。
    static std::mutex logMutex;
    std::lock_guard lock(logMutex);
    // 起動ごとに上書きする。プロセス内の最初の書き込みだけ "w"、以降は同じ起動内の追記。
    static std::atomic<bool> firstWrite{true};
    const char* openMode = firstWrite.exchange(false) ? "w" : "a";
    FILE* fp = nullptr;
    fopen_s(&fp, g_GraphicsLogPath, openMode);
    if (!fp)
    {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    static const auto start = std::chrono::steady_clock::now();
    if (IsStartupTimingEnabled())
    {
        const double elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        fprintf(fp, "[startup %.3f ms] ", elapsed);
    }
    vfprintf(fp, format, arguments);
    va_end(arguments);
    fclose(fp);
}

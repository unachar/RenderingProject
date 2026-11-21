#include "pch.h"
#include "graphicslog.h"
#include <atomic>
#include <chrono>
#include <cstdlib>

void WriteGraphicsLog(const char* format, ...)
{
    // 起動ごとに上書きする。プロセス内の最初の書き込みだけ "w"、以降は同じ起動内の追記。
    static std::atomic<bool> firstWrite{true};
    const char* openMode = firstWrite.exchange(false) ? "w" : "a";
    FILE* fp = nullptr;
    fopen_s(&fp, "Data/Logs/init_log.txt", openMode);
    if (!fp)
    {
        return;
    }
    va_list arguments;
    va_start(arguments, format);
    static const auto start = std::chrono::steady_clock::now();
    static const bool startupTiming = [] {
        char value[8]{};
        return GetEnvironmentVariableA("DX12_STARTUP_TIMING", value, sizeof(value)) > 0 && atoi(value) != 0;
    }();
    if (startupTiming)
    {
        const double elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        fprintf(fp, "[startup %.3f ms] ", elapsed);
    }
    vfprintf(fp, format, arguments);
    va_end(arguments);
    fclose(fp);
}

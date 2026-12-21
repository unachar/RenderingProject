#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace RenderMeasurement
{
    inline constexpr uint32_t NoParent = UINT32_MAX;

    inline bool IsGpuTimingComplete(uint32_t events, uint32_t resolvedEvents, uint32_t droppedEvents)
    {
        return events != 0 && resolvedEvents == events && droppedEvents == 0;
    }

    inline uint32_t TraceStorageWidth(uint32_t width, bool checkerboard)
    {
        return checkerboard ? width / 2 + width % 2 : width;
    }

    // RayReflectionsCS.hlsl の BLACK チェッカーボード配置に合わせる。
    // 奇数幅の画像の最終列は範囲外に対応する可能性があるため、除外する。
    inline uint32_t TracePixelX(uint32_t storageX, uint32_t y, uint32_t sequence, bool checkerboard)
    {
        return checkerboard ? storageX * 2 + ((y ^ sequence) & 1u) : storageX;
    }

    struct Sample
    {
        uint64_t Serial = 0;
        double FrameMs = 0.0;
        double CpuMs = 0.0;
        double GpuMs = 0.0;
        bool GpuValid = false;
    };

    struct Summary
    {
        size_t FrameSamples = 0;
        size_t CpuSamples = 0;
        size_t GpuSamples = 0;
        size_t DuplicateSamples = 0;
        std::optional<double> FrameMeanMs;
        std::optional<double> CpuMeanMs;
        std::optional<double> GpuMeanMs;
        std::optional<double> LowOnePercentFps;
    };

    inline Summary Summarize(const std::vector<Sample>& samples)
    {
        Summary result;
        std::unordered_set<uint64_t> serials;
        std::vector<double> frameTimes;
        long double frameTotal = 0.0;
        long double cpuTotal = 0.0;
        long double gpuTotal = 0.0;
        for (const Sample& sample : samples)
        {
            if (!serials.insert(sample.Serial).second)
            {
                ++result.DuplicateSamples;
                continue;
            }
            if (std::isfinite(sample.FrameMs) && sample.FrameMs > 0.0)
            {
                frameTimes.push_back(sample.FrameMs);
                frameTotal += sample.FrameMs;
            }
            if (std::isfinite(sample.CpuMs) && sample.CpuMs >= 0.0)
            {
                cpuTotal += sample.CpuMs;
                ++result.CpuSamples;
            }
            if (sample.GpuValid && std::isfinite(sample.GpuMs) && sample.GpuMs >= 0.0)
            {
                gpuTotal += sample.GpuMs;
                ++result.GpuSamples;
            }
        }
        result.FrameSamples = frameTimes.size();
        if (!frameTimes.empty())
        {
            result.FrameMeanMs = static_cast<double>(frameTotal / frameTimes.size());
            std::sort(frameTimes.begin(), frameTimes.end(), std::greater<double>());
            const size_t slowCount = frameTimes.size() / 100 + (frameTimes.size() % 100 != 0 ? 1 : 0);
            long double slowTotal = 0.0;
            for (size_t index = 0; index < slowCount; ++index)
            {
                slowTotal += frameTimes[index];
            }
            result.LowOnePercentFps = static_cast<double>(1000.0L * slowCount / slowTotal);
        }
        if (result.CpuSamples != 0)
        {
            result.CpuMeanMs = static_cast<double>(cpuTotal / result.CpuSamples);
        }
        if (result.GpuSamples != 0)
        {
            result.GpuMeanMs = static_cast<double>(gpuTotal / result.GpuSamples);
        }
        return result;
    }

    struct EventInterval
    {
        uint32_t Id = 0;
        uint32_t ParentId = NoParent;
        uint32_t QueueId = 0;
        uint64_t Begin = 0;
        uint64_t End = 0;
        bool Valid = false;
    };

    // 排他的な時間は同じキュー内だけで定義する。子の区間を統合してから差し引き、
    // 重なる兄弟や孫の時間を二重に計上しないようにする。
    inline double ExclusiveTicks(const EventInterval& parent, const std::vector<EventInterval>& events)
    {
        const double unavailable = std::numeric_limits<double>::quiet_NaN();
        if (!parent.Valid || parent.End < parent.Begin)
        {
            return unavailable;
        }

        std::vector<std::pair<uint64_t, uint64_t>> children;
        for (const EventInterval& event : events)
        {
            if (event.ParentId != parent.Id || event.QueueId != parent.QueueId)
            {
                continue;
            }
            if (!event.Valid || event.End < event.Begin)
            {
                return unavailable;
            }
            const uint64_t begin = (std::max)(parent.Begin, event.Begin);
            const uint64_t end = (std::min)(parent.End, event.End);
            if (end > begin)
            {
                children.emplace_back(begin, end);
            }
        }
        std::sort(children.begin(), children.end());
        uint64_t covered = 0;
        uint64_t rangeBegin = 0;
        uint64_t rangeEnd = 0;
        for (const auto& child : children)
        {
            if (child.first > rangeEnd)
            {
                covered += rangeEnd - rangeBegin;
                rangeBegin = child.first;
                rangeEnd = child.second;
            }
            else
            {
                rangeEnd = (std::max)(rangeEnd, child.second);
            }
        }
        covered += rangeEnd - rangeBegin;
        return static_cast<double>(parent.End - parent.Begin - covered);
    }

    struct ExclusiveIntervalScratch
    {
        uint64_t Covered = 0, RangeBegin = 0, RangeEnd = 0;
        bool InvalidChild = false, Unordered = false;
        double Ticks = 0.0;
    };

    // The profiler assigns dense event IDs in timestamp issue order. Accumulate
    // each immediate child's covered interval once, instead of scanning every
    // event again for each parent. Keep the general sorted union above for
    // non-dense traces or siblings whose clipped starts run backwards.
    inline void CollectExclusiveTicks(const std::vector<EventInterval>& events,
                                      std::vector<ExclusiveIntervalScratch>& scratch)
    {
        scratch.assign(events.size(), {});
        for (size_t i = 0; i < events.size(); ++i)
        {
            if (events[i].Id != i)
            {
                for (size_t j = 0; j < events.size(); ++j)
                    scratch[j].Ticks = ExclusiveTicks(events[j], events);
                return;
            }
        }
        for (const auto& child : events)
        {
            if (child.ParentId >= events.size())
                continue;
            const auto& parent = events[child.ParentId];
            if (child.QueueId != parent.QueueId)
                continue;
            auto& unionState = scratch[child.ParentId];
            if (!child.Valid || child.End < child.Begin)
            {
                unionState.InvalidChild = true;
                continue;
            }
            const uint64_t begin = (std::max)(child.Begin, parent.Begin);
            const uint64_t end = (std::min)(child.End, parent.End);
            if (end <= begin)
                continue;
            if (begin < unionState.RangeBegin)
                unionState.Unordered = true;
            if (begin > unionState.RangeEnd)
            {
                unionState.Covered += unionState.RangeEnd - unionState.RangeBegin;
                unionState.RangeBegin = begin;
                unionState.RangeEnd = end;
            }
            else
            {
                unionState.RangeEnd = (std::max)(unionState.RangeEnd, end);
            }
        }
        for (size_t i = 0; i < events.size(); ++i)
        {
            const auto& parent = events[i];
            auto& u = scratch[i];
            if (!parent.Valid || parent.End < parent.Begin || u.InvalidChild)
                u.Ticks = std::numeric_limits<double>::quiet_NaN();
            else if (u.Unordered)
                u.Ticks = ExclusiveTicks(parent, events);
            else
                u.Ticks = static_cast<double>((parent.End - parent.Begin) - u.Covered - (u.RangeEnd - u.RangeBegin));
        }
    }
} // 名前空間 RenderMeasurement

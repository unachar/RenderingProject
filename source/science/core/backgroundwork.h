#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace Science
{
    // 科学ソルバーの計算スレッドは、描画・エディターの主スレッドより優先度を下げて動かす。
    // 通常優先度のまま全コアを埋めると、OS が主スレッドを一時的に止め、フレーム時間が周期的に跳ねる。
    // std::async はスレッドプールのスレッドを再利用するため、抜けるときに元の優先度へ戻す。
    class ScopedBackgroundPriority
    {
    public:
        ScopedBackgroundPriority()
            : m_Thread(GetCurrentThread()), m_Previous(GetThreadPriority(m_Thread))
        {
            SetThreadPriority(m_Thread, THREAD_PRIORITY_BELOW_NORMAL);
        }

        ~ScopedBackgroundPriority()
        {
            if (m_Previous != THREAD_PRIORITY_ERROR_RETURN)
            {
                SetThreadPriority(m_Thread, m_Previous);
            }
        }

        ScopedBackgroundPriority(const ScopedBackgroundPriority&) = delete;
        ScopedBackgroundPriority& operator=(const ScopedBackgroundPriority&) = delete;

    private:
        HANDLE m_Thread;
        int m_Previous;
    };

    // 重い格子計算に使う並列数。主スレッド・描画の提出・OS のために、少なくとも 2 論理コア（4 分の 1）を空ける。
    inline int BackgroundParallelism()
    {
        const int hardware = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
        const int reserved = std::max(2, hardware / 4);
        return std::max(1, hardware - reserved);
    }

    // 低優先度の常駐スレッドで [0, count) を分担する並列ループ。
    // std::execution::par はスレッド数も優先度も指定できないため、ソルバーの格子計算はこちらを使う。
    // 呼び出したスレッドも分担に加わり、すべての項目が終わるまで戻らない。
    class BackgroundParallelFor
    {
    public:
        static BackgroundParallelFor& Get()
        {
            static BackgroundParallelFor pool;
            return pool;
        }

        void Run(int count, const std::function<void(int)>& body)
        {
            if (count <= 0)
            {
                return;
            }
            if (m_Workers.empty() || count == 1)
            {
                for (int index = 0; index < count; ++index)
                {
                    body(index);
                }
                return;
            }
            std::lock_guard runLock(m_RunMutex); // 同時に 1 つのループだけを配る
            {
                std::lock_guard lock(m_Mutex);
                m_Body = &body;
                m_Count = count;
                m_Next.store(0, std::memory_order_relaxed);
                m_Busy = static_cast<int>(m_Workers.size());
                ++m_Generation;
            }
            m_WorkReady.notify_all();
            RunItems();
            std::unique_lock lock(m_Mutex);
            m_WorkDone.wait(lock, [this] { return m_Busy == 0; });
            m_Body = nullptr;
        }

    private:
        BackgroundParallelFor()
        {
            // 呼び出し側のスレッドも 1 本分として数える
            const int workers = BackgroundParallelism() - 1;
            for (int index = 0; index < workers; ++index)
            {
                m_Workers.emplace_back([this] { WorkerLoop(); });
            }
        }

        ~BackgroundParallelFor()
        {
            {
                std::lock_guard lock(m_Mutex);
                m_Stop = true;
            }
            m_WorkReady.notify_all();
            for (std::thread& worker : m_Workers)
            {
                worker.join();
            }
        }

        void RunItems()
        {
            for (int index = m_Next.fetch_add(1, std::memory_order_relaxed); index < m_Count;
                 index = m_Next.fetch_add(1, std::memory_order_relaxed))
            {
                (*m_Body)(index);
            }
        }

        void WorkerLoop()
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            uint64_t seen = 0;
            for (;;)
            {
                {
                    std::unique_lock lock(m_Mutex);
                    m_WorkReady.wait(lock, [&] { return m_Stop || m_Generation != seen; });
                    if (m_Stop)
                    {
                        return;
                    }
                    seen = m_Generation;
                }
                RunItems();
                {
                    std::lock_guard lock(m_Mutex);
                    --m_Busy;
                }
                m_WorkDone.notify_one();
            }
        }

        std::vector<std::thread> m_Workers;
        std::mutex m_RunMutex;
        std::mutex m_Mutex;
        std::condition_variable m_WorkReady;
        std::condition_variable m_WorkDone;
        const std::function<void(int)>* m_Body = nullptr;
        int m_Count = 0;
        std::atomic<int> m_Next{0};
        int m_Busy = 0;
        uint64_t m_Generation = 0;
        bool m_Stop = false;
    };
}

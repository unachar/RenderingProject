#include "geoparallel.h"
#include <algorithm>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace GeoNodes
{
    namespace
    {
        struct ParallelJob
        {
            const std::function<void(size_t, size_t)>* Function = nullptr;
            size_t Count = 0, Grain = 1;
            std::atomic<size_t> Next{0};
            std::atomic<size_t> Done{0};
            std::mutex ErrorLock;
            std::exception_ptr Error;

            void Run()
            {
                for (;;)
                {
                    const size_t begin = Next.fetch_add(Grain);
                    if (begin >= Count)
                        return;
                    const size_t end = (std::min)(begin + Grain, Count);
                    try
                    {
                        (*Function)(begin, end);
                    }
                    catch (...)
                    {
                        const std::lock_guard<std::mutex> lock(ErrorLock);
                        if (!Error)
                            Error = std::current_exception();
                    }
                    Done.fetch_add(end - begin);
                }
            }
        };

        thread_local bool t_InsideJob = false;

        class ParallelPool
        {
          public:
            ParallelPool()
            {
                // 描画・ゲームのスレッドを圧迫しないよう、論理コアの 1 つは空ける
                const unsigned hardware = (std::max)(1u, std::thread::hardware_concurrency());
                const unsigned workers = std::clamp(hardware - 1, 1u, 15u);
                for (unsigned i = 0; i < workers; ++i)
                    m_Threads.emplace_back([this] { Loop(); });
            }
            ~ParallelPool()
            {
                {
                    const std::lock_guard<std::mutex> lock(m_Lock);
                    m_Stop = true;
                }
                m_Wake.notify_all();
                for (auto& t : m_Threads)
                    t.join();
            }
            unsigned Size() const { return static_cast<unsigned>(m_Threads.size()); }

            void Run(const std::shared_ptr<ParallelJob>& job)
            {
                {
                    const std::lock_guard<std::mutex> lock(m_Lock);
                    m_Jobs.push_back(job);
                }
                m_Wake.notify_all();
                t_InsideJob = true;
                job->Run();
                t_InsideJob = false;
                // 残りはほかのスレッドが実行中。短時間なので譲りながら待つ
                while (job->Done.load() < job->Count)
                    std::this_thread::yield();
                const std::lock_guard<std::mutex> lock(m_Lock);
                m_Jobs.erase(std::remove(m_Jobs.begin(), m_Jobs.end(), job), m_Jobs.end());
            }

          private:
            void Loop()
            {
                t_InsideJob = true;
                std::unique_lock<std::mutex> lock(m_Lock);
                for (;;)
                {
                    std::shared_ptr<ParallelJob> job;
                    for (const auto& candidate : m_Jobs)
                        if (candidate->Next.load() < candidate->Count)
                        {
                            job = candidate;
                            break;
                        }
                    if (job)
                    {
                        lock.unlock();
                        job->Run();
                        lock.lock();
                        continue;
                    }
                    if (m_Stop)
                        return;
                    m_Wake.wait(lock);
                }
            }

            std::vector<std::thread> m_Threads;
            std::vector<std::shared_ptr<ParallelJob>> m_Jobs;
            std::mutex m_Lock;
            std::condition_variable m_Wake;
            bool m_Stop = false;
        };

        ParallelPool& Pool()
        {
            static ParallelPool pool;
            return pool;
        }
    }

    void ParallelFor(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn)
    {
        if (count == 0)
            return;
        grain = (std::max)(grain, size_t{1});
        if (count <= grain || t_InsideJob)
        {
            fn(0, count);
            return;
        }
        auto job = std::make_shared<ParallelJob>();
        job->Function = &fn;
        job->Count = count;
        // 分割数が多すぎると原子操作の方が高くつくので、1 スレッドあたり 8 個程度に抑える
        job->Grain = (std::max)(grain, count / ((Pool().Size() + 1) * 8) + 1);
        Pool().Run(job);
        if (job->Error)
            std::rethrow_exception(job->Error);
    }

    unsigned ParallelWorkers()
    {
        return Pool().Size() + 1;
    }
}

#pragma once

#include "backgroundwork.h"

#include <chrono>
#include <future>
#include <utility>

namespace Science
{
    // Each solver owns one job and publishes only complete snapshots on the main thread.
    // Declare it after the solver state so its future joins before that state is destroyed.
    template<class Snapshot>
    class SolverJob
    {
    public:
        bool Pending() const
        {
            return m_Future.valid();
        }

        template<class Solve>
        void Start(Solve solve)
        {
            m_Future = std::async(std::launch::async, [solve = std::move(solve)] {
                const ScopedBackgroundPriority priority;
                const auto begin = std::chrono::steady_clock::now();
                Snapshot result = solve();
                result.WorkerMilliseconds =
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                return result;
            });
        }

        void Publish(Snapshot& latest)
        {
            if (Pending() && m_Future.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                Snapshot completed = m_Future.get();
                completed.Revision = latest.Revision + 1;
                latest = std::move(completed);
            }
        }

        void WaitForIdle()
        {
            if (Pending())
            {
                m_Future.wait();
            }
        }

    private:
        std::future<Snapshot> m_Future;
    };
}

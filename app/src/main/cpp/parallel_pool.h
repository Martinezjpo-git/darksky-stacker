#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace darksky {

// Persistent parallel-for pool. Safe to call from several threads at once: frame decoders and the stacker
// overlap, and each caller helps with its own job, so no call can starve or deadlock another.
class ParallelPool {
public:
    static ParallelPool& instance() {
        static ParallelPool pool;
        return pool;
    }

    int threadCount() const { return static_cast<int>(mWorkers.size()) + 1; }

    // Execute fn(begin, end) across chunks of [start, end)
    template <typename Fn>
    void parallelFor(int start, int end, Fn&& fn, int minChunk = 16) {
        const int total = end - start;
        if (total <= 0) return;
        // ~4 chunks per thread lets fast big cores take more of the work than the little ones.
        const int chunks = std::min((total + minChunk - 1) / std::max(1, minChunk), threadCount() * 4);
        if (chunks <= 1 || mWorkers.empty()) {
            fn(start, end);
            return;
        }

        auto job = std::make_shared<Job>();
        job->start = start;
        job->total = total;
        job->chunks = chunks;
        job->context = &fn;
        job->invoke = [](void* ctx, int b, int e) { (*static_cast<std::remove_reference_t<Fn>*>(ctx))(b, e); };

        {
            std::lock_guard<std::mutex> lock(mMutex);
            mJobs.push_back(job);
        }
        mWake.notify_all();

        job->run();

        // Every chunk is claimed now; retire the job, then wait for chunks still running elsewhere.
        {
            std::lock_guard<std::mutex> lock(mMutex);
            auto it = std::find(mJobs.begin(), mJobs.end(), job);
            if (it != mJobs.end()) mJobs.erase(it);
        }
        for (int spin = 0; spin < 200 && job->done.load(std::memory_order_acquire) < chunks; ++spin) std::this_thread::yield();
        if (job->done.load(std::memory_order_acquire) < chunks) {
            std::unique_lock<std::mutex> lock(job->mutex);
            job->finished.wait(lock, [&] { return job->done.load(std::memory_order_acquire) >= chunks; });
        }
    }

private:
    // Workers hold a shared_ptr, so one that wakes late finds a finished job rather than freed memory.
    struct Job {
        int start = 0, total = 0, chunks = 0;
        void* context = nullptr;
        void (*invoke)(void*, int, int) = nullptr;
        std::atomic<int> next{0};
        std::atomic<int> done{0};
        std::mutex mutex;
        std::condition_variable finished;

        bool exhausted() const { return next.load(std::memory_order_relaxed) >= chunks; }

        void run() {
            for (;;) {
                const int c = next.fetch_add(1, std::memory_order_relaxed);
                if (c >= chunks) return;
                const int b = start + static_cast<int>(static_cast<int64_t>(total) * c / chunks);
                const int e = start + static_cast<int>(static_cast<int64_t>(total) * (c + 1) / chunks);
                invoke(context, b, e);
                if (done.fetch_add(1, std::memory_order_acq_rel) + 1 == chunks) {
                    std::lock_guard<std::mutex> lock(mutex);
                    finished.notify_all();
                }
            }
        }
    };

    ParallelPool() {
        const int hw = static_cast<int>(std::thread::hardware_concurrency());
        const int workers = std::clamp(hw - 2, 1, 7); // leave headroom for the UI and file I/O
        mWorkers.reserve(workers);
        for (int i = 0; i < workers; ++i) {
            mWorkers.emplace_back([this] {
                for (;;) {
                    std::shared_ptr<Job> job;
                    {
                        std::unique_lock<std::mutex> lock(mMutex);
                        mWake.wait(lock, [&] {
                            while (!mJobs.empty() && mJobs.front()->exhausted()) mJobs.pop_front();
                            return mStop || !mJobs.empty();
                        });
                        if (mStop) return;
                        job = mJobs.front();
                    }
                    job->run();
                }
            });
        }
    }

    ~ParallelPool() {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStop = true;
        }
        mWake.notify_all();
        for (auto& t : mWorkers) t.join();
    }

    std::vector<std::thread> mWorkers;
    std::mutex mMutex;
    std::condition_variable mWake;
    std::deque<std::shared_ptr<Job>> mJobs;
    bool mStop = false;
};

template <typename Fn>
inline void parallelForRows(int height, Fn&& fn) {
    ParallelPool::instance().parallelFor(0, height, std::forward<Fn>(fn), 16);
}

} // namespace darksky

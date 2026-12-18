#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace darksky {

// Persistent low-overhead C++17 parallel-for thread pool tuned for Snapdragon 8 Gen 3
// (uses up to 6 performance worker threads, leaving headroom for UI and RAW I/O prefetch).
class ParallelPool {
public:
    static ParallelPool& instance() {
        static ParallelPool pool;
        return pool;
    }

    int threadCount() const { return static_cast<int>(mWorkers.size()) + 1; }

    // Execute fn(begin, end) across chunks of [start, end)
    template <typename Fn>
    void parallelFor(int start, int end, Fn&& fn, int minChunk = 32) {
        int total = end - start;
        if (total <= 0) return;
        int numThreads = threadCount();
        if (total <= minChunk || numThreads <= 1) {
            fn(start, end);
            return;
        }

        // Split into 2 * numThreads dynamic chunks for good load balancing across big.LITTLE cores
        int numTasks = std::min(total / std::max(1, minChunk), numThreads * 2);
        if (numTasks <= 1) {
            fn(start, end);
            return;
        }

        std::atomic<int> nextTask{0};
        std::atomic<int> remaining{numTasks};
        int chunkSize = (total + numTasks - 1) / numTasks;

        std::function<void()> workerBody = [&]() {
            while (true) {
                int t = nextTask.fetch_add(1, std::memory_order_relaxed);
                if (t >= numTasks) break;
                int b = start + t * chunkSize;
                int e = std::min(end, b + chunkSize);
                if (b < e) fn(b, e);
                remaining.fetch_sub(1, std::memory_order_release);
            }
        };

        {
            std::lock_guard<std::mutex> lock(mMutex);
            mCurrentJob = &workerBody;
            mActiveEpoch++;
        }
        mCv.notify_all();

        // Calling thread also participates so zero threads sit idle
        workerBody();

        // Wait for all chunks to complete
        while (remaining.load(std::memory_order_acquire) > 0) {
            std::this_thread::yield();
        }
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mCurrentJob = nullptr;
        }
    }

private:
    ParallelPool() {
        int hw = static_cast<int>(std::thread::hardware_concurrency());
        int workers = std::clamp(hw - 2, 1, 5); // + calling thread = up to 6 active compute threads
        mWorkers.reserve(workers);
        for (int i = 0; i < workers; ++i) {
            mWorkers.emplace_back([this]() {
                uint64_t seenEpoch = 0;
                while (true) {
                    std::function<void()>* job = nullptr;
                    {
                        std::unique_lock<std::mutex> lock(mMutex);
                        mCv.wait(lock, [&]() { return mStop || mActiveEpoch > seenEpoch; });
                        if (mStop) return;
                        seenEpoch = mActiveEpoch;
                        job = mCurrentJob;
                    }
                    if (job) (*job)();
                }
            });
        }
    }

    ~ParallelPool() {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStop = true;
        }
        mCv.notify_all();
        for (auto& t : mWorkers) {
            if (t.joinable()) t.join();
        }
    }

    std::vector<std::thread> mWorkers;
    std::mutex mMutex;
    std::condition_variable mCv;
    std::function<void()>* mCurrentJob = nullptr;
    uint64_t mActiveEpoch = 0;
    bool mStop = false;
};

template <typename Fn>
inline void parallelForRows(int height, Fn&& fn) {
    ParallelPool::instance().parallelFor(0, height, std::forward<Fn>(fn), 16);
}

} // namespace darksky

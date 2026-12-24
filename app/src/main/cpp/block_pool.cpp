#include "block_pool.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <sys/mman.h>
#include <vector>

namespace darksky {

namespace {
constexpr size_t kLarge = 4u << 20;
constexpr size_t kMaxIdle = 3;

struct Idle { void* p; size_t bytes; };
std::mutex gMutex;
std::vector<Idle> gIdle;
} // namespace

void* BlockPool::take(size_t bytes, bool zeroed) {
    if (bytes < kLarge) return zeroed ? std::calloc(bytes, 1) : std::malloc(bytes);
    if (!zeroed) {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = std::find_if(gIdle.begin(), gIdle.end(), [&](const Idle& b) { return b.bytes == bytes; });
        if (it != gIdle.end()) {
            void* p = it->p;
            gIdle.erase(it);
            return p;
        }
    }
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        trim();
        p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return nullptr;
    }
#ifdef MADV_HUGEPAGE
    madvise(p, bytes, MADV_HUGEPAGE); // a hint; kernels without huge pages ignore it
#endif
    return p;
}

void BlockPool::give(void* p, size_t bytes) {
    if (!p) return;
    if (bytes < kLarge) {
        std::free(p);
        return;
    }
    Idle evict{nullptr, 0};
    {
        std::lock_guard<std::mutex> lock(gMutex);
        gIdle.push_back({p, bytes});
        if (gIdle.size() > kMaxIdle) {
            evict = gIdle.front();
            gIdle.erase(gIdle.begin());
        }
    }
    if (evict.p) munmap(evict.p, evict.bytes);
}

void BlockPool::trim() {
    std::vector<Idle> all;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        all.swap(gIdle);
    }
    for (const Idle& b : all) munmap(b.p, b.bytes);
}

} // namespace darksky

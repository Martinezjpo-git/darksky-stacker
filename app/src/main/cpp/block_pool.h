#pragma once

#include <cstddef>
#include <cstdint>

namespace darksky {

// Memory for image-sized buffers. Freed blocks are kept for the next frame of the same size, because
// having the kernel map and clear hundreds of megabytes per frame costs more than stacking it.
class BlockPool {
public:
    static void* take(size_t bytes, bool zeroed);
    static void give(void* p, size_t bytes);
    static void trim(); // hand everything unused back to the system
};

} // namespace darksky

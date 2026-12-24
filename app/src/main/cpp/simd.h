#pragma once

#include <cstdint>
#include <cstring>

namespace darksky {

// Four-lane vectors through the Clang/GCC vector extension: NEON on arm64, SSE on x86_64, one source.
typedef float v4f __attribute__((vector_size(16)));
typedef int32_t v4i __attribute__((vector_size(16)));
typedef uint16_t v4u16 __attribute__((vector_size(8)));

inline v4f load4(const float* p) {
    v4f v;
    std::memcpy(&v, p, 16);
    return v;
}
inline void store4(float* p, v4f v) { std::memcpy(p, &v, 16); }
inline v4f splat(float f) { return v4f{f, f, f, f}; }

// Loads R,G,B of one pixel (lane 3 holds the next pixel's red and must be ignored).
inline v4f loadCodes(const uint16_t* p) {
    v4u16 u;
    std::memcpy(&u, p, 8);
    return __builtin_convertvector(u, v4f);
}

} // namespace darksky

#pragma once

#include <cstdint>
#include <cstring>

// Exact comparisons of doubles that are never NaN (block bounds, mostly
// against 0.0, 0.5 and 1.0) on their bit patterns. On the FPU-less ARM9 every
// `double < double` was a libgcc __aeabi_dcmp* call (~35 instructions); this
// is a 64-bit integer compare. For non-NaN values the key below orders exactly
// as the doubles do, and +0.0 and -0.0 get the same key (they compare equal).
namespace dsiDouble
{
inline std::int64_t key(double d)
{
    std::int64_t bits;
    std::memcpy(&bits, &d, sizeof(bits));
    return bits >= 0 ? bits : -(bits & INT64_MAX);
}
constexpr std::int64_t kHalf = 0x3FE0000000000000LL; // key(0.5)
constexpr std::int64_t kOne = 0x3FF0000000000000LL;  // key(1.0)

inline bool lt(double a, double b) { return key(a) < key(b); }
inline bool le(double a, double b) { return key(a) <= key(b); }
inline bool gtZero(double d) { return key(d) > 0; }
inline bool ltOne(double d) { return key(d) < kOne; }
inline bool eqZero(double d) { return key(d) == 0; }
inline bool eqOne(double d) { return key(d) == kOne; }
inline bool ltHalf(double d) { return key(d) < kHalf; }
inline bool gtHalf(double d) { return key(d) > kHalf; }
} // namespace dsiDouble

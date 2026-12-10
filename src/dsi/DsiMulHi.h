#pragma once
// High word of a 32x32 -> 64 unsigned multiply using only 32-bit multiplies.
//
// The ARM946E-S has UMULL, but this code is built for Thumb-1, which does not:
// a (uint64_t)a * b is a libgcc __muldi3 call (~45 instructions in an
// ARM-emulated profile). Four 16x16 partial products and a few adds do the
// same exactly, in about a third of that.
#include <cstdint>

namespace dsiMath
{
inline std::uint32_t mulHiU32(std::uint32_t a, std::uint32_t b)
{
	const std::uint32_t a0 = a & 0xffffu, a1 = a >> 16;
	const std::uint32_t b0 = b & 0xffffu, b1 = b >> 16;
	const std::uint32_t p00 = a0 * b0;
	const std::uint32_t p01 = a0 * b1;
	const std::uint32_t p10 = a1 * b0;
	const std::uint32_t p11 = a1 * b1;
	const std::uint32_t mid = (p00 >> 16) + (p01 & 0xffffu) + (p10 & 0xffffu);
	return p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16);
}
} // namespace dsiMath

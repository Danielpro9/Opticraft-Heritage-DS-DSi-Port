#pragma once

#include "java/Type.h"

#include <cstring>

// floor(double) -> int, computed from the IEEE-754 fields with integer
// arithmetic, for cores with no double-precision FPU.
//
// This returns exactly what MathHelper::floor_double's original expression
// returns for every input:
//
//     int_t i = JavaArithmetic::doubleToInt(d);
//     return d < (double)i ? JavaArithmetic::intSub(i, 1) : i;
//
// including NaN, both infinities, denormals, both zeros and the saturation
// boundaries. MathHelperFloorTests.cpp holds that equivalence against the
// original expression over eight million values.
//
// Kept in its own header rather than inline in MathHelper.cpp so the test can
// exercise this code rather than a copy of it. See PS2_INTEGER_FLOOR_DOUBLE for
// the cost that motivates it.
//
// Layout: bit 63 sign, bits 62-52 biased exponent, bits 51-0 mantissa.
inline int_t platformIntegerFloorDouble(double d)
{
	// On 32-bit words: the 64-bit variable shifts this was written with were
	// libgcc __aeabi_llsr calls in Thumb (~20 instructions each, two a call).
	ulong_t bits;
	std::memcpy(&bits, &d, sizeof(bits));
	const uint_t hi = static_cast<uint_t>(bits >> 32);
	const uint_t lo = static_cast<uint_t>(bits);
	const int_t exponent = (int_t)((hi >> 20) & 0x7FFu) - 1023;
	const bool negative = (hi >> 31) != 0;

	// |d| < 1. Shifting the sign out distinguishes the two zeros from every
	// other small value, so -0.0 floors to 0 while -0.25 floors to -1. Denormals
	// have a zero exponent field, which biases to -1023 and lands here too.
	if (exponent < 0)
		return (negative && ((hi << 1) | lo) != 0) ? -1 : 0;

	// Out of int range, plus the infinities and NaN.
	if (exponent >= 31)
	{
		// Java's (int) cast maps NaN to 0, and floor's comparison is false for
		// it, so the result is 0 rather than either clamp.
		if (exponent == 1024 && ((hi & 0xFFFFFu) | lo) != 0)
			return 0;
		if (!negative)
			return 2147483647;
		// -2^31 is exactly representable and is its own floor.
		if (hi == 0xC1E00000u && lo == 0u)
			return -2147483647 - 1;
		// Below that, (int)d saturates to INT_MIN and floor subtracts one from
		// it, which wraps to INT_MAX. That wrap is Java's, and it is what the
		// original expression produces through JavaArithmetic::intSub.
		return 2147483647;
	}

	// 1 <= |d| < 2^31: the implicit-one mantissa (high word bits 20..0 plus
	// the low word) shifted down by 52 - exponent (22..52) to an integer,
	// rounded toward negative infinity by hand.
	const uint_t mantissaHigh = (hi & 0xFFFFFu) | 0x100000u;
	const int_t shift = 52 - exponent;
	uint_t truncated;
	bool hasFraction;
	if (shift >= 32)
	{
		const int_t s = shift - 32; // 0..20
		truncated = mantissaHigh >> s;
		hasFraction = lo != 0u || (mantissaHigh & ((1u << s) - 1u)) != 0u;
	}
	else
	{
		// 22..31
		truncated = (mantissaHigh << (32 - shift)) | (lo >> shift);
		hasFraction = (lo & ((1u << shift) - 1u)) != 0u;
	}
	if (!negative)
		return (int_t)truncated;
	return hasFraction ? -(int_t)truncated - 1 : -(int_t)truncated;
}

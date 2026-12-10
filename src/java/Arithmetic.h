#pragma once
#include "java/Throw.h"

#include "java/Type.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace JavaArithmetic
{

inline byte_t byteFromBits(ubyte_t bits)
{
	byte_t value;
	static_assert(sizeof(value) == sizeof(bits), "Unexpected Java byte size");
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

inline short_t shortFromBits(ushort_t bits)
{
	short_t value;
	static_assert(sizeof(value) == sizeof(bits), "Unexpected Java short size");
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

inline int_t intFromBits(uint_t bits)
{
	int_t value;
	static_assert(sizeof(value) == sizeof(bits), "Unexpected Java int size");
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

inline long_t longFromBits(ulong_t bits)
{
	long_t value;
	static_assert(sizeof(value) == sizeof(bits), "Unexpected Java long size");
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

inline int_t intAdd(int_t lhs, int_t rhs)
{
	return intFromBits(static_cast<uint_t>(lhs) + static_cast<uint_t>(rhs));
}

inline int_t intSub(int_t lhs, int_t rhs)
{
	return intFromBits(static_cast<uint_t>(lhs) - static_cast<uint_t>(rhs));
}

inline int_t intAbs(int_t value)
{
	return value < 0 ? intSub(0, value) : value;
}

inline int_t intMul(int_t lhs, int_t rhs)
{
	return intFromBits(static_cast<uint_t>(lhs) * static_cast<uint_t>(rhs));
}

inline int_t intDiv(int_t lhs, int_t rhs)
{
	if (rhs == 0)
		MC_THROW(std::domain_error("Java int division by zero"));
	if (lhs == std::numeric_limits<int_t>::min() && rhs == -1)
		return std::numeric_limits<int_t>::min();
	return lhs / rhs;
}

inline long_t longAdd(long_t lhs, long_t rhs)
{
	return longFromBits(static_cast<ulong_t>(lhs) + static_cast<ulong_t>(rhs));
}

inline long_t longSub(long_t lhs, long_t rhs)
{
	return longFromBits(static_cast<ulong_t>(lhs) - static_cast<ulong_t>(rhs));
}

inline long_t longMul(long_t lhs, long_t rhs)
{
	return longFromBits(static_cast<ulong_t>(lhs) * static_cast<ulong_t>(rhs));
}

inline int_t intShl(int_t value, int_t distance)
{
	const uint_t shift = static_cast<uint_t>(distance) & 31u;
	return intFromBits(static_cast<uint_t>(value) << shift);
}

inline int_t intShr(int_t value, int_t distance)
{
#if defined(__GNUC__) && defined(__arm__)
	// GCC shifts a signed int arithmetically: one ASR, which -Os inlines
	// (the portable form below stayed an out-of-line call: ~1% of a mob tick).
	return value >> (static_cast<uint_t>(distance) & 31u);
#endif
	const uint_t shift = static_cast<uint_t>(distance) & 31u;
	uint_t bits = static_cast<uint_t>(value);
	if (shift == 0)
		return value;
	if ((bits & 0x80000000u) != 0)
		bits = (bits >> shift) | (~uint_t(0) << (32u - shift));
	else
		bits >>= shift;
	return intFromBits(bits);
}

inline int_t intUshr(int_t value, int_t distance)
{
	const uint_t shift = static_cast<uint_t>(distance) & 31u;
	return intFromBits(static_cast<uint_t>(value) >> shift);
}

inline long_t longShl(long_t value, int_t distance)
{
	const uint_t shift = static_cast<uint_t>(distance) & 63u;
	return longFromBits(static_cast<ulong_t>(value) << shift);
}

inline long_t longShr(long_t value, int_t distance)
{
	const uint_t shift = static_cast<uint_t>(distance) & 63u;
	ulong_t bits = static_cast<ulong_t>(value);
	if (shift == 0)
		return value;
	if ((bits & 0x8000000000000000ULL) != 0)
		bits = (bits >> shift) | (~ulong_t(0) << (64u - shift));
	else
		bits >>= shift;
	return longFromBits(bits);
}

inline long_t longUshr(long_t value, int_t distance)
{
	const uint_t shift = static_cast<uint_t>(distance) & 63u;
	return longFromBits(static_cast<ulong_t>(value) >> shift);
}

#if defined(DSI_PLATFORM)
// DSi: the JLS narrowing conversions from the IEEE-754 fields with integer
// arithmetic. The comparison forms below are four or five libgcc soft-float
// calls each on the ARM9 (NaN test, two clamps, the conversion) -- and
// MathHelper::sin/cos/floor_float, every cave and tree step, every model angle
// and camera transform goes through one. An ARM-emulated profile of a cave sweep
// had float compares and conversions at ~25% of all instructions. Same result
// for every input: floatToIntBits()/floorFloatBits() were checked against the
// comparison forms on all 2^32 float bit patterns, doubleToIntBits() on 2e8
// random doubles plus the saturation, NaN, infinity and denormal edges.
inline int_t floatBitsToIntBits(std::uint32_t bits)
{
	const std::uint32_t exponent = (bits >> 23) & 0xffu;
	if (exponent < 127u)
		return 0; // |value| < 1, zeros, denormals
	if (exponent >= 158u)
	{
		// |value| >= 2^31, infinities, NaN
		if (exponent == 255u && (bits & 0x7fffffu) != 0u)
			return 0;
		return (bits >> 31) != 0u ? std::numeric_limits<int_t>::min() : std::numeric_limits<int_t>::max();
	}
	const std::uint32_t mantissa = (bits & 0x7fffffu) | 0x800000u;
	const std::uint32_t magnitude = exponent >= 150u ? mantissa << (exponent - 150u) : mantissa >> (150u - exponent);
	return (bits >> 31) != 0u ? static_cast<int_t>(0u - magnitude) : static_cast<int_t>(magnitude);
}

inline int_t floatToIntBits(float value)
{
	std::uint32_t bits;
	std::memcpy(&bits, &value, sizeof(bits));
	return floatBitsToIntBits(bits);
}

// (int)(value * 16.0f) without the multiply: scaling by a power of two only
// moves the exponent, so for a normal value well inside the range that is an
// add on the bit pattern (zero and denormals stay below 1 either way; the
// rest -- huge, infinite, NaN -- take the multiply).
inline int_t floatTimes16ToIntBits(std::uint32_t bits)
{
	const std::uint32_t exponent = (bits >> 23) & 0xffu;
	if (exponent == 0u)
		return 0;
	if (exponent >= 250u)
	{
		float value;
		std::memcpy(&value, &bits, sizeof(value));
		return floatToIntBits(value * 16.0f);
	}
	return floatBitsToIntBits(bits + (4u << 23));
}

// MathHelper::floor_float()'s `i = (int)f; f < i ? i - 1 : i` with Java's
// wrap: below -2^31 the clamp to INT_MIN minus one is INT_MAX.
inline int_t floorFloatBits(float value)
{
	std::uint32_t bits;
	std::memcpy(&bits, &value, sizeof(bits));
	const std::uint32_t exponent = (bits >> 23) & 0xffu;
	const bool negative = (bits >> 31) != 0u;
	if (exponent < 127u)
		return (negative && (bits & 0x7fffffffu) != 0u) ? -1 : 0;
	if (exponent >= 158u)
	{
		if (exponent == 255u && (bits & 0x7fffffu) != 0u)
			return 0;
		if (!negative)
			return std::numeric_limits<int_t>::max();
		return bits == 0xcf000000u ? std::numeric_limits<int_t>::min() : std::numeric_limits<int_t>::max();
	}
	const std::uint32_t mantissa = (bits & 0x7fffffu) | 0x800000u;
	std::uint32_t magnitude;
	bool fraction = false;
	if (exponent >= 150u)
	{
		magnitude = mantissa << (exponent - 150u);
	}
	else
	{
		const std::uint32_t shift = 150u - exponent;
		magnitude = mantissa >> shift;
		fraction = (mantissa & ((1u << shift) - 1u)) != 0u;
	}
	if (!negative)
		return static_cast<int_t>(magnitude);
	return static_cast<int_t>(0u - magnitude - (fraction ? 1u : 0u));
}

inline int_t doubleToIntBits(double value)
{
	std::uint64_t bits;
	std::memcpy(&bits, &value, sizeof(bits));
	const std::uint32_t high = static_cast<std::uint32_t>(bits >> 32);
	const std::uint32_t exponent = (high >> 20) & 0x7ffu;
	if (exponent < 1023u)
		return 0;
	if (exponent >= 1054u)
	{
		if (exponent == 2047u && (bits & 0xfffffffffffffull) != 0u)
			return 0;
		return (high >> 31) != 0u ? std::numeric_limits<int_t>::min() : std::numeric_limits<int_t>::max();
	}
	const std::uint64_t mantissa = (bits & 0xfffffffffffffull) | 0x10000000000000ull;
	const std::uint32_t magnitude = static_cast<std::uint32_t>(mantissa >> (1075u - exponent));
	return (high >> 31) != 0u ? static_cast<int_t>(0u - magnitude) : static_cast<int_t>(magnitude);
}
#endif

inline int_t doubleToInt(double value)
{
#if defined(DSI_PLATFORM)
	return doubleToIntBits(value);
#endif
	if (std::isnan(value))
		return 0;
	if (value >= static_cast<double>(std::numeric_limits<int_t>::max()))
		return std::numeric_limits<int_t>::max();
	if (value <= static_cast<double>(std::numeric_limits<int_t>::min()))
		return std::numeric_limits<int_t>::min();
	return static_cast<int_t>(value);
}

// JLS 5.1.3 narrowing of float to int, evaluated entirely in single precision.
//
// This used to widen to double and defer to doubleToInt, which is exact but
// costs five libgcc soft-float calls on a CPU without a double FPU
// (__extendsfdf2, __unorddf2, __gedf2, __ledf2, __fixdfsi). MathHelper::sin and
// cos are the hot callers -- every model rotation and camera angle goes through
// one -- so the widening alone dominated them on the R5900.
//
// The single-precision form returns the same int for every float input. There
// is no float between 2147483520.0f (2^31 - 128) and 2147483648.0f (2^31), so
// the two clamp boundaries below select exactly the same inputs the double
// comparisons against INT_MAX/INT_MIN selected:
//   2147483520.0f  -> below both thresholds, truncates to 2147483520 either way
//   2147483648.0f  -> at/above both thresholds, clamps to INT_MAX either way
// and -2147483648.0f is exactly representable, so the negative clamp matches
// term for term. NaN is still mapped to 0 by the same rule.
inline int_t floatToInt(float value)
{
#if defined(DSI_PLATFORM)
	return floatToIntBits(value);
#endif
	if (std::isnan(value))
		return 0;
	// Written as literals, not as (float)INT_MAX: that cast rounds up to 2^31
	// and reads as if it were the representable maximum, which it is not.
	if (value >= 2147483648.0f)
		return std::numeric_limits<int_t>::max();
	if (value <= -2147483648.0f)
		return std::numeric_limits<int_t>::min();
	return static_cast<int_t>(value);
}

inline long_t doubleToLong(double value)
{
	if (std::isnan(value))
		return 0;
	const long double wide = static_cast<long double>(value);
	if (wide >= static_cast<long double>(std::numeric_limits<long_t>::max()))
		return std::numeric_limits<long_t>::max();
	if (wide <= static_cast<long double>(std::numeric_limits<long_t>::min()))
		return std::numeric_limits<long_t>::min();
	return static_cast<long_t>(value);
}

inline long_t floatToLong(float value)
{
	return doubleToLong(static_cast<double>(value));
}

inline int_t longToInt(long_t value)
{
	return intFromBits(static_cast<uint_t>(static_cast<ulong_t>(value)));
}

inline int_t roundFloat(float value)
{
	// Stays in single precision for the same reason floatToInt does. Widening a
	// float to double is exact, and floor() of an exact value is that same value
	// at either width, so dropping the widening cannot change the result.
	const float shifted = value + 0.5f;
	return floatToInt(std::floor(shifted));
}

inline long_t roundDouble(double value)
{
	return doubleToLong(std::floor(value + 0.5));
}

}

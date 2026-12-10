#pragma once

#include <cstdint>
#include <cstring>

#if defined(__NDS__) && defined(ARM9)
#include <nds/arm9/math.h>
#endif

// Single-precision helpers for the DSi that give exactly the IEEE-754 result of
// the operation they replace, with integer work instead of libgcc's soft-float
// calls (an ARM-emulated profile of a cave sweep: sqrtf ~300 instructions a
// call, a float compare 20-60).
//
// Header-only and free of game types so the host tests can include it
// unchanged; off the DSi the integer square root runs in software.
namespace DsiExactFloat
{
inline std::uint32_t bitsOf(float value)
{
	std::uint32_t bits;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
}

inline float fromBits(std::uint32_t bits)
{
	float value;
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

// value <= 0.0f, for a value that is not NaN.
inline bool lessOrEqualZero(float value)
{
	return static_cast<std::int32_t>(bitsOf(value)) <= 0;
}

// a < b, for values that are not NaN (the two zeros compare equal).
inline bool less(float a, float b)
{
	const std::uint32_t ua = bitsOf(a);
	const std::uint32_t ub = bitsOf(b);
	if (((ua | ub) << 1) == 0u)
		return false; // +0 / -0
	// Map the sign-magnitude bits to a monotonic signed key: the magnitude,
	// negated for negative values.
	const std::int32_t ka = static_cast<std::int32_t>(ua) >= 0 ? static_cast<std::int32_t>(ua)
		: -static_cast<std::int32_t>(ua & 0x7fffffffu);
	const std::int32_t kb = static_cast<std::int32_t>(ub) >= 0 ? static_cast<std::int32_t>(ub)
		: -static_cast<std::int32_t>(ub & 0x7fffffffu);
	return ka < kb;
}

inline std::uint32_t isqrt64(std::uint64_t radicand)
{
#if defined(__NDS__) && defined(ARM9)
	return sqrt64(radicand); // the ARM9 math coprocessor: floor(sqrt), 64-bit input
#else
	std::uint64_t result = 0;
	std::uint64_t bit = 1ull << 62;
	while (bit > radicand)
		bit >>= 2;
	while (bit != 0)
	{
		if (radicand >= result + bit)
		{
			radicand -= result + bit;
			result = (result >> 1) + bit;
		}
		else
		{
			result >>= 1;
		}
		bit >>= 2;
	}
	return static_cast<std::uint32_t>(result);
#endif
}

// sqrtf(value), correctly rounded, for value > 0 and finite (normal or
// subnormal). Checked against sqrtf on every positive float.
inline float sqrtPositive(float value)
{
	const std::uint32_t bits = bitsOf(value);
	std::uint32_t mantissaBits = bits & 0x7fffffu;
	const std::uint32_t biased = bits >> 23;
	int exponent;
	if (biased == 0u)
	{
		const int shift = __builtin_clz(mantissaBits) - 8;
		mantissaBits = (mantissaBits << shift) & 0x7fffffu;
		exponent = 1 - 127 - shift;
	}
	else
	{
		exponent = static_cast<int>(biased) - 127;
	}
	std::uint64_t mantissa = static_cast<std::uint64_t>(mantissaBits | 0x800000u);
	int scaled = exponent - 23;
	if (scaled & 1)
	{
		mantissa <<= 1;
		scaled -= 1;
	}
	// Radicand 2^48..2^51, so the root has 25 bits: 24 kept and a guard bit.
	const int half = (mantissa >> 24) != 0u ? 12 : 13;
	const std::uint64_t radicand = mantissa << (2 * half);
	const std::uint32_t root = isqrt64(radicand);
	const std::uint64_t remainder = radicand - static_cast<std::uint64_t>(root) * root;
	std::uint32_t kept = root >> 1;
	// Round to nearest even; an exact tie cannot occur for a square root.
	if ((root & 1u) != 0u && (remainder != 0u || (kept & 1u) != 0u))
		++kept;
	int outExponent = scaled / 2 - half + 1 + 23;
	if (kept == 0x1000000u)
	{
		kept >>= 1;
		++outExponent;
	}
	return fromBits((static_cast<std::uint32_t>(outExponent + 127) << 23) | (kept & 0x7fffffu));
}

// value * 2^32, truncated toward zero, for |value| < 2^31 (error < 2^-32).
inline std::int64_t toQ32(float value)
{
	const std::uint32_t bits = bitsOf(value);
	const int biased = static_cast<int>((bits >> 23) & 0xffu);
	if (biased == 0)
		return 0; // zero or subnormal: under 2^-126
	const std::int64_t mantissa = static_cast<std::int64_t>((bits & 0x7fffffu) | 0x800000u);
	const int shift = biased - 118; // value = mantissa * 2^(biased - 150)
	std::int64_t magnitude;
	if (shift >= 0)
		magnitude = mantissa << shift;
	else
		magnitude = shift > -32 ? mantissa >> -shift : 0;
	return static_cast<std::int32_t>(bits) < 0 ? -magnitude : magnitude;
}

// a * b * 2^32 (the exact real product, not the rounded float), truncated,
// for positive finite a and b whose product is under 2^31.
inline std::int64_t productQ32(float a, float b)
{
	const std::uint32_t ua = bitsOf(a);
	const std::uint32_t ub = bitsOf(b);
	const int ea = static_cast<int>(ua >> 23);
	const int eb = static_cast<int>(ub >> 23);
	if (ea == 0 || eb == 0)
		return 0; // a subnormal factor: the product is under 2^-126
	const std::uint64_t product = static_cast<std::uint64_t>((ua & 0x7fffffu) | 0x800000u) *
		static_cast<std::uint64_t>((ub & 0x7fffffu) | 0x800000u);
	const int shift = ea + eb - 268; // product * 2^(ea + eb - 300) * 2^32
	if (shift >= 0)
		return static_cast<std::int64_t>(product << shift);
	return shift > -64 ? static_cast<std::int64_t>(product >> -shift) : 0;
}

// floor(a + b) of the float sum, from the exact real sum: false (the caller
// does the float sum) when that real is within 2^-7 of an integer, or a value
// is 2^15 or more in magnitude. Below that the float sum is within 2^-9 of the
// real one, so their floors agree.
inline bool floorOfSum(float a, float b, std::int32_t &out)
{
	if ((bitsOf(a) & 0x7fffffffu) >= 0x47000000u || (bitsOf(b) & 0x7fffffffu) >= 0x47000000u)
		return false;
	const std::int64_t sum = toQ32(a) + toQ32(b);
	constexpr std::uint32_t kMargin = 1u << 25;
	if (static_cast<std::uint32_t>(sum) - kMargin > 0xffffffffu - 2u * kMargin)
		return false;
	out = static_cast<std::int32_t>(sum >> 32);
	return true;
}

// static_cast<float>(value) + 0.5f.
inline float halfPastInt(std::int32_t value)
{
	if (value >= (1 << 22) || value <= -(1 << 22))
		return static_cast<float>(value) + 0.5f; // the sum rounds out there
	// 2 * value + 1 is odd (never zero) and exact; halving it is an exponent step.
	return fromBits(bitsOf(static_cast<float>(2 * value + 1)) - (1u << 23));
}
} // namespace DsiExactFloat

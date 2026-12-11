#pragma once

#include "java/Type.h"

class Random
{
private:
	long_t seed;

public:
	Random();
	Random(long_t set_seed);

	void setSeed(long_t set_seed);

	int_t next(int_t bits);
	// next(bits) in the caller (no call), for the hottest generation loops:
	// the same split 48-bit step as Random.cpp's next(), the same seed after.
	__attribute__((always_inline)) inline int_t nextInline(int_t bits)
	{
		const unsigned long long seedBits = static_cast<unsigned long long>(seed);
		const unsigned int sl = static_cast<unsigned int>(seedBits);
		const unsigned int sh = static_cast<unsigned int>(seedBits >> 32);
		const unsigned long long low = static_cast<unsigned long long>(sl) * 0xDEECE66Du;
		unsigned int hi = static_cast<unsigned int>(low >> 32) + sh * 0xDEECE66Du + sl * 5u;
		const unsigned int lo = static_cast<unsigned int>(low) + 0xBu;
		if (lo < static_cast<unsigned int>(low))
			++hi;
		hi &= 0xffffu;
		seed = static_cast<long_t>((static_cast<unsigned long long>(hi) << 32) | lo);
		return static_cast<int_t>(static_cast<unsigned int>(
			((static_cast<unsigned long long>(hi) << 32) | lo) >> (48 - bits)));
	}

	// Applies seed = seed * mul + add (mod 2^48): the LCG state after any number
	// of next() calls in one step, for a (mul, add) pair built by lcgJump().
	void advance(ulong_t mul, ulong_t add);
	// The (mul, add) that advance() needs to skip `steps` calls of next().
	static void lcgJump(unsigned steps, ulong_t &mul, ulong_t &add);

	bool nextBoolean();

	int_t nextInt();
	int_t nextInt(int_t bound);

	long_t nextLong();

	float nextFloat();
	double nextDouble();
	float nextDoubleFloat();
	int_t nextInt5();
	// nextInt5() in the caller: the same draws (rejection included), the same
	// value. The draw is 31 bits, so the unsigned modulo is the signed one.
	__attribute__((always_inline)) inline int_t nextInt5Inline()
	{
		for (;;)
		{
			const std::uint32_t u = static_cast<std::uint32_t>(nextInline(31));
			const std::uint32_t r = u % 5u;
			if (((u - r + 4u) & 0x80000000u) == 0u)
				return static_cast<int_t>(r);
		}
	}
	// Takes `count` nextInt(5) draws whose values are not needed: the same
	// seed afterwards (rejected draws included), one LCG step each.
	void skipNextInt5(int_t count);

	// C++ does not preserve Java's left-to-right evaluation order for every
	// expression. These helpers sequence common multi-draw Java expressions.
	int_t nextIntDifference(int_t bound);
	int_t nextIntOffset(int_t base, int_t bound);
	int_t nextIntSum(int_t bound);
	float nextFloatDifference();
	float nextFloatProduct();
	float nextFloatProduct3();
	float nextFloatDifferenceTimesNextFloat();
#if defined(DSI_PLATFORM)
	// nextFloatDifferenceTimesNextFloat() * 2^log2 (the caves' "* 2.0f" and
	// "* 4.0f"): the same value, with the power of two put in the exponent
	// instead of a soft-float multiply.
	float nextFloatDifferenceTimesNextFloatPow2(int log2);
#endif
	double nextDoubleDifference();

	// java.util.Random.nextGaussian() — polar Box-Muller, state-bearing.
	double nextGaussian();

private:
	bool   haveNextNextGaussian = false;
	double nextNextGaussian = 0.0;
};

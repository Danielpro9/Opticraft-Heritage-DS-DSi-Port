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

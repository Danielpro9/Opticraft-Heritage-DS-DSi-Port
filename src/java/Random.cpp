#include "java/Random.h"
#include "java/Arithmetic.h"
#include "java/Math.h"
#include "platform/PlatformConfig.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

static constexpr ulong_t RANDOM_MUL = 0x5DEECE66DULL;
static constexpr ulong_t RANDOM_ADD = 0xBULL;
static constexpr ulong_t RANDOM_AND = (1ULL << 48) - 1ULL;

#if defined(DSI_PLATFORM)
namespace
{
	// next(24) / 2^24 and the sums, differences and products of such values,
	// built straight from the integers. Each of those floats is a 24-bit integer
	// times a power of two, so a difference is exact and a product is a 48-bit
	// integer product rounded once to nearest-even -- the single rounding the
	// float multiply would do -- instead of an int->float conversion, a divide
	// and a soft-float subtract and multiply per value on a core without an FPU.
	// Checked against the float expressions on random and edge inputs.

	// +/- m * 2^exp2 as a float, rounded to nearest even; the result must be a
	// normal number (it always is here: 2^-48 .. 2^0).
	inline std::uint32_t roundedFloatBits(std::uint64_t m, int exp2, bool negative, std::uint32_t *mantissaOut = nullptr)
	{
		const std::uint32_t sign = negative ? 0x80000000u : 0u;
		if (m == 0u)
			return sign;
		const std::uint32_t high = static_cast<std::uint32_t>(m >> 32);
		const int lead = high != 0u ? 63 - __builtin_clz(high) : 31 - __builtin_clz(static_cast<std::uint32_t>(m));
		std::uint32_t q;
		int exponent = lead + exp2 + 127;
		if (lead < 24)
		{
			q = static_cast<std::uint32_t>(m) << (23 - lead);
		}
		else
		{
			const int shift = lead - 23;
			q = static_cast<std::uint32_t>(m >> shift);
			const std::uint64_t remainder = m & ((1ULL << shift) - 1ULL);
			const std::uint64_t half = 1ULL << (shift - 1);
			if (remainder > half || (remainder == half && (q & 1u) != 0u))
			{
				++q;
				if (q == (1u << 24))
				{
					q >>= 1;
					++exponent;
				}
			}
		}
		if (mantissaOut != nullptr)
			*mantissaOut = q;
		return sign | (static_cast<std::uint32_t>(exponent) << 23) | (q & 0x7FFFFFu);
	}

	inline float bitsToFloat(std::uint32_t bits)
	{
		float result;
		std::memcpy(&result, &bits, sizeof(result));
		return result;
	}
}
#endif

namespace
{
	int_t highestSetBit32(uint_t value)
	{
#if defined(__GNUC__) || defined(__clang__)
		return 31 - __builtin_clz(value);
#else
		int_t bit = -1;
		while (value != 0u)
		{
			value >>= 1;
			++bit;
		}
		return bit;
#endif
	}
}

// Sun/OpenJDK java.util.Random() no-arg constructor strategy used by the
// Java 6/7 era: a process-wide seed uniquifier mixed with System.nanoTime().
//
// Wii/PS2 are 32-bit targets and do not provide lock-free 64-bit atomics.
// Using std::atomic<uint64_t> there makes GCC emit __atomic_load_8 /
// __atomic_compare_exchange_8 libcalls, which are not linked by the normal
// console toolchains. The game constructs its unseeded Random instances on
// the main/game thread on these targets, while worldgen uses explicitly
// seeded Random objects, so a plain 64-bit uniquifier is sufficient there.
#if defined(WII_PLATFORM) || defined(PS2_PLATFORM) || defined(HW_RVL) || defined(GEKKO)
static ulong_t g_seedUniquifier = 8682522807148012ULL;

static ulong_t nextSeedUniquifier()
{
	g_seedUniquifier *= 181783497276652981ULL;
	return g_seedUniquifier;
}
#else
static std::atomic<ulong_t> g_seedUniquifier{8682522807148012ULL};

static ulong_t nextSeedUniquifier()
{
	ulong_t current = g_seedUniquifier.load(std::memory_order_relaxed);
	for (;;)
	{
		const ulong_t next = current * 181783497276652981ULL;
		if (g_seedUniquifier.compare_exchange_weak(current, next,
				std::memory_order_relaxed, std::memory_order_relaxed))
			return next;
	}
}
#endif

Random::Random()
{
	const auto now = std::chrono::steady_clock::now();
	const ulong_t nanos = static_cast<ulong_t>(
		std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count());
	setSeed(JavaArithmetic::longFromBits(nextSeedUniquifier() ^ nanos));
}

Random::Random(long_t set_seed)
{
	setSeed(set_seed);
}

void Random::setSeed(long_t set_seed)
{
	// Java long arithmetic wraps in two's complement before the 48-bit mask.
	const ulong_t seedBits = static_cast<ulong_t>(set_seed);
	seed = static_cast<long_t>((seedBits ^ RANDOM_MUL) & RANDOM_AND);
	haveNextNextGaussian = false;
	nextNextGaussian = 0.0;
}

int_t Random::next(int_t bits)
{
	const ulong_t seedBits = static_cast<ulong_t>(seed);
#if PLATFORM_RANDOM_SPLIT_MULTIPLY
	// (seed * MUL + ADD) mod 2^48 without a 64x64 multiply. With
	// seed = sh*2^32 + sl (sh 16 bits) and MUL = 5*2^32 + ml, the product's
	// low 64 bits are sl*ml + (sh*ml + sl*5) * 2^32; only the low 16 bits of
	// that upper term survive the 48-bit mask, so it can wrap in 32 bits. The
	// one widening 32x32 multiply is a single instruction on these cores.
	const std::uint32_t sl = static_cast<std::uint32_t>(seedBits);
	const std::uint32_t sh = static_cast<std::uint32_t>(seedBits >> 32);
	const std::uint32_t ml = static_cast<std::uint32_t>(RANDOM_MUL);
	const std::uint32_t mh = static_cast<std::uint32_t>(RANDOM_MUL >> 32);
	const std::uint64_t low = static_cast<std::uint64_t>(sl) * ml;
	std::uint32_t hi = static_cast<std::uint32_t>(low >> 32) + sh * ml + sl * mh;
	const std::uint32_t lo = static_cast<std::uint32_t>(low) + static_cast<std::uint32_t>(RANDOM_ADD);
	if (lo < static_cast<std::uint32_t>(low))
		++hi;
	seed = static_cast<long_t>((static_cast<ulong_t>(hi & 0xffffu) << 32) | lo);
#else
	seed = static_cast<long_t>((seedBits * RANDOM_MUL + RANDOM_ADD) & RANDOM_AND);
#endif
	return JavaArithmetic::intFromBits(static_cast<uint_t>(static_cast<ulong_t>(seed) >> (48 - bits)));
}

void Random::advance(ulong_t mul, ulong_t add)
{
	seed = static_cast<long_t>((static_cast<ulong_t>(seed) * mul + add) & RANDOM_AND);
}

void Random::lcgJump(unsigned steps, ulong_t &mul, ulong_t &add)
{
	ulong_t a = 1ULL, c = 0ULL;
	for (unsigned i = 0; i < steps; ++i)
	{
		a = (a * RANDOM_MUL) & RANDOM_AND;
		c = (c * RANDOM_MUL + RANDOM_ADD) & RANDOM_AND;
	}
	mul = a;
	add = c;
}

bool Random::nextBoolean()
{
	return next(1) == 1;
}

int_t Random::nextInt()
{
	return next(32);
}

#if defined(DSI_PLATFORM)
namespace
{
// u % bound for 0 <= u < 2^31 and 0 < bound < 256, without a division: the
// ARM9 has no divide instruction, and the library routine behind `%` was a
// fifth of a glowstone cluster's generation (1500 nextInt(8)/nextInt(12)
// draws each) in an ARM-emulated profile. The quotient from the bound's
// reciprocal is the true one or one less, so the remainder needs at most one
// correction; each bound's reciprocal is worked out the first time it is used.
inline int_t dsiSmallModulo(int_t u, int_t bound)
{
	static std::uint32_t reciprocal[256];
	std::uint32_t inverse = reciprocal[bound];
	if (inverse == 0u)
	{
		inverse = 0xFFFFFFFFu / static_cast<std::uint32_t>(bound);
		reciprocal[bound] = inverse;
	}
	const std::uint32_t quotient = static_cast<std::uint32_t>(
		(static_cast<std::uint64_t>(static_cast<std::uint32_t>(u)) * inverse) >> 32);
	int_t remainder = u - static_cast<int_t>(quotient) * bound;
	if (remainder >= bound)
		remainder -= bound;
	return remainder;
}
}
#endif

int_t Random::nextInt(int_t bound)
{
	if (bound <= 0)
		throw std::invalid_argument("bound must be positive");

	const int_t m = bound - 1;
	int_t r = nextInline(31);
	if ((bound & m) == 0)
	{
		// next(31) is non-negative, so this multiplication/shift is defined and
		// matches java.util.Random exactly. Both operands fit 32 bits, so the
		// widening form lets the compiler use one 32x32->64 multiply.
		return static_cast<int_t>((static_cast<std::uint64_t>(static_cast<std::uint32_t>(bound)) *
		                           static_cast<std::uint32_t>(r)) >> 31);
	}

	for (;;)
	{
		const int_t u = r;
#if defined(DSI_PLATFORM)
		r = bound < 256 ? dsiSmallModulo(u, bound) : u % bound;
#else
		r = u % bound;
#endif

		// Java int arithmetic wraps modulo 2^32.  The source expression
		// `u - r + m < 0` relies on that overflow for the rejection test; signed
		// overflow would be undefined in C++.  Reproduce the Java sign bit
		// explicitly in uint32_t.
		const std::uint32_t wrapped = static_cast<std::uint32_t>(u)
		                            - static_cast<std::uint32_t>(r)
		                            + static_cast<std::uint32_t>(m);
		if ((wrapped & 0x80000000u) == 0)
			return r;

		r = next(31);
	}
}

long_t Random::nextLong()
{
	// Java performs two's-complement long arithmetic here.  Building the bit
	// pattern in uint64_t avoids left-shifting a negative signed value.
	const std::int32_t hiSigned = static_cast<std::int32_t>(next(32));
	const std::int32_t loSigned = static_cast<std::int32_t>(next(32));
	std::uint64_t bits = static_cast<std::uint64_t>(static_cast<std::uint32_t>(hiSigned)) << 32;
	bits += static_cast<std::uint64_t>(static_cast<std::int64_t>(loSigned));
	long_t result;
	static_assert(sizeof(result) == sizeof(bits), "Unexpected Java long size");
	std::memcpy(&result, &bits, sizeof(result));
	return result;
}

float Random::nextFloat()
{
#if defined(DSI_PLATFORM)
	return bitsToFloat(roundedFloatBits(static_cast<std::uint32_t>(next(24)), -24, false));
#else
	return next(24) / static_cast<float>(1LL << 24);
#endif
}

double Random::nextDouble()
{
	const long_t high = next(26);
	const long_t low = next(27);
	return ((high << 27) + low) / static_cast<double>(1LL << 53);
}

float Random::nextDoubleFloat()
{
	// Java nextDouble() constructs an exact 53-bit binary fraction. Convert that
	// integer directly to IEEE-754 binary32 with round-to-nearest-even so this is
	// bit-identical to static_cast<float>(nextDouble()) without executing any
	// double-precision arithmetic on low-console targets.
	const ulong_t high = static_cast<ulong_t>(static_cast<uint_t>(next(26)));
	const ulong_t low = static_cast<ulong_t>(static_cast<uint_t>(next(27)));
	const ulong_t fraction53 = (high << 27) | low;
	if (fraction53 == 0ULL)
		return 0.0f;

	const uint_t upper = static_cast<uint_t>(fraction53 >> 32);
	const uint_t lower = static_cast<uint_t>(fraction53);
	const int_t topBit = upper != 0u
		? 32 + highestSetBit32(upper)
		: highestSetBit32(lower);
	uint_t exponent = static_cast<uint_t>(topBit + 74);
	ulong_t significand;

	if (topBit <= 23)
	{
		significand = fraction53 << (23 - topBit);
	}
	else
	{
		const int_t shift = topBit - 23;
		significand = fraction53 >> shift;
		const ulong_t remainderMask = (1ULL << shift) - 1ULL;
		const ulong_t remainder = fraction53 & remainderMask;
		const ulong_t halfway = 1ULL << (shift - 1);
		if (remainder > halfway || (remainder == halfway && (significand & 1ULL) != 0ULL))
		{
			++significand;
			if (significand == (1ULL << 24))
			{
				significand >>= 1;
				++exponent;
			}
		}
	}

	const uint_t bits = (exponent << 23) |
		static_cast<uint_t>(significand & ((1ULL << 23) - 1ULL));
	float result;
	static_assert(sizeof(result) == sizeof(bits), "Unexpected float size");
	std::memcpy(&result, &bits, sizeof(result));
	return result;
}

int_t Random::nextInt5()
{
	// Exact specialization of nextInt(5). Keeping the divisor constant lets the
	// compiler replace the hot modulo/division with its constant-divisor form.
	int_t r = nextInline(31);
	for (;;)
	{
		const int_t u = r;
		r = u % 5;
		const std::uint32_t wrapped = static_cast<std::uint32_t>(u)
			- static_cast<std::uint32_t>(r) + 4u;
		if ((wrapped & 0x80000000u) == 0u)
			return r;
		r = nextInline(31);
	}
}

void Random::skipNextInt5(int_t count)
{
	// nextInt(5) rejects a draw u (31 bits) when u - u % 5 + 4 overflows,
	// i.e. u >= 2^31 - 3, and draws again; otherwise one step. 
	// The 48-bit step on two 32-bit halves (one widening multiply, as next()
	// does with PLATFORM_RANDOM_SPLIT_MULTIPLY): the 64 x 64 multiply per
	// draw was most of the BiomeReplace stage's ~31k skipped bedrock draws a
	// chunk. Same states, same rejections.
	const ulong_t start = static_cast<ulong_t>(seed);
	std::uint32_t sl = static_cast<std::uint32_t>(start);
	// The high word is kept unmasked between steps: bits 16..31 of it only
	// ever reach bits 48 and up of the next products (sh * ml), never the
	// low 16 bits the state is made of; masked once at the end.
	std::uint32_t sh = static_cast<std::uint32_t>(start >> 32);
	const std::uint32_t ml = static_cast<std::uint32_t>(RANDOM_MUL);
	const std::uint32_t mh = static_cast<std::uint32_t>(RANDOM_MUL >> 32);
	// One LCG step; true when its draw (state >> 17, 31 bits) is one nextInt(5)
	// rejects: draw >= 2^31 - 3, i.e. state bits 32..47 all ones and the low
	// word >= 0xFFFA0000 -- about once in 7 * 10^8 draws.
	auto step = [&sl, &sh, ml, mh]() __attribute__((always_inline)) -> bool
	{
		const std::uint64_t low = static_cast<std::uint64_t>(sl) * ml;
		std::uint32_t hi = static_cast<std::uint32_t>(low >> 32) + sh * ml + sl * mh;
		const std::uint32_t lo = static_cast<std::uint32_t>(low) + static_cast<std::uint32_t>(RANDOM_ADD);
		if (lo < static_cast<std::uint32_t>(low))
			++hi;
		sl = lo;
		sh = hi;
		return (hi & 0xffffu) == 0xffffu && lo >= 0xFFFA0000u;
	};
	while (count >= 2)
	{
		// A rejected draw is drawn again, as nextInt(5) does.
		while (step()) {}
		while (step()) {}
		count -= 2;
	}
	if (count > 0)
		while (step()) {}
	seed = static_cast<long_t>((static_cast<ulong_t>(sh & 0xffffu) << 32) | sl);
}

int_t Random::nextIntDifference(int_t bound)
{
	const int_t first = nextInt(bound);
	const int_t second = nextInt(bound);
	return JavaArithmetic::intSub(first, second);
}

int_t Random::nextIntOffset(int_t base, int_t bound)
{
	if (bound > 0 && (bound & (bound - 1)) == 0)
	{
		// nextInt(bound) for a power of two, twice, without the calls: the
		// same (bound * next(31)) >> 31 as nextInt().
		const std::uint64_t b = static_cast<std::uint32_t>(bound);
		const int_t first = static_cast<int_t>((b * static_cast<std::uint32_t>(nextInline(31))) >> 31);
		const int_t second = static_cast<int_t>((b * static_cast<std::uint32_t>(nextInline(31))) >> 31);
		return JavaArithmetic::intSub(JavaArithmetic::intAdd(base, first), second);
	}
	const int_t first = nextInt(bound);
	const int_t second = nextInt(bound);
	return JavaArithmetic::intSub(JavaArithmetic::intAdd(base, first), second);
}

int_t Random::nextIntSum(int_t bound)
{
	const int_t first = nextInt(bound);
	const int_t second = nextInt(bound);
	return JavaArithmetic::intAdd(first, second);
}

float Random::nextFloatDifference()
{
#if defined(DSI_PLATFORM)
	const std::int32_t a = next(24);
	const std::int32_t b = next(24);
	const std::int32_t d = a - b;
	return bitsToFloat(roundedFloatBits(static_cast<std::uint32_t>(d < 0 ? -d : d), -24, d < 0));
#else
	const float first = nextFloat();
	const float second = nextFloat();
	return first - second;
#endif
}

float Random::nextFloatProduct()
{
#if defined(DSI_PLATFORM)
	const std::uint64_t a = static_cast<std::uint32_t>(next(24));
	const std::uint64_t b = static_cast<std::uint32_t>(next(24));
	return bitsToFloat(roundedFloatBits(a * b, -48, false));
#else
	const float first = nextFloat();
	const float second = nextFloat();
	return first * second;
#endif
}

float Random::nextFloatProduct3()
{
#if defined(DSI_PLATFORM)
	const std::uint64_t a = static_cast<std::uint32_t>(next(24));
	const std::uint64_t b = static_cast<std::uint32_t>(next(24));
	const std::uint64_t c = static_cast<std::uint32_t>(next(24));
	// (a * b) rounded to a float, then that float times c, rounded again.
	std::uint32_t mantissa = 0u;
	const std::uint32_t first = roundedFloatBits(a * b, -48, false, &mantissa);
	if (mantissa == 0u)
		return 0.0f;
	const int exponent2 = static_cast<int>((first >> 23) & 0xFFu) - 127 - 23; // first = mantissa * 2^exponent2
	return bitsToFloat(roundedFloatBits(static_cast<std::uint64_t>(mantissa) * c, exponent2 - 24, false));
#else
	const float first = nextFloat();
	const float second = nextFloat();
	const float third = nextFloat();
	return (first * second) * third;
#endif
}

#if defined(DSI_PLATFORM)
float Random::nextFloatDifferenceTimesNextFloatPow2(int log2)
{
	const std::int32_t a = next(24);
	const std::int32_t b = next(24);
	const std::uint64_t c = static_cast<std::uint32_t>(next(24));
	const std::int32_t d = a - b;
	const std::uint64_t magnitude = static_cast<std::uint32_t>(d < 0 ? -d : d);
	return bitsToFloat(roundedFloatBits(magnitude * c, -48 + log2, d < 0));
}
#endif

float Random::nextFloatDifferenceTimesNextFloat()
{
#if defined(DSI_PLATFORM)
	const std::int32_t a = next(24);
	const std::int32_t b = next(24);
	const std::uint64_t c = static_cast<std::uint32_t>(next(24));
	const std::int32_t d = a - b;
	const std::uint64_t magnitude = static_cast<std::uint32_t>(d < 0 ? -d : d);
	return bitsToFloat(roundedFloatBits(magnitude * c, -48, d < 0));
#else
	const float first = nextFloat();
	const float second = nextFloat();
	const float third = nextFloat();
	return (first - second) * third;
#endif
}

double Random::nextDoubleDifference()
{
	const double first = nextDouble();
	const double second = nextDouble();
	return first - second;
}

// Matches java.util.Random.nextGaussian (polar form of Box-Muller).
double Random::nextGaussian()
{
	if (haveNextNextGaussian)
	{
		haveNextNextGaussian = false;
		return nextNextGaussian;
	}

	double v1, v2, s;
	do
	{
		v1 = 2.0 * nextDouble() - 1.0;
		v2 = 2.0 * nextDouble() - 1.0;
		s = v1 * v1 + v2 * v2;
	} while (s >= 1.0 || s == 0.0);

	double multiplier = JavaMath::sqrt(-2.0 * JavaMath::log(s) / s);
	nextNextGaussian = v2 * multiplier;
	haveNextNextGaussian = true;
	return v1 * multiplier;
}

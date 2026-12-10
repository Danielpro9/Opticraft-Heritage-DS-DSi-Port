#include "MathHelper.h"
#include "java/Math.h"
#include "java/Random.h"
#include "java/Arithmetic.h"
#include "platform/IntegerFloorDouble.h"
#include "platform/PlatformCompat.h"

#include <cmath>
#include <cstdint>
#if PLATFORM_DSI
#include <nds.h>
#include "dsi/world/DsiExactFloat.h"
#endif
#include <cstring>

// DSi only (PLATFORM_FAST_RODATA is a no-op everywhere else): sin()/cos()
// below are table lookups called from dozens of per-tick/per-frame sites
// (every rotation, every look-direction calc), and at the DSi's configured
// PLATFORM_SIN_TABLE_BITS=6 the whole table is 64 floats -- 256 bytes, a
// small enough slice of DTCM to be worth it for a table this hot.
PLATFORM_FAST_RODATA float MathHelper::SIN_TABLE[MathHelper::SIN_TABLE_SIZE];

namespace
{
#if !PLATFORM_PS2
	// Fast sqrt for every non-PS2 platform: sin()/cos() above already got a
	// lookup table (SIN_TABLE), but sqrt_float()/sqrt_double() below never got
	// an equivalent fast path and still fall through to JavaMath::sqrt() --
	// fdlibm's __ieee754_sqrt, a full software DOUBLE-precision Newton-Raphson
	// kernel with its own argument reduction, run through unconditionally on
	// every FPU-less console this table already covers (DSi has no FPU at
	// all; PS2 is excluded here because it already gets real hardware sqrt.s
	// via std::sqrt, see sqrt_float()/sqrt_double() below). Called from
	// dozens of per-tick/per-frame sites throughout the engine (movement
	// vector normalization every moving entity every tick, AI look/move
	// helpers, pathfinding edge costs, distance checks), the same shape of
	// "everywhere, every tick" cost this session's other soft-float fixes
	// (mesh repack, greedy mesh) targeted.
	//
	// This is the well-known fast inverse sqrt bit-hack (the "Quake" magic
	// constant, 0x5f3759df) refined with TWO Newton-Raphson iterations
	// instead of the classic single iteration: two iterations bring the
	// relative error down to a few ULPs (effectively indistinguishable from
	// a correctly-rounded result for any game-logic purpose -- distance
	// comparisons, movement normalization, animation), while the whole
	// computation is float multiplies and one integer subtract/shift, never
	// a library call and never a divide (soft-float divides cost more than
	// multiplies on top of already costing more than a libm call reads).
	// Guards non-positive input by returning 0.0f rather than propagating a
	// NaN/inf a real sqrt(negative) would -- every call site in this engine
	// takes the sqrt of a sum of squares (always >= 0 by construction), so
	// this only ever changes behavior for a value that floating-point error
	// pushed a hair below zero, where 0.0f is the safer answer regardless.
	inline float fastSqrtApprox(float x)
	{
		if (x <= 0.0f)
			return 0.0f;

		std::uint32_t bits;
		std::memcpy(&bits, &x, sizeof(bits));
		bits = 0x5f3759dfu - (bits >> 1);
		float y;
		std::memcpy(&y, &bits, sizeof(y));

		const float halfX = x * 0.5f;
		y = y * (1.5f - halfX * y * y);
		y = y * (1.5f - halfX * y * y);
		return x * y;
	}
#endif
}

namespace
{
	// Derived from the tuning macro rather than from MathHelper::SIN_TABLE_SIZE,
	// which is private to the class and not reachable from namespace scope.
	constexpr int_t SIN_ENTRIES = 1 << PLATFORM_SIN_TABLE_BITS;

	// Radians -> table index. Vanilla's literal is kept verbatim for the
	// 65536-entry table so a build at the default size stays bit-identical to
	// the original; any other size derives the same quantity, size / (2*pi).
	constexpr float SIN_TABLE_SCALE = SIN_ENTRIES == 0x10000
		? 10430.378f
		: (float)((double)SIN_ENTRIES / (3.1415926535897931 * 2.0));

	// Quarter turn, which is what turns the sine table into a cosine lookup.
	// 16384 at the vanilla size; exact at every power of two.
	constexpr float SIN_TABLE_QUARTER = (float)(SIN_ENTRIES / 4);
}

namespace
{
	// Reference copy for repairSinTable(), deliberately NOT
	// PLATFORM_FAST_RODATA: it must sit outside the DTCM a stack overflow
	// reaches, so it survives whatever corrupted SIN_TABLE. Zero-initialised
	// static storage, filled by initSinTable() below during this file's own
	// dynamic initialisation, so there is no init-order question.
	float s_sinTableReference[1 << PLATFORM_SIN_TABLE_BITS];
}

bool MathHelper::initSinTable()
{
	for (int_t i = 0; i < SIN_TABLE_SIZE; i++)
		SIN_TABLE[i] = (float)JavaMath::sin(((double)i * 3.1415926535897931 * 2.0) / (double)SIN_TABLE_SIZE);
	std::memcpy(s_sinTableReference, SIN_TABLE, sizeof(SIN_TABLE));
	return true;
}

int_t MathHelper::repairSinTable()
{
	// Compared against the reference copy, not recomputed: recomputing called
	// JavaMath::sin() (fdlibm, soft-float double on DSi) once per entry, and
	// the memtrend tick that runs this every 3 s went from never being logged
	// (under 20 ms) to averaging 50-57 ms in every real-hardware log since --
	// a periodic hitch of its own. memcmp first so the intact case is one pass
	// over 256 bytes; bit patterns, so a NaN written over an entry still
	// counts.
	if (std::memcmp(SIN_TABLE, s_sinTableReference, sizeof(SIN_TABLE)) == 0)
		return 0;
	int_t bad = 0;
	for (int_t i = 0; i < SIN_TABLE_SIZE; i++)
	{
		if (std::memcmp(&SIN_TABLE[i], &s_sinTableReference[i], sizeof(float)) != 0)
			++bad;
	}
	std::memcpy(SIN_TABLE, s_sinTableReference, sizeof(SIN_TABLE));
	return bad;
}

const void *MathHelper::sinTableAddress()
{
	return SIN_TABLE;
}

bool MathHelper::sinTableInitialized = MathHelper::initSinTable();

#if PLATFORM_SIN_TABLE_BITS != 16
namespace
{
	// Java's table holds (float)sin(i * 2pi / 65536) for i in [0, 65536). A
	// quarter of it reproduces all of it by symmetry -- checked against the
	// whole table: the only entry that does not follow is i = 32768, sin(pi),
	// which is 1.2246e-16 there instead of -0.0, kept on its own.
	float *g_javaSinQuarter = nullptr; // 16385 entries, i in [0, 16384]
	float g_javaSinPi = 0.0f;
	bool g_javaSinActive = false;

	// Out of line and out of the ITCM: sin()/cos() live there and only pay a
	// flag test for this (the ITCM had no room for three inlined copies).
	__attribute__((noinline)) float javaSinAt(int_t index)
	{
		index &= 0xffff;
		if (index == 0x8000)
			return g_javaSinPi;
		const int_t j = index & 0x3fff;
		switch (index >> 14)
		{
		case 0: return g_javaSinQuarter[j];
		case 1: return g_javaSinQuarter[0x4000 - j];
		case 2: return -g_javaSinQuarter[j];
		default: return -g_javaSinQuarter[0x4000 - j];
		}
	}
}

#if !defined(DSI_NTR_BUILD)
namespace
{
	// The quarter table as data (64 KB): computing it was 16385 soft-float
	// double sines, ~20M instructions on every Java world's loading screen.
	union JavaSinWord
	{
		std::uint32_t bits;
		float value;
	};
	const JavaSinWord kJavaSinQuarter[0x4001] = {
#include "JavaSinQuarterTable.inc"
	};
	static_assert(sizeof(JavaSinWord) == sizeof(float), "the table is read as floats");
}
#endif

void MathHelper::prepareJavaSinTable()
{
	if (g_javaSinQuarter != nullptr)
		return;
#if !defined(DSI_NTR_BUILD)
	g_javaSinQuarter = const_cast<float *>(&kJavaSinQuarter[0].value);
#else
	float *table = new float[0x4001];
	for (int_t i = 0; i <= 0x4000; ++i)
		table[i] = (float)JavaMath::sin(((double)i * 3.1415926535897931 * 2.0) / 65536.0);
	g_javaSinQuarter = table;
#endif
	g_javaSinPi = (float)JavaMath::sin(((double)0x8000 * 3.1415926535897931 * 2.0) / 65536.0);
}

void MathHelper::setJavaSinTable(bool on)
{
	if (on)
		prepareJavaSinTable();
	g_javaSinActive = on;
}

bool MathHelper::javaSinTableActive()
{
	return g_javaSinActive;
}
#else
void MathHelper::prepareJavaSinTable()
{
}

void MathHelper::setJavaSinTable(bool)
{
}

bool MathHelper::javaSinTableActive()
{
	return false;
}
#endif

// DSi only: these four are tiny (a table lookup; a bit-hack-plus-two-
// Newton-iterations sqrt), never inlined across translation units (every
// other .cpp calls them through the exported MathHelper:: symbol, paying a
// BL regardless), and each is called from "dozens of per-tick/per-frame
// sites" per fastSqrtApprox()'s own comment above. ITCM gives that BL a
// fixed-latency fetch instead of a main-RAM one on every one of those calls.
std::int32_t MathHelper::sinIndexQ16(int_t index)
{
	float f;
#if PLATFORM_SIN_TABLE_BITS != 16
	if (g_javaSinActive)
		f = javaSinAt(index);
	else
		f = SIN_TABLE[(index & 0xffff) >> (16 - PLATFORM_SIN_TABLE_BITS)];
#else
	f = SIN_TABLE[index & 0xffff];
#endif
	// |f| <= 1: Q16 = mantissa >> (134 - exponent), truncated toward zero
	// like a float-to-int conversion of f * 65536.
	std::uint32_t bits;
	std::memcpy(&bits, &f, 4);
	const int exponent = static_cast<int>((bits >> 23) & 0xff);
	const int shift = 134 - exponent;
	if (shift > 23 + 8 || exponent == 0)
		return 0;
	const std::uint32_t mantissa = (bits & 0x7fffffu) | 0x800000u;
	const std::int32_t magnitude = shift >= 0 ? static_cast<std::int32_t>(mantissa >> shift)
	                                          : static_cast<std::int32_t>(mantissa << -shift);
	return (bits >> 31) != 0 ? -magnitude : magnitude;
}

PLATFORM_FAST_CODE float MathHelper::sin(float f)
{
#if PLATFORM_SIN_TABLE_BITS != 16
	if (g_javaSinActive)
		return javaSinAt(JavaArithmetic::floatToInt(f * 10430.378f));
#endif
	return SIN_TABLE[JavaArithmetic::floatToInt(f * SIN_TABLE_SCALE) & SIN_TABLE_MASK];
}

PLATFORM_FAST_CODE float MathHelper::cos(float f)
{
#if PLATFORM_SIN_TABLE_BITS != 16
	if (g_javaSinActive)
		return javaSinAt(JavaArithmetic::floatToInt(f * 10430.378f + 16384.0f));
#endif
	return SIN_TABLE[JavaArithmetic::floatToInt(f * SIN_TABLE_SCALE + SIN_TABLE_QUARTER) & SIN_TABLE_MASK];
}

PLATFORM_FAST_CODE void MathHelper::sinCos(float f, float &sine, float &cosine)
{
#if PLATFORM_SIN_TABLE_BITS != 16
	if (g_javaSinActive)
	{
		sine = sin(f);
		cosine = cos(f);
		return;
	}
#endif
	const float index = f * SIN_TABLE_SCALE;
	sine = SIN_TABLE[JavaArithmetic::floatToInt(index) & SIN_TABLE_MASK];
	cosine = SIN_TABLE[JavaArithmetic::floatToInt(index + SIN_TABLE_QUARTER) & SIN_TABLE_MASK];
}

#if PLATFORM_DSI
namespace
{
// atan(i / 256) in degrees * 65536, i = 0..256 (one repeated entry at the end
// so the interpolation never reads past the table).
const std::int32_t kAtanDegTable[258] = {
	0, 14668, 29335, 44001, 58666, 73329, 87990, 102648,
	117304, 131955, 146603, 161246, 175884, 190517, 205144, 219765,
	234379, 248986, 263585, 278177, 292760, 307334, 321899, 336454,
	350999, 365534, 380058, 394570, 409070, 423558, 438034, 452496,
	466945, 481380, 495801, 510207, 524598, 538973, 553333, 567676,
	582003, 596312, 610605, 624879, 639135, 653372, 667591, 681790,
	695970, 710129, 724268, 738387, 752484, 766560, 780613, 794645,
	808654, 822641, 836604, 850544, 864460, 878352, 892219, 906062,
	919879, 933671, 947438, 961178, 974893, 988580, 1002241, 1015875,
	1029481, 1043060, 1056611, 1070133, 1083627, 1097092, 1110529, 1123936,
	1137313, 1150661, 1163979, 1177267, 1190524, 1203751, 1216947, 1230111,
	1243245, 1256347, 1269417, 1282455, 1295461, 1308435, 1321376, 1334285,
	1347161, 1360004, 1372813, 1385590, 1398332, 1411041, 1423717, 1436358,
	1448965, 1461538, 1474076, 1486580, 1499049, 1511483, 1523882, 1536246,
	1548575, 1560868, 1573127, 1585349, 1597536, 1609687, 1621803, 1633882,
	1645926, 1657933, 1669904, 1681839, 1693738, 1705600, 1717426, 1729215,
	1740967, 1752683, 1764362, 1776004, 1787610, 1799179, 1810710, 1822205,
	1833663, 1845084, 1856467, 1867814, 1879123, 1890396, 1901631, 1912829,
	1923990, 1935113, 1946200, 1957249, 1968261, 1979236, 1990173, 2001074,
	2011937, 2022763, 2033552, 2044303, 2055018, 2065695, 2076336, 2086939,
	2097505, 2108034, 2118526, 2128981, 2139399, 2149780, 2160125, 2170432,
	2180703, 2190937, 2201134, 2211295, 2221419, 2231507, 2241558, 2251572,
	2261551, 2271492, 2281398, 2291267, 2301101, 2310898, 2320659, 2330384,
	2340074, 2349727, 2359345, 2368927, 2378474, 2387985, 2397460, 2406901,
	2416306, 2425675, 2435010, 2444310, 2453574, 2462804, 2471999, 2481159,
	2490285, 2499376, 2508433, 2517455, 2526443, 2535397, 2544317, 2553203,
	2562055, 2570873, 2579658, 2588409, 2597126, 2605811, 2614461, 2623079,
	2631664, 2640215, 2648734, 2657220, 2665673, 2674093, 2682482, 2690837,
	2699161, 2707452, 2715711, 2723939, 2732134, 2740298, 2748430, 2756531,
	2764600, 2772638, 2780644, 2788620, 2796564, 2804478, 2812361, 2820213,
	2828035, 2835826, 2843587, 2851318, 2859019, 2866690, 2874330, 2881941,
	2889523, 2897075, 2904597, 2912090, 2919554, 2926989, 2934395, 2941772,
	2949120, 2949120,
};
}
#endif

float MathHelper::atan2Degrees(float y, float x)
{
#if PLATFORM_DSI
	std::uint32_t by, bx;
	std::memcpy(&by, &y, sizeof(by));
	std::memcpy(&bx, &x, sizeof(bx));
	const std::uint32_t ay = by & 0x7fffffffu;
	const std::uint32_t ax = bx & 0x7fffffffu;
	if (ay == 0u && ax == 0u)
		return 0.0f;
	// Magnitude bits of non-negative floats order like the values.
	const bool swapped = ay > ax;
	const std::uint32_t num = swapped ? ax : ay;
	const std::uint32_t den = swapped ? ay : ax;
	std::uint32_t t = 0; // num / den in 16.16, 0..65536
	const std::uint32_t en = num >> 23;
	if (en != 0u)
	{
		const std::uint32_t ed = den >> 23;
		const std::uint32_t mn = (num & 0x7fffffu) | 0x800000u;
		const std::uint32_t md = (den & 0x7fffffu) | 0x800000u;
		// 14 significant bits each: (mn / md) in 16.16 with the ARM9's divider.
		const std::uint32_t q = static_cast<std::uint32_t>(
			div32(static_cast<std::int32_t>((mn >> 9) << 16), static_cast<std::int32_t>(md >> 9)));
		const std::uint32_t shift = ed - en;
		t = shift >= 31u ? 0u : (q >> shift);
		if (t > 65536u)
			t = 65536u;
	}
	const std::uint32_t index = t >> 8;
	const std::int32_t frac = static_cast<std::int32_t>(t & 255u);
	const std::int32_t a0 = kAtanDegTable[index];
	const std::int32_t a1 = kAtanDegTable[index + 1];
	std::int32_t angle = a0 + (((a1 - a0) * frac) >> 8);
	if (swapped)
		angle = (90 << 16) - angle;
	if (bx >> 31)
		angle = (180 << 16) - angle;
	if (by >> 31)
		angle = -angle;
	return static_cast<float>(angle) * (1.0f / 65536.0f);
#else
	return std::atan2(y, x) * (180.0f / 3.1415927410125732f);
#endif
}

PLATFORM_FAST_CODE float MathHelper::sqrt_float(float f)
{
#if PLATFORM_PS2
	return std::sqrt(f);
#elif PLATFORM_DSI
	// The ARM9's integer square-root unit, through the correctly rounded
	// float square root already used by the cave generator: ~40 instructions
	// instead of the inverse-sqrt bit hack's two Newton steps (8 soft-float
	// multiplies and 3 adds, ~600 instructions). It runs for every pathfinding
	// edge, every look/move normalisation and distance check of every mob.
	if (f <= 0.0f)
		return 0.0f;
	return DsiExactFloat::sqrtPositive(f);
#else
	return fastSqrtApprox(f);
#endif
}

PLATFORM_FAST_CODE float MathHelper::sqrt_double(double d)
{
#if PLATFORM_PS2
	// The result is a float either way, so the only question is where the
	// rounding happens. JavaMath::sqrt is fdlibm's software double kernel, which
	// the R5900 has no hardware to shorten; narrowing first turns the whole call
	// into one sqrt.s. Rounding the argument before the root instead of the
	// result after it can move the answer by one float ulp, which is the same
	// class of trade the other PS2 float knobs accept.
	return std::sqrt((float)d);
#else
	// Same narrow-before-root reasoning as the PS2 branch above: the result
	// is a float either way, and fastSqrtApprox() only takes one.
#if PLATFORM_DSI
	const float narrowed = (float)d;
	return narrowed <= 0.0f ? 0.0f : DsiExactFloat::sqrtPositive(narrowed);
#else
	return fastSqrtApprox((float)d);
#endif
#endif
}

int_t MathHelper::floor_float(float f)
{
#if defined(DSI_PLATFORM)
	return JavaArithmetic::floorFloatBits(f);
#endif
	int_t i = JavaArithmetic::floatToInt(f);
	return f < (float)i ? JavaArithmetic::intSub(i, 1) : i;
}

int_t MathHelper::func_40346_b(double d)
{
	const int_t shifted = JavaArithmetic::doubleToInt(d + 1024.0);
	return JavaArithmetic::intSub(shifted, 1024);
}

// ARM: ~20 instructions with conditional execution, ~40 in Thumb-1.
PLATFORM_DSI_ARM_CODE int_t MathHelper::floor_double(double d)
{
#if PLATFORM_INTEGER_FLOOR_DOUBLE
	// Same value as the expression below, without the six libgcc calls a core
	// with no double-precision FPU needs to evaluate it. See
	// PS2_INTEGER_FLOOR_DOUBLE for the measurement and IntegerFloorDouble.h for
	// the equivalence.
	return platformIntegerFloorDouble(d);
#else
	int_t i = JavaArithmetic::doubleToInt(d);
	return d < (double)i ? JavaArithmetic::intSub(i, 1) : i;
#endif
}

long_t MathHelper::floor_double_long(double d)
{
	long_t i = JavaArithmetic::doubleToLong(d);
	return d < (double)i ? JavaArithmetic::longSub(i, 1LL) : i;
}

float MathHelper::abs(float f)
{
	return f >= 0.0f ? f : -f;
}

int_t MathHelper::clamp_int(int_t value, int_t minimum, int_t maximum)
{
	return value < minimum ? minimum : (value > maximum ? maximum : value);
}

double MathHelper::abs_max(double d, double d1)
{
	if (d < 0.0)
		d = -d;
	if (d1 < 0.0)
		d1 = -d1;
	return d > d1 ? d : d1;
}

float MathHelper::clamp_float(float value, float minimum, float maximum)
{
	if (value < minimum)
		return minimum;
	if (value > maximum)
		return maximum;
	return value;
}

int_t MathHelper::bucketInt(int_t i, int_t j)
{
	if (i < 0)
	{
		const int_t positive = JavaArithmetic::intSub(0, i);
		const int_t quotient = JavaArithmetic::intDiv(JavaArithmetic::intSub(positive, 1), j);
		return JavaArithmetic::intSub(JavaArithmetic::intSub(0, quotient), 1);
	}
	else
	{
		return JavaArithmetic::intDiv(i, j);
	}
}

bool MathHelper::stringNullOrLengthZero(const jstring &s)
{
	return s.isNull() || s.length() == 0;
}

int_t MathHelper::getRandomIntegerInRange(Random &random, int_t minimum, int_t maximum)
{
	if (minimum >= maximum)
		return minimum;
	const int_t range = JavaArithmetic::intAdd(JavaArithmetic::intSub(maximum, minimum), 1);
	return JavaArithmetic::intAdd(random.nextInt(range), minimum);
}

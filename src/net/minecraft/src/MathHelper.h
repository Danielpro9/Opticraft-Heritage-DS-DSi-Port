#pragma once

#include <cstdint>

#include "java/Type.h"
#include "java/String.h"
#include "platform/PlatformTuning.h"

class Random;

// net.minecraft.src.MathHelper
class MathHelper
{
public:
	MathHelper() = default;

	static float sin(float f);
	static float cos(float f);
	// sin(f) and cos(f) with the one table-index multiply they share.
	static void sinCos(float f, float &sine, float &cosine);
	static float sqrt_float(float f);
	// atan2(y, x) in degrees; on the DSi a table lookup with integer work instead
	// of fdlibm's soft-float kernel (~1000 instructions), good to ~0.004 degrees.
	static float atan2Degrees(float y, float x);
	static float sqrt_double(double d);
	static int_t floor_float(float f);
	static int_t func_40346_b(double d);
	static int_t floor_double(double d);
	static long_t floor_double_long(double d);
	static float abs(float f);
	static int_t clamp_int(int_t value, int_t minimum, int_t maximum);
	static double abs_max(double d, double d1);
	static float clamp_float(float value, float minimum, float maximum);
	static int_t bucketInt(int_t i, int_t j);
	static bool stringNullOrLengthZero(const jstring &s);
	static int_t getRandomIntegerInRange(Random &random, int_t minimum, int_t maximum);

	// Integrity check for SIN_TABLE: how many entries no longer hold what
	// initSinTable() wrote (0 when intact), and if any, rewrites the whole
	// table. On DSi the table sits in DTCM right below the ARM9 stack, which
	// one real-hardware session overflowed into -- see
	// ConnectedTextures::peekTerrainTextureId() and the memtrend line
	// (Minecraft.cpp) that calls this.
	static int_t repairSinTable();
	static const void *sinTableAddress();

	// Java worlds (WorldGenProfile::kJava): while one of their chunks is being
	// generated or populated, sin()/cos() answer with the values of Java's own
	// 65536-entry table, so caves, ravines and ore veins follow the same paths
	// as in Java 1.2.5. The table is a quarter wave (64 KB), built once by
	// prepareJavaSinTable(). No effect where SIN_TABLE already is Java's table.
	static void prepareJavaSinTable();
	static void setJavaSinTable(bool on);
	// Whether sin/cos currently answer from Java's table (setJavaSinTable()).
	static bool javaSinTableActive();
	// sin(index * 2pi / 65536) from the active table as a Q16 integer (the
	// table's float, converted exactly from its bits): for fixed-point code
	// that would otherwise pay a soft-float multiply and conversion per call.
	static std::int32_t sinIndexQ16(int_t index);

private:
	// Sized by PLATFORM_SIN_TABLE_BITS rather than vanilla's hardcoded 0x10000.
	// Normal desktop sets 16, which is the original 65536-entry table; low-end
	// profiles can shrink it through the platform tuning layer.
	static constexpr int_t SIN_TABLE_SIZE = 1 << PLATFORM_SIN_TABLE_BITS;
	static constexpr int_t SIN_TABLE_MASK = SIN_TABLE_SIZE - 1;

	static float SIN_TABLE[SIN_TABLE_SIZE];
	static bool initSinTable();
	static bool sinTableInitialized;
};

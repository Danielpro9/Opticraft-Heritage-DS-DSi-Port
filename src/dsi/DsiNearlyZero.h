#pragma once
#ifdef DSI_PLATFORM

#include <cstdint>
#include <cstring>

// |v| < 1/1024 from the bit pattern alone: a float or double comparison is a
// libgcc call on this FPU-less ARM9, and the "is this entity at rest" tests of
// EntityLiving/EntityItem make several per tick.
inline bool dsiNearlyZero(float v)
{
	std::uint32_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7FFFFFFFu) < 0x3A800000u; // 2^-10
}

// v == 0.0f (either sign) from the bit pattern.
inline bool dsiIsZero(float v)
{
	std::uint32_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return (bits << 1) == 0u;
}

inline bool dsiNearlyZero(double v)
{
	std::uint64_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7FFFFFFFFFFFFFFFull) < 0x3F50000000000000ull; // 2^-10
}

#endif // DSI_PLATFORM

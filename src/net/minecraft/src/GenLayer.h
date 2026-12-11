#pragma once

#include <array>
#include <memory>
#include <vector>

#include "java/Type.h"
#include "java/Arithmetic.h"
#include <cstdint>

class WorldType;

// net.minecraft.src.GenLayer
class GenLayer
{
public:
    using Ptr = std::shared_ptr<GenLayer>;
    using IntArray = std::vector<int_t>;

    explicit GenLayer(long_t seed);
    virtual ~GenLayer() = default;

    static std::array<Ptr, 3> func_48425_a(long_t worldSeed, WorldType *worldType);

    virtual void initWorldGenSeed(long_t worldSeed);
    // Lazy: the seed is only worked out when the cell draws a number (most
    // cells of a uniform area never do); same sequence when it does.
    void initChunkSeed(long_t x, long_t z)
    {
        pendingX = x;
        pendingZ = z;
        seedPending = true;
    }
    virtual IntArray &getInts(int_t x, int_t z, int_t width, int_t height) = 0;

protected:
#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)
    // Every layer but two draws with a constant bound: inlined, the bound's
    // reciprocal and 2^32 mod bound are compile-time constants (no lookup of
    // the out-of-line version's last-bound cache, no call, mixSeed inline).
    // The same arithmetic as nextIntSlow(), so the same numbers.
    __attribute__((always_inline)) inline int_t nextInt(int_t bound)
    {
        if (__builtin_constant_p(bound) && bound > 0 && bound < (1 << 24))
            return nextIntConst(bound);
        return nextIntSlow(bound);
    }
    __attribute__((always_inline)) inline int_t nextIntConst(int_t bound)
    {
        if (seedPending)
            computeChunkSeed();
        const long_t shifted = JavaArithmetic::longShr(chunkSeed, 24);
        int_t value;
        if ((bound & (bound - 1)) == 0)
        {
            value = static_cast<int_t>(static_cast<std::uint32_t>(static_cast<ulong_t>(shifted)) &
                                       static_cast<std::uint32_t>(bound - 1));
        }
        else
        {
            const std::uint32_t b = static_cast<std::uint32_t>(bound);
            const std::uint32_t pow32 = (0xFFFFFFFFu % b + 1u) % b;
            const std::uint32_t recip = 0xFFFFFFFFu / b;
            const bool negative = shifted < 0;
            const ulong_t magnitude = negative ? static_cast<ulong_t>(-shifted) : static_cast<ulong_t>(shifted);
            const std::uint32_t hi = static_cast<std::uint32_t>(magnitude >> 32);
            const std::uint32_t lo = static_cast<std::uint32_t>(magnitude);
            auto mod = [b, recip](std::uint32_t a) -> std::uint32_t
            {
                const std::uint32_t q = static_cast<std::uint32_t>((static_cast<std::uint64_t>(a) * recip) >> 32);
                std::uint32_t rem = a - q * b;
                if (rem >= b)
                    rem -= b;
                return rem;
            };
            const std::uint32_t loMod = mod(lo);
            const std::uint32_t r = hi != 0u ? mod(hi * pow32 + loMod) : loMod;
            value = static_cast<int_t>(negative && r != 0u ? b - r : r);
        }
        chunkSeed = mixSeedInline(chunkSeed, worldGenSeed);
        return value;
    }
    int_t nextIntSlow(int_t bound);
#else
    int_t nextInt(int_t bound);
#endif

    Ptr parent;

private:
    static long_t mixSeed(long_t seed, long_t addend);
    __attribute__((always_inline)) static inline long_t mixSeedInline(long_t seed, long_t addend)
    {
        const long_t multiplied = JavaArithmetic::longMul(seed, 6364136223846793005LL);
        const long_t factor = JavaArithmetic::longAdd(multiplied, 1442695040888963407LL);
        return JavaArithmetic::longAdd(JavaArithmetic::longMul(seed, factor), addend);
    }

    long_t worldGenSeed;
    long_t chunkSeed;
    long_t baseSeed;
    // mixSeed(worldGenSeed, 0): initChunkSeed()'s first step minus its x.
    long_t chunkSeedBase = 0;
    long_t pendingX = 0, pendingZ = 0;
    bool seedPending = false;
    void computeChunkSeed();
};

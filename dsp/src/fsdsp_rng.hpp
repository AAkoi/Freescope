#pragma once

/*
 * Deterministic random numbers for the signal models.  Two flavours:
 *   - gaussianFromKey(): random access by key (edge jitter per cycle index),
 *   - Rng: sequential xoshiro256** stream (noise per sample).
 * Same seed, same output on PC and on the Zynq target.
 */

#include "fsdsp_types.hpp"

#include <cmath>
#include <cstdint>

namespace freescope::dsp {

inline std::uint64_t splitMix64(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

/* Uniform in the open interval (0, 1). */
inline double unitFromBits(std::uint64_t bits)
{
    return (static_cast<double>(bits >> 12) + 0.5) * (1.0 / 4503599627370496.0);
}

inline double gaussianFromKey(std::uint64_t key)
{
    const double u1 = unitFromBits(splitMix64(key));
    const double u2 = unitFromBits(splitMix64(key ^ 0xD1B54A32D192ED03ull));
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(kTwoPi * u2);
}

class Rng {
public:
    explicit Rng(std::uint64_t seed = 1) { reseed(seed); }

    void reseed(std::uint64_t seed)
    {
        std::uint64_t x = seed;
        for(auto& word : state_) {
            x = splitMix64(x);
            word = x;
        }
        hasSpare_ = false;
    }

    std::uint64_t next()
    {
        const std::uint64_t result = rotl(state_[1] * 5u, 7) * 9u;
        const std::uint64_t t = state_[1] << 17;
        state_[2] ^= state_[0];
        state_[3] ^= state_[1];
        state_[1] ^= state_[2];
        state_[0] ^= state_[3];
        state_[2] ^= t;
        state_[3] = rotl(state_[3], 45);
        return result;
    }

    double uniform() { return unitFromBits(next()); }

    double gaussian()
    {
        if(hasSpare_) {
            hasSpare_ = false;
            return spare_;
        }
        const double radius = std::sqrt(-2.0 * std::log(uniform()));
        const double angle = kTwoPi * uniform();
        spare_ = radius * std::sin(angle);
        hasSpare_ = true;
        return radius * std::cos(angle);
    }

private:
    static std::uint64_t rotl(std::uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

    std::uint64_t state_[4] = {};
    double spare_ = 0.0;
    bool hasSpare_ = false;
};

} // namespace freescope::dsp

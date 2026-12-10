#pragma once

#include <openssl/bn.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <stdexcept>

namespace noise {

using BigInt = std::unique_ptr<BIGNUM, decltype(&BN_clear_free)>;

inline void check(int ok) {
    if (ok != 1) throw std::runtime_error("Discrete noise arithmetic failed");
}

inline BigInt integer(uint64_t value = 0) {
    static_assert(sizeof(BN_ULONG) >= sizeof(value), "The sampler requires 64-bit OpenSSL words");
    BigInt result(BN_new(), BN_clear_free);
    if (!result) throw std::runtime_error("Cannot allocate a discrete noise integer");
    check(BN_set_word(result.get(), value));
    return result;
}

// Flip a coin with probability exp(-numerator/denominator), CKS Algorithm 1.
inline bool bernoulliExp(const BIGNUM* numerator, const BIGNUM* denominator) {
    auto remaining = integer();
    auto bound = integer();
    auto draw = integer();
    if (!BN_copy(remaining.get(), numerator) || !BN_copy(bound.get(), denominator))
        throw std::runtime_error("Cannot copy a discrete noise integer");
    while (BN_cmp(remaining.get(), denominator) > 0) {
        if (!bernoulliExp(denominator, denominator)) return false;
        check(BN_sub(remaining.get(), remaining.get(), denominator));
    }
    bool accept = true;
    for (;;) {
        check(BN_priv_rand_range(draw.get(), bound.get()));
        if (BN_cmp(draw.get(), remaining.get()) >= 0) return accept;
        accept = !accept;
        check(BN_add(bound.get(), bound.get(), denominator));
    }
}

// Canonne, Kamath and Steinke, Algorithm 2, for a positive integer scale.
inline BigInt laplaceMagnitude(const BIGNUM* scale, bool& negative) {
    const auto one = integer(1);
    const auto two = integer(2);
    auto sign = integer();
    auto magnitude = integer();
    for (;;) {
        check(BN_priv_rand_range(magnitude.get(), scale));
        if (!bernoulliExp(magnitude.get(), scale)) continue;
        while (bernoulliExp(one.get(), one.get()))
            check(BN_add(magnitude.get(), magnitude.get(), scale));
        check(BN_priv_rand_range(sign.get(), two.get()));
        negative = BN_is_one(sign.get());
        if (!negative || !BN_is_zero(magnitude.get())) return magnitude;
    }
}

// Return the low 64 bits. Narrower release rings take the low bits of this word.
inline uint64_t discreteLaplaceWord(uint64_t scale) {
    if (!scale) throw std::invalid_argument("Expected positive discrete Laplace scale");
    bool negative;
    auto magnitude = laplaceMagnitude(integer(scale).get(), negative);
    if (BN_num_bits(magnitude.get()) > 64) check(BN_mask_bits(magnitude.get(), 64));
    const uint64_t word = BN_get_word(magnitude.get());
    return negative ? uint64_t(0) - word : word;
}

inline int64_t discreteGaussian(uint64_t sigma, int64_t limit) {
    if (sigma == 0 || limit < 1) throw std::invalid_argument("Invalid discrete Gaussian parameters");
    std::unique_ptr<BN_CTX, decltype(&BN_CTX_free)> context(BN_CTX_new(), BN_CTX_free);
    if (!context) throw std::runtime_error("Cannot allocate a discrete Gaussian context");
    const auto scale = integer(sigma);
    const auto cap = integer(limit);
    auto exponent = integer();
    auto denominator = integer();
    check(BN_sqr(denominator.get(), scale.get(), context.get()));
    check(BN_lshift1(denominator.get(), denominator.get()));
    // Algorithms 2 and 3 with t = sigma. The acceptance exponent is (|Y| - sigma)^2 / (2 sigma^2).
    for (;;) {
        bool negative;
        auto magnitude = laplaceMagnitude(scale.get(), negative);
        check(BN_sub(exponent.get(), magnitude.get(), scale.get()));
        check(BN_sqr(exponent.get(), exponent.get(), context.get()));
        if (!bernoulliExp(exponent.get(), denominator.get())) continue;
        const auto value = BN_cmp(magnitude.get(), cap.get()) > 0 ? limit : int64_t(BN_get_word(magnitude.get()));
        return negative ? -value : value;
    }
}

inline uint64_t gaussianSigma(int clients, uint64_t sensitivity) {
    uint64_t log2_upper = 0;
    for (int n = clients - 1; n > 0; n >>= 1) ++log2_upper;
    // zCDP conversion for epsilon = 1 and delta = 1/clients^2. ln(2) < 0.7.
    const auto target = (__uint128_t)sensitivity * sensitivity * (5 + 14 * log2_upper);
    uint64_t low = sensitivity, high = sensitivity * (5 + 14 * log2_upper);
    while (low < high) {
        const uint64_t sigma = low + (high - low) / 2;
        if ((__uint128_t)5 * sigma * sigma >= target) high = sigma;
        else low = sigma + 1;
    }
    return low;
}

// The existing workload circuits consume noise rounded and clamped to their wire widths.
template<typename Random>
int biasedGumbel(Random& rng, int width, double epsilon = 1.0) {
    std::uniform_real_distribution<double> u01(1e-12, 1.0);
    const double noise = -2.0 * std::log(-std::log(u01(rng))) / epsilon;
    const int bias = 1 << (width - 1);
    return static_cast<int>(std::clamp(std::round(noise + bias), 0.0, double((1 << width) - 1)));
}

template<typename Random>
int roundedLaplace(Random& rng, int width, double rate) {
    std::exponential_distribution<double> magnitude(rate);
    std::uniform_int_distribution<int> sign(0, 1);
    const double noise = (sign(rng) ? 1.0 : -1.0) * magnitude(rng);
    const int half_range = 1 << (width - 1);
    return static_cast<int>(std::clamp(std::round(noise), double(-half_range), double(half_range - 1)));
}

} // namespace noise

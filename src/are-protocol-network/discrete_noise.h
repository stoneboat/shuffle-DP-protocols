#pragma once

#include <openssl/bn.h>
#include <cstdint>
#include <memory>
#include <stdexcept>

namespace discrete_noise {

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

// Canonne, Kamath and Steinke, Algorithm 1.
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
inline uint64_t laplaceWord(uint64_t scale) {
    if (!scale) throw std::invalid_argument("Expected positive discrete Laplace scale");
    bool negative;
    auto magnitude = laplaceMagnitude(integer(scale).get(), negative);
    if (BN_num_bits(magnitude.get()) > 64) check(BN_mask_bits(magnitude.get(), 64));
    const uint64_t word = BN_get_word(magnitude.get());
    return negative ? uint64_t(0) - word : word;
}

}

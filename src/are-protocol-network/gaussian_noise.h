#pragma once

#include "net_serialize.h"
#include <openssl/bn.h>
#include <memory>

namespace gaussian_noise {

using BigInt = std::unique_ptr<BIGNUM, decltype(&BN_clear_free)>;

inline void check(int ok) {
    if (ok != 1) throw std::runtime_error("Discrete Gaussian arithmetic failed");
}

inline BigInt integer(uint64_t value = 0) {
    static_assert(sizeof(BN_ULONG) >= sizeof(value), "The sampler requires 64-bit OpenSSL words");
    BigInt result(BN_new(), BN_clear_free);
    if (!result) throw std::runtime_error("Cannot allocate a discrete Gaussian integer");
    check(BN_set_word(result.get(), value));
    return result;
}

// Canonne, Kamath and Steinke, Algorithm 1.
inline bool bernoulliExp(const BIGNUM* numerator, const BIGNUM* denominator) {
    auto remaining = integer();
    auto bound = integer();
    auto draw = integer();
    if (!BN_copy(remaining.get(), numerator) || !BN_copy(bound.get(), denominator))
        throw std::runtime_error("Cannot copy a discrete Gaussian integer");
    while (BN_cmp(remaining.get(), denominator) > 0) {
        if (!bernoulliExp(denominator, denominator)) return false;
        check(BN_sub(remaining.get(), remaining.get(), denominator));
    }
    bool accept = true;
    for (;;) {
        check(BN_rand_range(draw.get(), bound.get()));
        if (BN_cmp(draw.get(), remaining.get()) >= 0) return accept;
        accept = !accept;
        check(BN_add(bound.get(), bound.get(), denominator));
    }
}

inline int64_t sample(uint64_t sigma, int64_t limit) {
    if (sigma == 0 || limit < 1) throw std::invalid_argument("Invalid discrete Gaussian parameters");
    std::unique_ptr<BN_CTX, decltype(&BN_CTX_free)> context(BN_CTX_new(), BN_CTX_free);
    if (!context) throw std::runtime_error("Cannot allocate a discrete Gaussian context");
    const auto scale = integer(sigma);
    const auto one = integer(1);
    const auto two = integer(2);
    const auto cap = integer(limit);
    auto offset = integer();
    auto magnitude = integer();
    auto exponent = integer();
    auto denominator = integer();
    check(BN_sqr(denominator.get(), scale.get(), context.get()));
    check(BN_lshift1(denominator.get(), denominator.get()));
    // Algorithms 2 and 3 with t = sigma. The acceptance exponent is (|Y| - sigma)^2 / (2 sigma^2).
    for (;;) {
        check(BN_rand_range(offset.get(), scale.get()));
        if (!bernoulliExp(offset.get(), scale.get())) continue;
        check(BN_copy(magnitude.get(), offset.get()) != nullptr);
        while (bernoulliExp(one.get(), one.get()))
            check(BN_add(magnitude.get(), magnitude.get(), scale.get()));
        check(BN_rand_range(offset.get(), two.get()));
        const bool negative = BN_is_one(offset.get());
        if (negative && BN_is_zero(magnitude.get())) continue;
        check(BN_sub(exponent.get(), magnitude.get(), scale.get()));
        check(BN_sqr(exponent.get(), exponent.get(), context.get()));
        if (!bernoulliExp(exponent.get(), denominator.get())) continue;
        const auto value = BN_cmp(magnitude.get(), cap.get()) > 0 ? limit : int64_t(BN_get_word(magnitude.get()));
        return negative ? -value : value;
    }
}

inline uint64_t calibrate(int clients, uint64_t sensitivity) {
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

inline void supplyInput(const std::filesystem::path& public_setup, const PartitionInfo& pi, std::string& bits) {
    const auto path = public_setup / "gaussian.txt";
    if (!std::filesystem::exists(path)) return;
    std::ifstream file(path);
    int owner, first_noise_wire;
    int64_t limit;
    uint64_t sigma;
    if (!(file >> owner >> first_noise_wire >> limit >> sigma) ||
        owner < 0 || owner >= pi.num_clients || first_noise_wire < 1 || limit < 1 || sigma == 0)
        throw std::runtime_error("Invalid Gaussian setup");
    const int constant_wire = pi.total_inputs - 1;
    const int noise_width = constant_wire - first_noise_wire;
    if (noise_width < 2 || noise_width > 62 || limit >= (int64_t(1) << (noise_width - 1)))
        throw std::runtime_error("Gaussian noise does not fit the circuit's input wires");
    const auto first_noise = std::lower_bound(pi.owned_inputs.begin(), pi.owned_inputs.end(), first_noise_wire);
    const auto constant = std::lower_bound(first_noise, pi.owned_inputs.end(), constant_wire);
    const int owned_noise = int(constant - first_noise);
    if (bits.size() != size_t(first_noise - pi.owned_inputs.begin()) ||
        bits.find_first_not_of("01") != std::string::npos ||
        owned_noise != (pi.client_id == owner ? noise_width : 0))
        throw std::invalid_argument("Gaussian input must supply exactly the client's data bits");
    if (pi.client_id == owner) {
        const auto noise = uint64_t(sample(sigma, limit));
        for (int i = 0; i < noise_width; ++i) bits.push_back('0' + ((noise >> i) & 1));
    }
    if (constant != pi.owned_inputs.end()) bits.push_back('1');
}

} // namespace gaussian_noise

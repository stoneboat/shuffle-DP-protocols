#pragma once

#include "net_serialize.h"
#include <array>
#include <sodium.h>

// HIKR, section 5.1.3. Each of two independent Rabin OTs carries a
// random GT element. Only the sender supplies the two public ciphertexts.
namespace whole_label {

template<size_t N> using Bytes = std::array<unsigned char, N>;
using Label = Bytes<16>;
using Boundary = Bytes<32>;
using Encoding = std::array<EncodedData, 2>;
constexpr size_t check_bytes = 16;
template<size_t N> using Ciphertexts = std::array<Bytes<N + check_bytes>, 2>;

inline Label bytes(emp::block value) {
    Label label;
    std::memcpy(label.data(), &value, label.size());
    return label;
}

inline Boundary concatenate(emp::block first, emp::block second) {
    Boundary pair;
    std::memcpy(pair.data(), &first, sizeof(first));
    std::memcpy(pair.data() + sizeof(first), &second, sizeof(second));
    return pair;
}

inline Boundary xorMask(Boundary value, const Boundary& mask) {
    for (size_t i = 0; i < value.size(); ++i) value[i] ^= mask[i];
    return value;
}

// Experimental instantiation of E(u) in the random-oracle model. The
// public slot is independent of the sender's secret branch permutation.
template<size_t N>
Bytes<N + check_bytes> derive(const GT& u, uint64_t tag, unsigned char slot) {
    static_assert(N == 16 || N == 32);
    constexpr char domain[] = "ARE-HIKR-v1";
    Bytes<sizeof(domain) + 2 + sizeof(tag) + GT_SERIAL_SIZE> context{};
    auto cursor = std::copy_n(domain, sizeof(domain), context.begin());
    *cursor++ = N;
    *cursor++ = slot;
    for (size_t i = 0; i < sizeof(tag); ++i) *cursor++ = static_cast<unsigned char>(tag >> (8 * i));
    if (u.serialize(&*cursor, GT_SERIAL_SIZE) != GT_SERIAL_SIZE)
        throw std::runtime_error("Cannot serialize OT group element");
    Bytes<N + check_bytes> pad;
    if (crypto_generichash(pad.data(), pad.size(), context.data(), context.size(), nullptr, 0) != 0)
        throw std::runtime_error("Cannot derive OT pad");
    sodium_memzero(context.data(), context.size());
    return pad;
}

template<size_t N>
Encoding encodeSender(const RabinOTARE& ot, const std::array<Bytes<N>, 2>& messages,
                      uint64_t tag, Ciphertexts<N>& encrypted) {
    unsigned char order;
    fillAREPrivateBytes(&order, 1);
    Encoding enc;
    for (unsigned char slot = 0; slot < 2; ++slot) {
        const int branch = slot ^ (order & 1);
        const auto secret = sampleAREScalar();
        enc[slot] = ot.EncodeSenderExponent(branch, secret);
        GT u;
        GT::pow(u, ot.getParams().gT, secret);
        encrypted[slot] = derive<N>(u, tag, slot);
        // The last 16 bytes encode the zero suffix used to recognize a match.
        for (size_t j = 0; j < N; ++j) encrypted[slot][j] ^= messages[branch][j];
    }
    return enc;
}

inline Encoding encodeReceiver(const RabinOTARE& ot, int bit) {
    return {ot.Encode(1, {bit}), ot.Encode(1, {bit})};
}

template<size_t N>
Bytes<N> decode(const Encoding& sum, const Ciphertexts<N>& encrypted, uint64_t tag) {
    Bytes<N> result{};
    int matches = 0;
    for (unsigned char slot = 0; slot < 2; ++slot) {
        auto pad = derive<N>(RabinOTARE::DecodeElement(sum[slot]), tag, slot);
        if (sodium_memcmp(pad.data() + N, encrypted[slot].data() + N, check_bytes) == 0) {
            ++matches;
            for (size_t j = 0; j < N; ++j) result[j] = encrypted[slot][j] ^ pad[j];
        }
        sodium_memzero(pad.data(), pad.size());
    }
    if (matches != 1) throw std::runtime_error("Expected one matching whole-label OT branch");
    return result;
}

} // namespace whole_label

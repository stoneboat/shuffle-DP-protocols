#pragma once

#include <emp-tool/emp-tool.h>
#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <stdexcept>
#include <vector>

inline emp::BristolFormat* buildDistinctBytePresence(int clients, int noise_bits) {
    if (clients < 2 || (clients & (clients - 1)) != 0 || noise_bits < 1)
        throw std::invalid_argument("Expected a power-of-two client count and signed distinct noise");
    int count_width = 1;
    for (int terms = clients - 1; terms > 1; terms = (terms + 1) / 2) ++count_width;
    if (int64_t(clients) * 8 + noise_bits >= INT_MAX)
        throw std::invalid_argument("Distinct circuit exceeds Bristol input index range");
    const int width = std::max(count_width, noise_bits) + 1;

    const int noise_base = clients * 8;
    const int inputs = noise_base + noise_bits;
    int next = inputs;
    std::vector<int> gates;
    auto gate = [&](int a, int b, int type) {
        if (next == INT_MAX || gates.size() > INT_MAX - 4)
            throw std::length_error("Distinct circuit exceeds Bristol gate index range");
        const int out = next++;
        gates.insert(gates.end(), {a, b, out, type});
        return out;
    };
    auto invert = [&](int a) { return gate(a, a, NOT_GATE); };
    const int zero = gate(0, 0, XOR_GATE);
    int borrow = invert(zero);
    std::vector<int> sum(width);
    for (size_t b = 0; b < sum.size(); ++b) {
        const int z = noise_base + std::min(int(b), noise_bits - 1);
        sum[b] = gate(z, borrow, XOR_GATE);
        if (b + 1 < sum.size()) borrow = gate(invert(z), borrow, AND_GATE);
    }

    constexpr int group_bits = 5;
    constexpr int group_size = 1 << group_bits;
    for (int base = 0; base < 256; base += group_size) {
        std::array<int, group_size> absent{};
        for (int i = 0; i < clients; ++i) {
            const int input = i * 8;
            auto literal = [&](int b) {
                return (base & (1 << b)) ? input + b : invert(input + b);
            };
            int prefix = literal(group_bits);
            for (int b = group_bits + 1; b < 8; ++b)
                prefix = gate(prefix, literal(b), AND_GATE);
            auto visit = [&](auto& self, int b, int bucket, int match) -> void {
                if (b < 0) {
                    const int miss = invert(match);
                    absent[bucket] = i == 0 ? miss : gate(absent[bucket], miss, AND_GATE);
                    return;
                }
                const int high = gate(match, input + b, AND_GATE);
                self(self, b - 1, bucket, gate(match, high, XOR_GATE));
                self(self, b - 1, bucket + (1 << b), high);
            };
            visit(visit, group_bits - 1, 0, prefix);
        }
        for (int missing : absent) {
            int carry = invert(missing);
            for (size_t b = 0; b < sum.size(); ++b) {
                const int previous = sum[b];
                sum[b] = gate(previous, carry, XOR_GATE);
                if (b + 1 < sum.size()) carry = gate(previous, carry, AND_GATE);
            }
        }
    }
    for (int wire : sum) gate(wire, zero, XOR_GATE);
    return new emp::BristolFormat(gates.size() / 4, next, inputs, 0, sum.size(), gates.data());
}

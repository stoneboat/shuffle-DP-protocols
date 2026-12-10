#pragma once

#include "lcb_increments.h"
#include <numeric>

namespace lcb {

inline emp::BristolFormat* buildNodeCircuit(const Layout& layout) {
    const int inputs = layout.dataBits() + layout.values * layout.noise_width;
    int next_wire = inputs;
    std::vector<int> gates;
    auto emit = [&](int a, int b, int dest, int type) {
        if (gates.size() > INT_MAX - 4 || int64_t(inputs) + int64_t(gates.size() / 4) + 1 >= INT_MAX) throw std::length_error("LCB circuit exceeds Bristol gate index range");
        gates.insert(gates.end(), {a, b, dest, type});
    };
    auto gate = [&](int a, int b, int type) {
        const int dest = next_wire++;
        emit(a, b, dest, type);
        return dest;
    };
    auto add = [&](const std::vector<int>& a, const std::vector<int>& b, bool keep_carry) {
        std::vector<int> sum;
        sum.reserve(b.size() + keep_carry);
        sum.push_back(gate(a[0], b[0], XOR_GATE));
        int carry = gate(a[0], b[0], AND_GATE);
        for (size_t bit = 1; bit < a.size(); ++bit) {
            const int partial = gate(a[bit], b[bit], XOR_GATE);
            sum.push_back(gate(partial, carry, XOR_GATE));
            const int generate = gate(a[bit], b[bit], AND_GATE);
            const int propagate = gate(partial, carry, AND_GATE);
            carry = gate(generate, propagate, XOR_GATE);
        }
        for (size_t bit = a.size(); bit < b.size(); ++bit) {
            sum.push_back(gate(b[bit], carry, XOR_GATE));
            if (bit + 1 < b.size() || keep_carry) carry = gate(b[bit], carry, AND_GATE);
        }
        if (keep_carry) sum.push_back(carry);
        return sum;
    };

    std::vector<std::vector<int>> sums(layout.values);
    std::vector<size_t> outputs;
    for (int t = 1; t <= layout.rounds; ++t) {
        for (int c = 0; c < layout.coordinates; ++c) {
            const int index = (t - 1) * layout.coordinates + c;
            const int data = index * layout.width;
            auto& sum = sums[index];
            sum.resize(layout.width);
            std::iota(sum.begin(), sum.end(), data);
            for (int span = 1; span < (t & -t); span *= 2)
                sum = add(sum, sums[index - span * layout.coordinates], true);

            std::vector<int> noise(layout.noise_width);
            std::iota(noise.begin(), noise.end(), layout.dataBits() + index * layout.noise_width);
            if (!layout.modular) noise.resize(sum.size() + 2, noise.back());
            const auto noisy = add(sum, noise, false);
            const int zero = gate(data, data, XOR_GATE);
            for (int bit = 0; bit < layout.prefix_width; ++bit) {
                outputs.push_back(gates.size() + 2);
                emit(noisy[std::min(bit, int(noisy.size()) - 1)], zero, -1, XOR_GATE);
            }
        }
    }
    for (size_t dest : outputs) gates[dest] = next_wire++;
    return new emp::BristolFormat(gates.size() / 4, next_wire, inputs, 0, outputs.size(), gates.data());
}

inline std::string prefixesFromNodes(const Layout& layout, std::string_view nodes) {
    const int width = layout.prefix_width;
    if (nodes.size() != size_t(layout.values) * width)
        throw std::runtime_error("Incorrect number of LCB node output bits");
    std::string prefixes;
    prefixes.reserve(nodes.size());
    for (int t = 1; t <= layout.rounds; ++t) {
        const int parent = t & (t - 1);
        for (int c = 0; c < layout.coordinates; ++c) {
            const int index = (t - 1) * layout.coordinates + c;
            uint64_t value = readSigned(nodes, size_t(index) * width, width);
            if (parent) {
                const int earlier = (parent - 1) * layout.coordinates + c;
                value += readSigned(prefixes, size_t(earlier) * width, width);
            }
            appendBits(prefixes, value, width);
        }
    }
    return prefixes;
}

}

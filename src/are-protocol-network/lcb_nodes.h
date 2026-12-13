#pragma once

#include <emp-tool/emp-tool.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace lcb {

inline int bitLength(int n) {
    int bits = 0;
    for (; n; n /= 2) ++bits;
    return bits;
}

struct Layout {
    int rounds, dimension, width, noise_width;
    int coordinates, values, prefix_width;

    Layout(int rounds, int dimension, int width, int node_noise_width)
        : rounds(rounds), dimension(dimension), width(width),
          noise_width(node_noise_width) {
        if (rounds < 1 || dimension < 1 || width < 1 || width > 30 || noise_width < width || noise_width > 64)
            throw std::invalid_argument("Invalid LCB dimensions");
        const int64_t count = int64_t(dimension) * (int64_t(dimension) + 1);
        if (noise_width < width + bitLength(rounds) - 1)
            throw std::invalid_argument("LCB word is too narrow for the interval adder");
        prefix_width = noise_width;
        if (count * rounds > INT_MAX / (width + noise_width))
            throw std::invalid_argument("LCB circuit exceeds Bristol input index range");
        coordinates = static_cast<int>(count);
        values = rounds * coordinates;
    }

    uint64_t sensitivity() const {
        return uint64_t(bitLength(rounds)) * coordinates * ((uint64_t(1) << width) - 1);
    }

    static Layout forRelease(int rounds, int dimension, int width) {
        const Layout shape(rounds, dimension, width, 64);
        const auto scale = shape.sensitivity();
        // ln(2) < 7/10 and ln(4/3) < 3/10 in the 2^-40 prefix wrap bound.
        const int exponent = 7 * (41 + bitLength(shape.values)) + 3 * bitLength(rounds);
        const auto tail = (2 * __uint128_t(scale) * exponent + 9) / 10;
        auto limit = uint64_t(rounds) * ((uint64_t(1) << width) - 1) + tail;
        int bits = 1;
        for (; limit; limit >>= 1) ++bits;
        return Layout(rounds, dimension, width, bits);
    }

    int dataBits() const { return values * width; }
};

inline std::optional<Layout> readLayout(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return std::nullopt;
    std::ifstream file(path);
    int rounds, dimension, width, noise_width;
    if (!(file >> rounds >> dimension >> width >> noise_width))
        throw std::runtime_error("Invalid LCB layout in " + path.string());
    return Layout(rounds, dimension, width, noise_width);
}

inline int64_t readSigned(std::string_view bits, size_t start, int width) {
    int64_t value = -(bits[start + width - 1] - '0');
    for (int b = width - 2; b >= 0; --b)
        value = 2 * value + (bits[start + b] - '0');
    return value;
}

inline void appendBits(std::string& bits, uint64_t value, int width) {
    for (int b = 0; b < width; ++b)
        bits.push_back('0' + ((static_cast<uint64_t>(value) >> b) & 1));
}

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

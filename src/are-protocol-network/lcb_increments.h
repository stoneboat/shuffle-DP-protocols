#pragma once

#include <emp-tool/emp-tool.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
    bool modular;
    int coordinates, values, delta_width, increment_width, prefix_width;

    Layout(int rounds, int dimension, int width, int node_noise_width = 0)
        : rounds(rounds), dimension(dimension), width(width),
          noise_width(node_noise_width ? node_noise_width : width), modular(node_noise_width != 0) {
        if (rounds < 1 || dimension < 1 || width < 1 || width > 30 || noise_width < width || noise_width > 64)
            throw std::invalid_argument("Invalid LCB dimensions");
        const int64_t count = int64_t(dimension) * (int64_t(dimension) + 1);
        delta_width = width + bitLength(bitLength(rounds) - 1);
        increment_width = std::max(width + 1, delta_width) + 1;
        if (modular && noise_width < width + bitLength(rounds) - 1)
            throw std::invalid_argument("LCB word is too narrow for the interval adder");
        prefix_width = modular ? noise_width : width + bitLength(rounds - 1) + 2;
        const int gates_per_value = 2 + 5 * (width - 1) + 2 * (increment_width - width) - 1;
        if (count > INT_MAX / rounds || count * rounds > INT_MAX / (4 * gates_per_value))
            throw std::invalid_argument("LCB circuit exceeds Bristol gate index range");
        if (count * rounds > INT_MAX / (width + noise_width))
            throw std::invalid_argument("LCB circuit exceeds Bristol input index range");
        coordinates = static_cast<int>(count);
        values = rounds * coordinates;
    }

    uint64_t sensitivity() const {
        return uint64_t(bitLength(rounds)) * coordinates * ((uint64_t(1) << width) - 1);
    }

    static Layout forRelease(int rounds, int dimension, int width) {
        const Layout shape(rounds, dimension, width);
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
    int inputBits() const { return values * (width + delta_width); }
};

inline std::optional<Layout> readLayout(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return std::nullopt;
    std::ifstream file(path);
    int rounds, dimension, width;
    if (!(file >> rounds >> dimension >> width))
        throw std::runtime_error("Invalid LCB layout in " + path.string());
    file >> std::ws;
    int noise_width = 0;
    if (!file.eof() && !(file >> noise_width)) throw std::runtime_error("Invalid LCB noise width");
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

inline void encodeNodeNoise(const Layout& layout, std::string& owner_bits) {
    if (owner_bits.size() < static_cast<size_t>(layout.dataBits()))
        throw std::invalid_argument("Missing LCB node noise");
    const size_t start = owner_bits.size() - layout.dataBits();
    std::string encoded(owner_bits, 0, start);
    encoded.reserve(start + layout.values * layout.delta_width);
    auto nodeNoise = [&](int node, int coordinate) {
        const int index = (node - 1) * layout.coordinates + coordinate;
        return readSigned(owner_bits, start + index * layout.width, layout.width);
    };
    for (int t = 1; t <= layout.rounds; ++t) {
        const int parent = t & (t - 1);
        for (int c = 0; c < layout.coordinates; ++c) {
            int64_t delta = nodeNoise(t, c);
            for (int node = t - 1; node > parent; node &= node - 1)
                delta -= nodeNoise(node, c);
            appendBits(encoded, delta, layout.delta_width);
        }
    }
    owner_bits.swap(encoded);
}

inline std::string decodePrefixes(const Layout& layout, std::string_view increments) {
    if (increments.size() != static_cast<size_t>(layout.values * layout.increment_width))
        throw std::runtime_error("Incorrect number of LCB output bits");
    std::vector<int64_t> totals(layout.coordinates);
    std::string prefixes;
    prefixes.reserve(layout.values * layout.prefix_width);
    for (int i = 0; i < layout.values; ++i) {
        auto& total = totals[i % layout.coordinates];
        total += readSigned(increments, i * layout.increment_width, layout.increment_width);
        appendBits(prefixes, total, layout.prefix_width);
    }
    return prefixes;
}

inline emp::BristolFormat* buildCircuit(const Layout& layout) {
    int next_wire = layout.inputBits();
    std::vector<int> gates;
    std::vector<size_t> outputs;
    auto gate = [&](int a, int b, int type) {
        const int out = next_wire++;
        gates.insert(gates.end(), {a, b, out, type});
        return out;
    };
    auto outputXor = [&](int a, int b) {
        outputs.push_back(gates.size() + 2);
        gates.insert(gates.end(), {a, b, -1, XOR_GATE});
    };
    for (int i = 0; i < layout.values; ++i) {
        const int data = i * layout.width;
        const int noise = layout.dataBits() + i * layout.delta_width;
        outputXor(data, noise);
        int carry = gate(data, noise, AND_GATE);
        for (int bit = 1; bit < layout.increment_width; ++bit) {
            const int z = noise + std::min(bit, layout.delta_width - 1);
            if (bit < layout.width) {
                const int x = data + bit;
                const int partial = gate(x, z, XOR_GATE);
                outputXor(partial, carry);
                const int generate = gate(x, z, AND_GATE);
                const int propagate = gate(partial, carry, AND_GATE);
                carry = gate(generate, propagate, XOR_GATE);
            } else {
                outputXor(z, carry);
                if (bit + 1 < layout.increment_width)
                    carry = gate(z, carry, AND_GATE);
            }
        }
    }
    for (const size_t dest : outputs) gates[dest] = next_wire++;
    return new emp::BristolFormat(gates.size() / 4, next_wire, layout.inputBits(), 0,
                                  outputs.size(), gates.data());
}

}

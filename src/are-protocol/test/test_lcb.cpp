#include "gc_protocol.h"
#include "lcb_nodes.h"
#include <iostream>
#include <memory>
#include <random>

static std::string evaluate(const emp::BristolFormat& circuit, const std::string& bits) {
    std::vector<int> input;
    for (char bit : bits) input.push_back(bit - '0');
    const auto wires = boolEvalAllWires(&circuit, input);
    std::string result;
    for (int w = circuit.num_wire - circuit.n3; w < circuit.num_wire; ++w)
        result.push_back('0' + wires[w]);
    return result;
}

static void check(int rounds, int dimension, int width) {
    const lcb::Layout layout(rounds, dimension, width);
    std::unique_ptr<emp::BristolFormat> circuit(lcb::buildCircuit(layout));
    std::unique_ptr<emp::BristolFormat> nodes(lcb::buildNodeCircuit(layout));
    std::unique_ptr<emp::BristolFormat> original;
    if (rounds <= 8) original.reset(buildLinearContextualCircuit(rounds, dimension, width));
    const int half = 1 << (width - 1);
    std::mt19937 rng(2026);
    for (int pattern = 0; pattern < 7; ++pattern) {
        std::vector<int> noise(layout.values);
        std::vector<int64_t> totals(layout.coordinates);
        std::string data_bits, node_bits, expected;
        for (int i = 0; i < layout.values; ++i) {
            const int round = i / layout.coordinates + 1;
            const int c = i % layout.coordinates;
            const bool high = (round + c) % 2;
            const int max_data = 2 * half - 1;
            const std::pair<int, int> cases[] = {
                {0, -half}, {max_data, half - 1}, {high ? 0 : max_data, high ? half - 1 : -half},
                {max_data, -half}, {max_data, round == rounds ? half - 1 : -half},
                {0, round == rounds ? -half : half - 1},
                {int(rng() % (2 * half)), int(rng() % (2 * half)) - half}
            };
            const auto [x, z] = cases[pattern];
            noise[i] = z;
            lcb::appendBits(data_bits, x, width);
            lcb::appendBits(node_bits, noise[i], width);
            totals[c] += x;
            int64_t prefix = totals[c];
            for (int node = round; node; node &= node - 1)
                prefix += noise[(node - 1) * layout.coordinates + c];
            lcb::appendBits(expected, prefix, layout.prefix_width);
        }
        auto bits = data_bits + node_bits;
        if (bits.size() != size_t(nodes->n1) || lcb::prefixesFromNodes(layout, evaluate(*nodes, bits)) != expected)
            throw std::runtime_error("Noisy Fenwick nodes disagree with prefix reference");
        if (original) {
            const auto old = evaluate(*original, bits);
            const int old_width = original->n3 / layout.values;
            for (int i = 0; i < layout.values; ++i)
                if (lcb::readSigned(old, i * old_width, old_width) !=
                    lcb::readSigned(expected, i * layout.prefix_width, layout.prefix_width))
                    throw std::runtime_error("Fenwick circuit disagrees with prefix reference");
        }
        lcb::encodeNodeNoise(layout, bits);
        if (bits.size() != size_t(circuit->n1) || lcb::decodePrefixes(layout, evaluate(*circuit, bits)) != expected)
            throw std::runtime_error("LCB increments disagree with prefix reference");
    }
}

static void checkRing(const lcb::Layout& layout) {
    if (layout.sensitivity() != 3 * 2 * 255) throw std::runtime_error("Incorrect replacement sensitivity");
    std::unique_ptr<emp::BristolFormat> circuit(lcb::buildNodeCircuit(layout));
    const std::vector<int64_t> draws = {140, -150, INT64_MAX, INT64_MIN, 300, -1000, -9000, 127, INT64_MIN, INT64_MAX};
    const int bits = layout.noise_width;
    std::string data, noise, expected;
    for (int i = 0; i < layout.values; ++i) {
        lcb::appendBits(data, 255, layout.width);
        lcb::appendBits(noise, draws[i], bits);
        const int t = 1 + i / layout.coordinates;
        uint64_t prefix = t * 255;
        for (int node = t; node; node &= node - 1)
            prefix += uint64_t(draws[(node - 1) * layout.coordinates + i % layout.coordinates]);
        lcb::appendBits(expected, prefix, bits);
    }
    if (lcb::prefixesFromNodes(layout, evaluate(*circuit, data + noise)) != expected)
        throw std::runtime_error("64-bit noisy Fenwick nodes disagree with prefix reference");
}

int main() {
    if (lcb::Layout::forRelease(1024, 2, 8).prefix_width != 22)
        throw std::runtime_error("Expected 22-bit prefixes for the comparison grid");
    checkRing(lcb::Layout(5, 1, 8, 64));
    checkRing(lcb::Layout::forRelease(5, 1, 8));
    for (int rounds : {1, 2, 3, 4, 5, 7, 8, 15, 16, 17, 1024})
        for (int width : {1, 2, 8, 30})
            check(rounds, 2, width);
    check(8, 1, 8);
    check(3, 3, 8);
    std::cout << "LCB prefix equivalence checks passed\n";
}

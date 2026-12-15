#include "gc_protocol.h"
#include "circuits/build_distinct_byte_presence.h"
#include <iostream>
#include <memory>
#include <random>
#include <set>

static int evaluate(const emp::BristolFormat& circuit, const std::vector<int>& inputs) {
    const auto wires = boolEvalAllWires(&circuit, inputs);
    int result = -wires.back();
    for (int w = circuit.num_wire - 2; w >= circuit.num_wire - circuit.n3; --w)
        result = 2 * result + wires[w];
    return result;
}

static void check(int n, int noise_bits) {
    std::unique_ptr<emp::BristolFormat> presence(buildDistinctBytePresence(n, noise_bits));
    std::unique_ptr<emp::BristolFormat> sort(buildDistinctElementsCircuit(n, 8, noise_bits));
    if (presence->n3 != sort->n3) throw std::runtime_error("Different distinct output widths");
    const int half = 1 << (noise_bits - 1);
    std::mt19937 rng(2026);
    for (int pattern = 0; pattern < 4; ++pattern) {
        std::vector<int> bits(n * 8 + noise_bits);
        std::set<int> distinct;
        for (int i = 0; i < n; ++i) {
            const int cases[] = {255, (i * 137) % 256, i % 2 ? 31 : 32, int(rng() % 256)};
            const int x = cases[pattern];
            distinct.insert(x);
            for (int b = 0; b < 8; ++b) bits[i * 8 + b] = (x >> b) & 1;
        }
        for (int z : {-half, -1, 0, half - 1}) {
            for (int b = 0; b < noise_bits; ++b)
                bits[n * 8 + b] = (static_cast<unsigned>(z) >> b) & 1;
            const int expected = int(distinct.size()) + z;
            if (evaluate(*presence, bits) + 1 != expected || evaluate(*sort, bits) + 1 != expected)
                throw std::runtime_error("Distinct release differs from set size plus signed noise");
        }
    }
}

int main() {
    for (int n : {2, 8, 128, 256, 512, 1024}) check(n, 8);
    check(2, 1);
    check(256, 1);
    check(256, 16);
    std::cout << "Distinct byte-presence and sort equivalence checks passed\n";
}

// Optional cleartext cross-check using the current ARE circuit builders and evaluator.
#include "gc_protocol.h"
#include "circuits/build_distinct_byte_presence.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

static void appendBits(std::vector<int>& bits, int width, unsigned value) {
    for (int i = 0; i < width; ++i) {
        bits.push_back((value >> i) & 1U);
    }
}

static int evaluate(std::unique_ptr<emp::BristolFormat> circuit, const std::vector<int>& inputs,
                    bool signed_output = false) {
    if (inputs.size() != static_cast<size_t>(circuit->n1 + circuit->n2)) {
        throw std::runtime_error("fixture width differs from ARE input width");
    }
    const auto wires = boolEvalAllWires(circuit.get(), inputs);
    int output = 0;
    for (int i = 0; i < circuit->n3; ++i) {
        const int bit_value = wires[circuit->num_wire - circuit->n3 + i] << i;
        output += (signed_output && i == circuit->n3 - 1) ? -bit_value : bit_value;
    }
    return output;
}

int main() {
    // Same public inputs and noise codes as the Rust fixtures.
    const std::array<int, 16> choices{3, 1, 2, 1, 7, 6, 5, 1, 4, 1, 3, 2, 6, 0, 0, 7};
    const std::array<int, 8> noise{129, 127, 130, 126, 128, 128, 129, 131};
    const std::array<int, 16> values{0, 255, 255, 101, 0, 127, 128, 101, 4, 5, 7, 5, 128, 0, 255, 66};
    constexpr int laplace = -4;

    for (int clients : {4, 8, 16}) {
        for (int candidates : {4, 8}) {
            std::vector<int> scores(noise.begin(), noise.begin() + candidates);
            std::vector<int> bits;
            for (int i = 0; i < clients; ++i) {
                const int choice = choices[i] % candidates;
                ++scores[choice];
                for (int j = 0; j < candidates; ++j) {
                    appendBits(bits, 1, j == choice);
                }
            }
            for (int j = 0; j < candidates; ++j) {
                appendBits(bits, 8, noise[j]);
            }
            const auto circuit = buildSelectionCircuit(clients, candidates, 8);
            const int raw = evaluate(std::unique_ptr<emp::BristolFormat>(circuit), bits);
            const auto expected = std::max_element(scores.begin(), scores.end()) - scores.begin();
            std::cout << "selection n=" << clients << " d=" << candidates
                      << " ARE=" << raw << " reference=" << expected << '\n';
            if (raw != expected) {
                throw std::runtime_error("selection mismatch");
            }
        }

        std::vector<int> bits;
        for (int i = 0; i < clients; ++i) {
            appendBits(bits, 8, values[i]);
        }
        appendBits(bits, 8, static_cast<unsigned>(laplace) & 255U);
        const auto circuit = buildDistinctBytePresence(clients, 8);
        const int raw = evaluate(std::unique_ptr<emp::BristolFormat>(circuit), bits, true);
        const int normalized = raw + 1;
        const std::set<int> unique(values.begin(), values.begin() + clients);
        const int expected = static_cast<int>(unique.size()) + laplace;
        std::cout << "distinct n=" << clients << " ARE=" << raw
                  << " normalized=" << normalized << " reference=" << expected << '\n';
        if (normalized != expected) {
            throw std::runtime_error("distinct mismatch");
        }
    }
}

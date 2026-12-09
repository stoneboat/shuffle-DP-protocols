#include "gc_protocol.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

static void checkWinner(const emp::BristolFormat& circuit, const std::vector<int>& votes,
                        const std::vector<int>& noise, int noise_bits, int expected) {
    auto inputs = votes;
    for (int value : noise)
        for (int bit = 0; bit < noise_bits; ++bit)
            inputs.push_back((value >> bit) & 1);

    const auto wires = boolEvalAllWires(&circuit, inputs);
    int winner = 0;
    for (int bit = 0; bit < circuit.n3; ++bit)
        winner |= wires[circuit.num_wire - circuit.n3 + bit] << bit;
    if (winner != expected) {
        std::cerr << "Selection among " << noise.size() << " candidates returned "
                  << winner << ", expected " << expected << '\n';
        throw std::runtime_error("Selection tournament returned the wrong winner");
    }
}

int main() {
    constexpr int voters = 8;
    constexpr int noise_bits = 3;
    constexpr int max_noise = (1 << noise_bits) - 1;
    for (int choices : {2, 3, 4, 5, 6, 7, 8, 9}) {
        std::unique_ptr<emp::BristolFormat> circuit(buildSelectionCircuit(voters, choices, noise_bits));
        std::vector<int> votes(voters * choices), noise(choices);
        checkWinner(*circuit, votes, noise, noise_bits, 0);

        for (int first = 0; first < choices; ++first) {
            noise[first] = max_noise;
            checkWinner(*circuit, votes, noise, noise_bits, first);
            for (int second = first + 1; second < choices; ++second) {
                noise[second] = max_noise;
                checkWinner(*circuit, votes, noise, noise_bits, first);
                noise[second] = 0;
            }
            noise[first] = 0;
        }

        for (int row = 0; row < voters; ++row)
            votes[row * choices + choices - 1] = 1;
        noise.front() = max_noise;
        checkWinner(*circuit, votes, noise, noise_bits, choices - 1);
    }
    std::cout << "Selection tournament checks passed\n";
}

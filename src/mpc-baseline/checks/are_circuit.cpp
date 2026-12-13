// Evaluate public bit inputs using the current ARE builders and Boolean evaluator.
#include "gc_protocol.h"
#include "circuits/build_distinct_byte_presence.h"
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 4) throw std::invalid_argument("expected WORKLOAD N D");
    const std::string workload = argv[1];
    const int n = std::stoi(argv[2]), d = std::stoi(argv[3]);
    std::unique_ptr<emp::BristolFormat> circuit;
    if (workload == "selection")
        circuit.reset(buildSelectionCircuit(n, d, 8));
    else if (workload == "distinct")
        circuit.reset(buildDistinctBytePresence(n, 8));
    else
        throw std::invalid_argument("unknown workload");

    std::vector<int> inputs;
    char bit;
    while (std::cin >> bit) {
        if (bit != '0' && bit != '1') throw std::invalid_argument("expected bits");
        inputs.push_back(bit - '0');
    }
    if (inputs.size() != static_cast<size_t>(circuit->n1 + circuit->n2))
        throw std::invalid_argument("wrong input bit count");
    const auto wires = boolEvalAllWires(circuit.get(), inputs);
    int64_t raw = 0;
    for (int i = 0; i < circuit->n3; ++i) {
        const int64_t bit_value = int64_t(wires[circuit->num_wire - circuit->n3 + i]) << i;
        raw += (workload == "distinct" && i == circuit->n3 - 1) ? -bit_value : bit_value;
    }
    std::cout << raw << '\n';
}

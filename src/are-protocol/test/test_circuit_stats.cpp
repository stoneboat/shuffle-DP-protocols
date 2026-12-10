#include "../../are-protocol-network/circuit_stats.h"
#include <cassert>
#include <iostream>
#include <sstream>

int main() {
    int gates[] = {0,0,3,XOR_GATE, 0,1,4,AND_GATE, 4,4,5,XOR_GATE, 4,-1,6,NOT_GATE, 3,4,7,AND_GATE, 6,7,8,XOR_GATE, 3,6,9,XOR_GATE, 3,-1,10,NOT_GATE};
    emp::BristolFormat circuit(8, 11, 3, 0, 1, gates);
    auto stats = circuitFanoutStats(circuit);
    assert(stats.pins[0] == 3 && stats.consumers[0] == 2);
    assert(stats.pins[4] == 4 && stats.consumers[4] == 3);
    assert(stats.pins[3] == 3 && stats.consumers[3] == 3);
    assert(stats.max_pin_gate == 1 && stats.max_consumer_gate == 0);
    assert(stats.max_input_pins == 3 && stats.max_input_consumers == 2);
    assert(stats.max_variable_pins == 4 && stats.max_variable_consumers == 3);
    assert(stats.constant[3] == 0 && stats.constant[5] == 0 && stats.constant[7] == 0 && stats.constant[10] == 1);
    assert(stats.constant[4] == -1 && stats.constant[6] == -1);
    std::ostringstream dump, summary;
    writeCircuitGates(dump, circuit, stats);
    writeCircuitStatsRow(summary, circuit, stats);
    assert(dump.str().find("3,NOT,4,-1,6,2,2,-1\n") != std::string::npos);
    assert(summary.str() == "8,11,3,1,4,3,1,4,AND,-1,0,3,4,3,3,2\n");
    emp::BristolFormat empty(0, 2, 2, 0, 0, gates);
    auto no_gates = circuitFanoutStats(empty);
    assert(no_gates.max_pin_gate == -1 && no_gates.max_consumer_gate == -1);
    std::cout << "PASS: pin and consumer fan-out, repeated inputs, unary gates, constants, CSV output and empty circuits" << std::endl;
}

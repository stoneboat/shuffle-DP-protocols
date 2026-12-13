#include "net_serialize.h"
#include "lcb_increments.h"
#include "gc_protocol.h"
#include "client_noise.h"
#include "share_keys.h"
#include "whole_label.h"
#include "../secure-shuffler/integration/client_send_shares.h"
#include <iostream>
#include <iomanip>
#include <cstring>
#include <memory>
#include <array>
#include <optional>
#include <omp.h>

struct ClientArgs {
    std::string host = "127.0.0.1";
    int base_port = 12345;
    int client_id = 0;
    std::filesystem::path setup;
    std::filesystem::path session_key;
    std::filesystem::path input_file;
    std::string relay_host;
    std::string input_bits;
    bool verbose = true;
};

static ClientArgs parseArgs(int argc, char** argv) {
    ClientArgs a;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if ((arg == "--host" || arg == "-h") && i+1 < argc) a.host = argv[++i];
        else if ((arg == "--port" || arg == "-p") && i+1 < argc) a.base_port = atoi(argv[++i]);
        else if ((arg == "--id" || arg == "-i") && i+1 < argc) a.client_id = atoi(argv[++i]);
        else if (arg == "--setup" && i+1 < argc) a.setup = argv[++i];
        else if (arg == "--session-key-file" && i+1 < argc) a.session_key = argv[++i];
        else if (arg == "--input-file" && i+1 < argc) a.input_file = argv[++i];
        else if (arg == "--relay-host" && i+1 < argc) a.relay_host = argv[++i];
        else if (arg == "--input" && i+1 < argc) a.input_bits = argv[++i];
        else if (arg == "-q") a.verbose = false;
        else throw std::invalid_argument("Unknown or incomplete client option: " + arg);
    }
    if (a.setup.empty() || a.client_id < 0) throw std::invalid_argument("--setup and a valid client ID are required");
    if (!a.input_file.empty()) {
        std::ifstream input(a.input_file);
        if (!a.input_bits.empty() || !std::getline(input, a.input_bits) || input.peek() != EOF)
            throw std::invalid_argument("Expected a file with one line of input bits");
    }
    if (a.relay_host.empty()) a.relay_host = a.host;
    return a;
}

namespace whole_label {

using secure_shuffler::integration::ClientShareSender;

// Measure the public payload like the masked encodings, excluding socket writes.
template<class T>
void sendDirect(emp::NetIO& direct, const T& value, bool boundary, ClientMetrics& metrics) {
    const auto before = direct.counter;
    double elapsed = 0;
    {
        ClientTimer timer(elapsed);
        direct.send_data(&value, sizeof(value));
    }
    auto& phase = boundary ? metrics.boundary_time_us : metrics.ot_are_time_us;
    auto& wire = boundary ? metrics.wire_boundary_bytes : metrics.wire_ot_are_bytes;
    auto& raw = boundary ? metrics.boundary_are_bytes : metrics.ot_are_bytes;
    phase -= elapsed;
    wire += direct.counter - before;
    raw += sizeof(value);
}

inline void sendInputs(emp::NetIO& direct, ClientShareSender& relay, const PartitionInfo& pi,
                       const std::string& bits, const std::map<int, emp::block>& labels,
                       emp::block delta, const RabinOTARE& ot, ClientMetrics& metrics) {
    ClientTimer timer(metrics.ot_are_time_us);
    std::map<int, int> choices;
    for (size_t i = 0; i < pi.owned_inputs.size(); ++i) choices[pi.owned_inputs[i]] = bits[i] - '0';
    const auto inputs = inputContributions(pi);
    struct Input {
        Encoding enc;
        Ciphertexts<16> encrypted;
    };
    std::vector<Input> values(inputs.size());
    #pragma omp parallel for schedule(dynamic, 4)
    for (size_t i = 0; i < inputs.size(); ++i) {
        const auto [wire, consumer] = inputs[i];
        auto& value = values[i];
        if (consumer != pi.client_id) {
            value.enc = encodeReceiver(ot, choices.at(wire));
            continue;
        }
        const auto zero = labels.at(wire);
        const auto one = zero ^ delta;
        const auto tag = transferTag(consumer, wire);
        value.enc = encodeSender<16>(ot, {bytes(zero), bytes(one)}, tag, value.encrypted);
        // When the garbler owns this bit, combine both roles before sharing as in byte mode.
        if (auto choice = choices.find(wire); choice != choices.end()) {
            const auto receiver = encodeReceiver(ot, choice->second);
            for (size_t j = 0; j < 2; ++j) addOTEncoding(value.enc[j], receiver[j]);
        }
    }
    for (size_t i = 0; i < inputs.size(); ++i) {
        const auto [wire, consumer] = inputs[i];
        const auto& value = values[i];
        const auto tag = transferTag(consumer, wire);
        relay.sendPair(direct, value.enc[0], value.enc[1], tag, std::nullopt, pi.shares, ot.getParams(), metrics);
        metrics.ot_are_bytes += 2 * ENCODED_DATA_SIZE;
        if (consumer == pi.client_id) sendDirect(direct, value.encrypted, false, metrics);
    }
}

inline void sendBoundaries(emp::NetIO& direct, ClientShareSender& relay, const PartitionInfo& pi,
                           std::map<int, emp::block>& labels, emp::block delta, bool consumer_side,
                           const RabinOTARE& ot, ClientMetrics& metrics) {
    ClientTimer timer(metrics.boundary_time_us);
    const auto& edges = consumer_side ? pi.boundary_in : pi.boundary_out;
    struct Transfer {
        Encoding enc;
        Ciphertexts<32> encrypted;
        Boundary mask;
        emp::block zero;
    };
    for (size_t base = 0; base < edges.size(); base += 128) {
        const size_t count = std::min<size_t>(128, edges.size() - base);
        std::vector<Transfer> values(count);
        #pragma omp parallel for schedule(dynamic, 4)
        for (size_t i = 0; i < count; ++i) {
            const auto [wire, other] = edges[base + i];
            auto& value = values[i];
            if (consumer_side) {
                const auto tag = transferTag(pi.client_id, wire);
                fillAREPrivateBytes(reinterpret_cast<unsigned char*>(&value.zero), sizeof(value.zero));
                fillAREPrivateBytes(value.mask.data(), value.mask.size());
                const auto one = value.zero ^ delta;
                const auto first = xorMask(concatenate(value.zero, one), value.mask);
                const auto second = xorMask(concatenate(one, value.zero), value.mask);
                value.enc = encodeSender<32>(ot, {first, second}, tag, value.encrypted);
            } else {
                const auto zero = labels.at(wire);
                const int bit = emp::getLSB(zero);
                const auto first = bit ? (zero ^ delta) : zero;
                value.mask = concatenate(hashBoundaryLabel(first, wire, other),
                                         hashBoundaryLabel(first ^ delta, wire, other));
                value.enc = encodeReceiver(ot, bit);
            }
        }
        for (size_t i = 0; i < count; ++i) {
            const auto [wire, other] = edges[base + i];
            const auto tag = transferTag(consumer_side ? pi.client_id : other, wire);
            const auto& value = values[i];
            relay.sendPair(direct, value.enc[0], value.enc[1], tag, value.mask, pi.shares, ot.getParams(), metrics);
            metrics.boundary_are_bytes += 2 * ENCODED_DATA_SIZE;
            if (consumer_side) {
                labels[wire] = value.zero;
                sendDirect(direct, value.encrypted, true, metrics);
            }
        }
    }
}

} // namespace whole_label

int main(int argc, char** argv) try {
    auto args = parseArgs(argc, argv);
    const int c = args.client_id;
    const auto pi = readPartition(args.setup, c);
    if (args.base_port < 1 || args.base_port > 65535 || pi.num_clients > (65535 - args.base_port) / 2)
        throw std::invalid_argument("Client and relay ports exceed the TCP port range");
    const auto increments = lcb::readLayout(args.setup / "lcb-increments.txt");
    const bool encodes_noise = increments && std::binary_search(pi.owned_inputs.begin(), pi.owned_inputs.end(),
                                                                 increments->dataBits());
    const size_t extra_bits = encodes_noise ? increments->inputBits() - 2 * increments->dataBits() : 0;
    const bool sample_noise = std::filesystem::exists(args.setup / "noise.txt") ||
                              std::filesystem::exists(args.setup / "gaussian.txt");
    const auto cipher = share_keys::readMode(args.setup) == share_keys::Mode::common_key
        ? secure_shuffler::Client(share_keys::readSessionKey(args.session_key), share_keys::readCipher(args.setup))
        : secure_shuffler::Client(share_keys::readPublicKey(args.setup, args.session_key));
    auto connection = std::make_unique<emp::NetIO>(args.host.c_str(), args.base_port + c, true);
    auto* io = connection.get();
    secure_shuffler::integration::ClientShareSender relay(cipher, args.relay_host.c_str(), args.base_port + pi.num_clients + c);
    if (args.verbose) {
        std::cout << "[Client " << c << "] Partition: ";
        std::cout << "owned inputs=" << pi.owned_inputs.size() << "  garbled inputs=" << pi.garbled_inputs.size();
        std::cout << "  gates [" << pi.gate_start << "," << pi.gate_end << ")"
                  << "  boundary_in=" << pi.boundary_in.size() << "  boundary_out=" << pi.boundary_out.size()
                  << "  output_wires=" << pi.output_wires.size() << std::endl;
    }

    RabinOTARE ot;
    ot.Setup();
    auto start_ns = waitForBenchmarkStart("client-" + std::to_string(c));
    if (!start_ns) start_ns = monotonicNanos();

    ClientMetrics metrics;
    emp::block delta, mitccrh_seed;
    emp::MITCCRH<8> garble_mitccrh;
    std::map<int, emp::block> W0_wire;
    {
        ClientTimer timer(metrics.input_prepare_us);
        if (sample_noise) client_noise::supplyInput(args.setup, pi, args.input_bits);
        if (args.input_bits.size() + extra_bits != pi.owned_inputs.size()
            || args.input_bits.find_first_not_of("01") != std::string::npos)
            throw std::invalid_argument("Input must give exactly the bits owned by this client in wire order");
        if (encodes_noise) lcb::encodeNodeNoise(*increments, args.input_bits);
        emp::block seeds[2];
        emp::PRG().random_block(seeds, 2);
        delta = emp::set_bit(seeds[0], 0);
        mitccrh_seed = seeds[1];
        garble_mitccrh.setS(mitccrh_seed);
        emp::PRG input_prg;
        for (int wire : pi.garbled_inputs) input_prg.random_block(&W0_wire[wire], 1);
    }

    metrics.client_id = c;
    metrics.share_count = pi.shares;
    metrics.num_gates = pi.gate_end - pi.gate_start;
    metrics.num_input_wires = (int)pi.owned_inputs.size();
    metrics.num_boundary_in = (int)pi.boundary_in.size();
    metrics.num_boundary_out = (int)pi.boundary_out.size();

    // ── Phase 1: Boundary handling (as consumer) ────────────────────────────
    whole_label::sendBoundaries(*io, relay, pi, W0_wire, delta, true, ot, metrics);

    // ── Phase 1b: Garble gates ──────────────────────────────────────────────
    std::vector<emp::block> garbled_tables;
    {
        ClientTimer gt(metrics.garble_time_us);
        int ng = pi.gate_end - pi.gate_start;
        for (int gi = 0; gi < ng; gi++) {
            int in0   = pi.gate_data[gi*4 + 0];
            int in1   = pi.gate_data[gi*4 + 1];
            int out_w = pi.gate_data[gi*4 + 2];
            int type  = pi.gate_data[gi*4 + 3];

            if (type == XOR_GATE) {
                W0_wire[out_w] = W0_wire[in0] ^ W0_wire[in1];
            } else if (type == AND_GATE) {
                emp::block table[2];
                W0_wire[out_w] = emp::halfgates_garble(
                    W0_wire[in0], W0_wire[in0] ^ delta,
                    W0_wire[in1], W0_wire[in1] ^ delta,
                    delta, table, &garble_mitccrh);
                garbled_tables.push_back(table[0]);
                garbled_tables.push_back(table[1]);
                metrics.num_and_gates++;
            } else if (type == NOT_GATE) {
                W0_wire[out_w] = W0_wire[in0] ^ delta;
            }
        }
    }
    metrics.garbled_table_bytes = garbled_tables.size() * sizeof(emp::block);

    if (args.verbose)
        std::cout << "[Client " << c << "] Garbled " << metrics.num_and_gates << " AND gates, " << metrics.garbled_table_bytes << " bytes." << std::endl;

    // ── Send garbled tables ─────────────────────────────────────────────────
    uint64_t wire_snap_before_garble_send = io->counter;
    sendBlock(io, mitccrh_seed);
    sendInt(io, (int)garbled_tables.size());
    if (!garbled_tables.empty())
        io->send_block(garbled_tables.data(), (int)garbled_tables.size());
    metrics.wire_garble_bytes = io->counter - wire_snap_before_garble_send;

    // ── Send boundary producer data ─────────────────────────────────────────
    whole_label::sendBoundaries(*io, relay, pi, W0_wire, delta, false, ot, metrics);

    // ── Send output decoding bits ──────────────────────────────────────────
    sendInt(io, (int)pi.output_wires.size());
    for (int w : pi.output_wires) {
        sendInt(io, w);
        sendBool(io, emp::getLSB(W0_wire.at(w)));
    }

    // ── Compute and send OT-ARE encodings for input wires ───────────────────
    whole_label::sendInputs(*io, relay, pi, args.input_bits, W0_wire, delta, ot, metrics);
    io->flush();
    if (shutdown(io->consocket, SHUT_WR) != 0) throw std::runtime_error("Cannot finish direct upload");
    relay.finish();
    const double online_s = double(monotonicNanos() - start_ns) / 1e9;
    metrics.wire_total_bytes = io->counter + relay.wire_bytes();

    relay.report(c, metrics, io->counter, online_s);
    if (const char* directory = std::getenv("ARE_BENCHMARK_SYNC")) {
        auto result = readExperiment(args.setup);
        result.circuit_gates = pi.num_gates;
        std::ofstream csv(std::filesystem::path(directory) / ("client-" + std::to_string(c) + ".csv"));
        csv << std::setprecision(15) << CSV_HEADER << '\n';
        writeCSVRow(csv, result, metrics);
        csv.close();
        if (!csv) throw std::runtime_error("Cannot write client benchmark CSV");
    }

    if (args.verbose) {
        std::cout << "[Client " << c << "] Done. garble="
                  << metrics.garble_time_us << "us  ot="
                  << metrics.ot_are_time_us << "us  boundary="
                  << metrics.boundary_time_us << "us  total="
                  << metrics.total_time_us() << "us  are_bytes="
                  << metrics.total_bytes() << "  wire_bytes="
                  << metrics.wire_total_bytes
                  << " (garble=" << metrics.wire_garble_bytes
                  << " ot=" << metrics.wire_ot_are_bytes
                  << " bnd=" << metrics.wire_boundary_bytes << ")"
                  << std::endl;
    }

    return 0;
} catch (const std::exception& error) {
    std::cerr << "[Client] " << error.what() << '\n';
    return 1;
}

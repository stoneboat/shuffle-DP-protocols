#include "net_serialize.h"
#include "lcb_nodes.h"
#include "share_keys.h"
#include "whole_label.h"
#include "gc_protocol.h"
#include "../secure-shuffler/integration/evaluator_receive_shares.h"
#include <iomanip>
#include <iostream>
#include <memory>
#include <omp.h>

struct EvaluatorArgs {
    std::filesystem::path setup;
    std::filesystem::path session_key;
    int base_port = 12345;
    std::string relay_host = "127.0.0.1";
    bool verbose = true;
};

static EvaluatorArgs parseArgs(int argc, char** argv) {
    EvaluatorArgs a;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--setup" && i + 1 < argc) a.setup = argv[++i];
        else if (arg == "--session-key-file" && i + 1 < argc) a.session_key = argv[++i];
        else if ((arg == "--port" || arg == "-p") && i + 1 < argc) a.base_port = std::stoi(argv[++i]);
        else if (arg == "--relay-host" && i + 1 < argc) a.relay_host = argv[++i];
        else if (arg == "-q") a.verbose = false;
        else throw std::invalid_argument("Unknown or incomplete evaluator option: " + arg);
    }
    if (a.setup.empty()) throw std::invalid_argument("--setup is required");
    return a;
}

int main(int argc, char** argv) try {
    const auto args = parseArgs(argc, argv);
    const auto public_setup = args.setup / "public";
    const auto metadata = readExperiment(public_setup);
    const auto nodes = lcb::readLayout(public_setup / "lcb-nodes.txt");
    const auto increments = lcb::readLayout(public_setup / "lcb-increments.txt");
    const int N = metadata.n_clients;
    if (args.base_port < 1 || args.base_port > 65535 || N > (65535 - args.base_port) / 2)
        throw std::invalid_argument("Client and relay ports exceed the TCP port range");
    std::vector<PartitionInfo> parts;
    parts.reserve(N);
    for (int c = 0; c < N; ++c) parts.push_back(readPartition(public_setup, c));
    const auto& circuit = parts.front();
    const auto encryption = share_keys::readMode(public_setup);
    const auto analyzer = share_keys::loadAnalyzer(encryption, args.setup, args.session_key);

    using namespace secure_shuffler::integration;
    using masked_aggregation::Kind;
    ClientSockets sockets(N, args.base_port);
    emp::NetIO relay(args.relay_host.c_str(), args.base_port + 2 * N, true);
    RabinOTARE ot;
    ot.Setup();
    EvaluatorShareReceiver batch(parts);

    // Size direct uploads from the public circuit, including two blocks per AND.
    // Arrival order must never change the table order used by HalfGateEva.
    std::vector<secure_shuffler::Bytes> uploads(N);
    std::vector<size_t> table_offsets(N + 1), received(N);
    std::vector<emp::block> garble_seeds(N);
    std::vector<int> output_decode_bits(circuit.out_n, -1);
    std::vector<std::vector<emp::block>> eva_inputs(N);
    std::vector<std::vector<BoundaryTransferResult>> boundary_transfers(N);
    std::vector<std::vector<whole_label::Ciphertexts<16>>> input_payloads(N);
    std::vector<std::vector<whole_label::Ciphertexts<32>>> boundary_payloads(N);
    struct Transfer { int client; size_t slot; Kind kind; uint64_t tag; };
    std::vector<Transfer> transfers;
    for (int c = 0; c < N; ++c) {
        const auto& p = parts[c];
        size_t blocks = 0;
        for (size_t i = 3; i < p.gate_data.size(); i += 4)
            if (p.gate_data[i] == AND_GATE) blocks += 2;
        table_offsets[c + 1] = table_offsets[c] + blocks;
        const auto pairs = p.boundary_in.size() + p.boundary_out.size() + inputContributions(p).size();
        uploads[c].resize(2 * ENCODED_DATA_SIZE * pairs + sizeof(emp::block) * (1 + blocks)
                          + 2 * sizeof(int) + p.output_wires.size() * (sizeof(int) + sizeof(uint8_t))
                          + p.garbled_inputs.size() * sizeof(whole_label::Ciphertexts<16>)
                          + p.boundary_in.size() * sizeof(whole_label::Ciphertexts<32>));
        eva_inputs[c].resize(p.garbled_inputs.size());
        input_payloads[c].resize(p.garbled_inputs.size());
        boundary_transfers[c].resize(p.boundary_in.size());
        boundary_payloads[c].resize(p.boundary_in.size());
        for (size_t i = 0; i < p.garbled_inputs.size(); ++i)
            transfers.push_back({c, i, Kind::input, transferTag(c, p.garbled_inputs[i])});
        for (size_t i = 0; i < p.boundary_in.size(); ++i)
            transfers.push_back({c, i, Kind::boundary, transferTag(c, p.boundary_in[i].first)});
    }
    std::vector<emp::block> all_garbled_tables(table_offsets.back());
    const uint64_t start_ns = waitForBenchmarkStart("evaluator");
    const auto direct_start = monotonicNanos();
    sockets.drain([&](size_t, size_t c, const unsigned char* data, size_t n) {
        if (n > uploads[c].size() - received[c]) throw std::runtime_error("Oversized client upload");
        std::memcpy(uploads[c].data() + received[c], data, n);
        received[c] += n;
        if (!n && received[c] != uploads[c].size()) throw std::runtime_error("Truncated client upload");
    });
    const double direct_receive_s = double(monotonicNanos() - direct_start) / 1e9;
    {
        ScopedTimer timer(batch.aggregate_us);
        for (int c = 0; c < N; ++c) {
            const auto& p = parts[c];
            DirectView io{uploads[c].data(), uploads[c].size()};
            for (size_t i = 0; i < p.boundary_in.size(); ++i) {
                batch.queueDirect(io, Kind::boundary, transferTag(c, p.boundary_in[i].first));
                auto& payload = boundary_payloads[c][i];
                io.recv_data(&payload, sizeof(payload));
            }
            io.recv_data(&garble_seeds[c], sizeof(emp::block));
            const auto blocks = recvCount(&io);
            if (blocks != table_offsets[c + 1] - table_offsets[c]) throw std::runtime_error("Table count mismatch");
            if (blocks) io.recv_data(all_garbled_tables.data() + table_offsets[c], blocks * sizeof(emp::block));
            for (auto [wire, consumer] : p.boundary_out)
                batch.queueDirect(io, Kind::boundary, transferTag(consumer, wire));
            if (recvCount(&io) != p.output_wires.size()) throw std::runtime_error("Output count mismatch");
            for (int wire : p.output_wires) {
                if (recvInt(&io) != wire) throw std::runtime_error("Unexpected output wire");
                uint8_t bit;
                io.recv_data(&bit, sizeof(bit));
                auto& slot = output_decode_bits.at(wire - circuit.out_base);
                if (bit > 1 || slot != -1) throw std::runtime_error("Invalid output decoding bit");
                slot = bit;
            }
            size_t input = 0;
            for (auto [wire, consumer] : inputContributions(p)) {
                batch.queueDirect(io, Kind::input, transferTag(consumer, wire));
                if (consumer == c) {
                    auto& payload = input_payloads[c].at(input++);
                    io.recv_data(&payload, sizeof(payload));
                }
            }
            if (io.remaining) throw std::runtime_error("Trailing client data");
        }
    }
    batch.aggregateDirect();
    uploads.clear();
    batch.receive(relay, analyzer);
    const auto sums = batch.unmask(ot.getParams());

    // Decode independent transfers in parallel, including for the single
    // garbler in unbalanced runs. The gate loop below stays in circuit order.
    const auto decode_start = monotonicNanos();
    parallelFor(transfers.size(), [&](size_t i) {
        const auto [c, j, kind, tag] = transfers[i];
        const auto& sum = sums.at(batch.index(kind, tag));
        if (kind == Kind::input) {
            const auto label = whole_label::decode<16>(sum.enc, input_payloads[c][j], tag);
            std::memcpy(&eva_inputs[c][j], label.data(), label.size());
        } else {
            const auto rows = whole_label::xorMask(whole_label::decode<32>(sum.enc, boundary_payloads[c][j], tag),
                                                   sum.mask);
            auto& transfer = boundary_transfers[c][j];
            std::memcpy(&transfer.xor_diff_0, rows.data(), 16);
            std::memcpy(&transfer.xor_diff_1, rows.data() + 16, 16);
        }
    });
    const double decode_s = double(monotonicNanos() - decode_start) / 1e9;

    // ── Phase 3: Evaluate ───────────────────────────────────────────────────
    const auto eval_start = std::chrono::steady_clock::now();
    std::vector<emp::block> eva_wires(circuit.num_wires);
    std::vector<emp::block> source_wires(circuit.num_wires);
    {
        emp::MemIO mem_io;
        emp::block constants[3] = {emp::zero_block, emp::zero_block, emp::zero_block};
        mem_io.send_block(constants, 3);
        if (!all_garbled_tables.empty())
            mem_io.send_block(all_garbled_tables.data(), (int)all_garbled_tables.size());
        mem_io.read_pos = 0;

        auto eva = std::make_unique<emp::HalfGateEva<emp::MemIO>>(&mem_io);

        for (int c = 0; c < N; c++) {
            eva->mitccrh.setS(garble_seeds[c]);
            for (size_t i = 0; i < parts[c].garbled_inputs.size(); ++i)
                eva_wires[parts[c].garbled_inputs[i]] = eva_inputs[c][i];
            for (int w : parts[c].output_wires)
                if (w < circuit.total_inputs) source_wires[w] = eva_wires[w];
            eva->mitccrh.renew_ks(0);
            for (size_t i = 0; i < parts[c].boundary_in.size(); ++i) {
                const auto wire_id = parts[c].boundary_in[i].first;
                auto label = source_wires[wire_id];
                const auto& transfer = boundary_transfers[c][i];
                eva_wires[wire_id] = hashBoundaryLabel(label, wire_id, c)
                    ^ (emp::getLSB(label) ? transfer.xor_diff_1 : transfer.xor_diff_0);
            }
            const auto& gates = parts[c].gate_data;
            for (size_t g = 0; g < gates.size(); g += 4) {
                int in0 = gates[g + 0];
                int in1 = gates[g + 1];
                int out_w = gates[g + 2];
                int type = gates[g + 3];
                if (type == XOR_GATE)
                    eva_wires[out_w] = eva->xor_gate(eva_wires[in0], eva_wires[in1]);
                else if (type == AND_GATE)
                    eva_wires[out_w] = eva->and_gate(eva_wires[in0], eva_wires[in1]);
                else if (type == NOT_GATE)
                    eva_wires[out_w] = eva_wires[in0];
                source_wires[out_w] = eva_wires[out_w];
            }
        }
    }

    // ── Phase 4: Decode outputs ─────────────────────────────────────────────
    std::string output_bits(circuit.out_n, '0');
    for (int i = 0; i < circuit.out_n; i++) {
        int w = circuit.out_base + i;
        if (output_decode_bits[i] < 0) throw std::runtime_error("Missing output decoding bit");
        output_bits[i] = '0' + (int(emp::getLSB(source_wires[w])) ^ output_decode_bits[i]);
    }

    if (nodes) output_bits = lcb::prefixesFromNodes(*nodes, output_bits);
    else if (increments) output_bits = lcb::decodePrefixes(*increments, output_bits);
    const uint64_t end_ns = start_ns ? monotonicNanos() : 0;
    const double evaluate_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - eval_start).count();
    if (start_ns)
        std::cout << std::fixed << std::setprecision(9) << "ARE_ONLINE wall_seconds="
                  << double(end_ns - start_ns) / 1e9 << '\n';
    std::cout << "[Evaluator] Output bits: " << output_bits << std::endl;

    std::cout << "P3_ANALYZER aggregation=scalar_masks shares_per_mask=" << circuit.shares;
    std::cout << " label_ot=whole";
    std::cout << " share_encryption=" << share_keys::name(encryption);
    std::cout << " share_cipher=" << analyzer.cipherName() << " threads=" << omp_get_max_threads();
    if (metadata.circuit_name == "lcb") {
        const char* circuit_name = increments ? "noisy_increments" : "fenwick";
        std::cout << " lcb_circuit=" << (nodes ? "fenwick_nodes" : circuit_name);
    }
    std::cout << " readers=" << sockets.workers << " direct_receive_s=" << direct_receive_s
              << " decrypt_s=" << batch.decrypt_us / 1e6
              << " aggregate_s=" << batch.aggregate_us / 1e6 << " decode_s=" << decode_s
              << " evaluate_s=" << evaluate_s
              << " payload_bytes=" << batch.payload_bytes << " records=" << batch.records
              << " input_records=" << batch.input_records
              << " boundary_records=" << batch.records - batch.input_records
              << std::endl;

    return 0;
} catch (const std::exception& error) {
    std::cerr << "[Evaluator] " << error.what() << '\n';
    return 1;
}

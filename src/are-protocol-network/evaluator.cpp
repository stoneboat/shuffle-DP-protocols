#include "net_serialize.h"
#include "lcb_nodes.h"
#include "share_keys.h"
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

    std::vector<std::unique_ptr<emp::NetIO>> sockets;
    sockets.reserve(N);
    for (int c = 0; c < N; ++c)
        sockets.push_back(std::make_unique<emp::NetIO>(nullptr, args.base_port + c, true));
    emp::NetIO relay(args.relay_host.c_str(), args.base_port + 2 * N, true);

    // ── Phase 1: Receive client submissions ───────────────────────────────
    std::map<std::pair<int,int>, BoundaryTransferResult> boundary_transfers;
    std::vector<emp::block> all_garbled_tables;
    std::vector<emp::block> garble_seeds(N);
    std::vector<int> output_decode_bits(circuit.out_n, -1);

    StringOTARE ot_decode(8, 4);
    ot_decode.Setup(/*build_table=*/false);
    if (!ot_decode.LoadTableMmap("bin/lookup_12.mmap.bin") && !ot_decode.LoadTable("bin/lookup_12.bin"))
        throw std::runtime_error("Missing input OT lookup table. Run bin/gen_tables first");

    PermXOTARE pxt_decode(8, 4);
    if (metadata.total_boundary_pins) {
        pxt_decode.Setup(/*build_table=*/false);
        if (!pxt_decode.LoadTableMmap("bin/lookup_20.mmap.bin") && !pxt_decode.LoadTable("bin/lookup_20.bin"))
            throw std::runtime_error("Missing boundary PX lookup table. Run bin/gen_tables first");
    }
    double boundary_decode_us = 0;
    secure_shuffler::integration::EvaluatorShareReceiver batch(parts);
    using masked_aggregation::Kind;
    using secure_shuffler::integration::forLabelBytes;
    const auto& pp = ot_decode.getParams();
    auto receive_boundary = [&](int consumer, int wire) {
        uint8_t diff0[16], diff1[16];
        const auto sums = batch.unmaskLabel(Kind::boundary, boundaryShareTag(consumer, wire, 0, circuit.num_wires), pp);
        ScopedTimer timer(boundary_decode_us);
        forLabelBytes([&](int j) {
            const auto& sum = sums[j];
            std::vector<int> mask(16);
            for (int bit = 0; bit < 16; bit++) mask[bit] = (sum.mask >> bit) & 1;
            auto [first, second] = pxt_decode.DecodeAggregated(sum.enc[0], sum.enc[1], mask);
            if (first.empty() || second.empty()) throw std::runtime_error("Boundary ARE decode failed");
            diff0[j] = bitsToUint8(first);
            diff1[j] = bitsToUint8(second);
        });
        BoundaryTransferResult transfer{};
        memcpy(&transfer.xor_diff_0, diff0, 16);
        memcpy(&transfer.xor_diff_1, diff1, 16);
        boundary_transfers[{consumer, wire}] = transfer;
    };

    const uint64_t start_ns = waitForBenchmarkStart("evaluator");
    for (int c = 0; c < N; c++) {
        auto* io = sockets[c].get();
        auto read_boundary = [&](int consumer, int wire) {
            for (int j = 0; j < 16; ++j)
                batch.readDirect(*io, Kind::boundary, boundaryShareTag(consumer, wire, j, circuit.num_wires));
        };
        if (args.verbose)
            std::cout << "[Evaluator] Processing client " << c << "..." << std::endl;

        // ── Receive garbled tables ───────────────────────────────────────
        for (const auto& edge : parts[c].boundary_in) read_boundary(c, edge.first);
        garble_seeds[c] = recvBlock(io);
        int n_tables = recvCount(io);
        if (n_tables > 0) {
            std::vector<emp::block> tables(n_tables);
            io->recv_block(tables.data(), n_tables);
            all_garbled_tables.insert(all_garbled_tables.end(), tables.begin(), tables.end());
        }

        for (auto [wire, consumer] : parts[c].boundary_out) read_boundary(consumer, wire);
        int n_out = recvInt(io);
        if (n_out != (int)parts[c].output_wires.size()) throw std::runtime_error("Output count mismatch");
        for (int wire : parts[c].output_wires) {
            if (recvInt(io) != wire) throw std::runtime_error("Unexpected output wire");
            output_decode_bits[wire - circuit.out_base] = recvBool(io);
        }
        for (auto [wire, consumer] : inputContributions(parts[c]))
            for (int j = 0; j < 16; ++j)
                batch.readDirect(*io, Kind::input, inputOTTag(consumer, wire, j, circuit.total_inputs));
    }

    batch.receive(relay, analyzer);
    for (int c = 0; c < N; ++c)
        for (const auto& edge : parts[c].boundary_in)
            receive_boundary(c, edge.first);
    if (boundary_transfers.size() != (size_t)metadata.total_boundary_pins) throw std::runtime_error("Incomplete boundary encodings");

    if (args.verbose)
        std::cout << "[Evaluator] All client data received. Decoding + evaluating..." << std::endl;

    // ── Phase 2: Decode OT-ARE to get input labels ──────────────────────────
    int total_inputs = circuit.total_inputs;
    double input_decode_us = 0;
    std::vector<std::vector<emp::block>> eva_inputs(N);
    for (int c = 0; c < N; ++c) {
        eva_inputs[c].resize(parts[c].garbled_inputs.size());
        for (size_t i = 0; i < parts[c].garbled_inputs.size(); ++i) {
            int wire = parts[c].garbled_inputs[i];
            uint8_t bytes[16];
            const auto sums = batch.unmaskLabel(Kind::input, inputOTTag(c, wire, 0, total_inputs), pp);
            ScopedTimer timer(input_decode_us);
            forLabelBytes([&](int j) {
                const auto& sum = sums[j];
                auto decoded = ot_decode.DecodeAggregated(sum.enc[0], sum.enc[1]);
                if (decoded.empty()) throw std::runtime_error("Shuffled input ARE decode failed");
                bytes[j] = bitsToUint8(decoded);
            });
            memcpy(&eva_inputs[c][i], bytes, sizeof(bytes));
        }
    }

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
                if (w < total_inputs) source_wires[w] = eva_wires[w];
            eva->mitccrh.renew_ks(0);
            for (auto& [wire_id, producer] : parts[c].boundary_in) {
                auto label = source_wires[wire_id];
                const auto& transfer = boundary_transfers.at({c, wire_id});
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

    const double decode_s = (boundary_decode_us + input_decode_us) / 1e6;
    std::cout << "P3_ANALYZER aggregation=scalar_masks shares_per_mask=" << circuit.shares;
    std::cout << " share_encryption=" << share_keys::name(encryption);
    std::cout << " share_cipher=" << analyzer.cipherName() << " threads=" << omp_get_max_threads();
    if (metadata.circuit_name == "lcb") {
        const char* circuit_name = increments ? "noisy_increments" : "fenwick";
        std::cout << " lcb_circuit=" << (nodes ? "fenwick_nodes" : circuit_name);
    }
    std::cout << " decrypt_s=" << batch.decrypt_us / 1e6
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

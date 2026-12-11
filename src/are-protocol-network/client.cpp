#include "net_serialize.h"
#include "lcb_increments.h"
#include "gc_protocol.h"
#include "client_noise.h"
#include "share_keys.h"
#include "../secure-shuffler/integration/client_send_shares.h"
#include <iostream>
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

static void sendShuffledInputs(emp::NetIO& direct, secure_shuffler::integration::ClientShareSender& relay, const PartitionInfo& pi,
                               const std::string& bits, const std::map<int, emp::block>& labels,
                               emp::block delta, const PublicParams& pp,
                               const std::vector<std::unique_ptr<StringOTARE>>& pool, ClientMetrics& metrics) {
    ScopedTimer ot_time(metrics.ot_are_time_us);
    std::map<int, int> owned_bits;
    for (size_t i = 0; i < pi.owned_inputs.size(); ++i)
        owned_bits[pi.owned_inputs[i]] = bits[i] - '0';
    struct Contribution {
        int wire;
        int consumer;
        std::optional<int> selection;
        std::array<std::array<EncodedData, 2>, 16> encodings;
    };
    std::vector<Contribution> contributions;
    contributions.reserve(pi.garbled_inputs.size() + pi.input_selections.size());
    for (auto [wire, consumer] : inputContributions(pi)) {
        auto bit = owned_bits.find(wire);
        std::optional<int> selection;
        if (bit != owned_bits.end()) selection = bit->second;
        if (consumer != pi.client_id && !selection)
            throw std::runtime_error("Missing owned input for remote garbler");
        contributions.push_back({wire, consumer, selection, {}});
    }

    const int nthreads = (int)pool.size();
    #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 4)
    for (size_t i = 0; i < contributions.size(); ++i) {
        auto& [wire, consumer, selection, encodings] = contributions[i];
        auto& ot = *pool[omp_get_thread_num()];
        if (consumer == pi.client_id) {
            auto zero = labels.at(wire);
            auto one = zero ^ delta;
            uint8_t raw_zero[16], raw_one[16];
            memcpy(raw_zero, &zero, sizeof(zero));
            memcpy(raw_one, &one, sizeof(one));
            for (int j = 0; j < 16; ++j) {
                auto sender = ot.EncodeSender(byteToBits(raw_zero[j]), byteToBits(raw_one[j]));
                encodings[j] = {sender.enc1, sender.enc2};
                if (selection) {
                    auto receiver = ot.EncodeReceiver(*selection);
                    addOTEncoding(encodings[j][0], receiver.enc1);
                    addOTEncoding(encodings[j][1], receiver.enc2);
                }
            }
        } else {
            for (auto& value : encodings) {
                auto receiver = ot.EncodeReceiver(selection.value());
                value = {receiver.enc1, receiver.enc2};
            }
        }
    }
    for (const auto& contribution : contributions) {
        for (int j = 0; j < 16; ++j) {
            const auto& pair = contribution.encodings[j];
            uint64_t tag = inputOTTag(contribution.consumer, contribution.wire, j, pi.total_inputs);
            relay.sendPair(direct, pair[0], pair[1], tag, std::nullopt, pi.shares, pp, metrics);
        }
    }
    metrics.ot_are_bytes += contributions.size() * 16 * 2 * ENCODED_DATA_SIZE;
}

int main(int argc, char** argv) try {
    auto args = parseArgs(argc, argv);
    const int c = args.client_id;
    const auto pi = readPartition(args.setup, c);
    if (args.base_port < 1 || args.base_port > 65535 || pi.num_clients > (65535 - args.base_port) / 2)
        throw std::invalid_argument("Client and relay ports exceed the TCP port range");
    client_noise::supplyInput(args.setup, pi, args.input_bits);
    const auto increments = lcb::readLayout(args.setup / "lcb-increments.txt");
    const bool encodes_noise = increments && std::binary_search(pi.owned_inputs.begin(), pi.owned_inputs.end(),
                                                                 increments->dataBits());
    const size_t extra_bits = encodes_noise ? increments->inputBits() - 2 * increments->dataBits() : 0;
    if (args.input_bits.size() + extra_bits != pi.owned_inputs.size()
        || args.input_bits.find_first_not_of("01") != std::string::npos)
        throw std::invalid_argument("Input must give exactly the bits owned by this client in wire order");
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

    const int nthreads = omp_get_max_threads();
    std::vector<std::unique_ptr<StringOTARE>> ot_pool(nthreads);
    for (auto& ot : ot_pool) {
        ot = std::make_unique<StringOTARE>(8, 4);
        ot->Setup(false);
    }
    const auto& pp = ot_pool.front()->getParams();
    std::vector<std::unique_ptr<PermXOTARE>> pxt_pool;
    if (!pi.boundary_in.empty() || !pi.boundary_out.empty()) {
        for (int i = 0; i < nthreads; ++i) {
            auto pxt = std::make_unique<PermXOTARE>(8, 4);
            pxt->Setup(false);
            pxt_pool.push_back(std::move(pxt));
        }
    }
    auto start_ns = waitForBenchmarkStart("client-" + std::to_string(c));
    if (!start_ns) start_ns = monotonicNanos();

    ClientMetrics metrics;
    if (encodes_noise) {
        ScopedTimer timer(metrics.input_prepare_us);
        lcb::encodeNodeNoise(*increments, args.input_bits);
    }

    emp::block delta, mitccrh_seed;
    emp::block seeds[2];
    emp::PRG().random_block(seeds, 2);
    delta = emp::set_bit(seeds[0], 0);
    mitccrh_seed = seeds[1];
    if (args.verbose)
        std::cout << "[Client " << c << "] Delta+seed derived locally." << std::endl;

    emp::MITCCRH<8> garble_mitccrh;
    garble_mitccrh.setS(mitccrh_seed);

    std::map<int, emp::block> W0_wire;
    int n_inputs = (int)pi.owned_inputs.size();
    emp::PRG input_prg;
    for (int wire : pi.garbled_inputs) input_prg.random_block(&W0_wire[wire], 1);

    metrics.client_id = c;
    metrics.share_count = pi.shares;
    metrics.num_gates = pi.gate_end - pi.gate_start;
    metrics.num_input_wires = n_inputs;
    metrics.num_boundary_in = (int)pi.boundary_in.size();
    metrics.num_boundary_out = (int)pi.boundary_out.size();

    // ── Phase 1: Boundary handling (as consumer) ────────────────────────────
    {
        const int n_boundary = (int)pi.boundary_in.size();
        ScopedTimer bt(metrics.boundary_time_us);
        if (n_boundary > 0) {
            for (int base = 0; base < n_boundary; base += 128) {
                int count = std::min(128, n_boundary - base);
                std::vector<std::array<PXTSenderEnc,16>> encs(count);
                std::vector<emp::block> W0_dsts(count);
                #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 4)
                for (int i = 0; i < count; i++) {
                    int tid = omp_get_thread_num();
                    emp::PRG prg_bnd;
                    prg_bnd.random_block(&W0_dsts[i], 1);
                    emp::block W1_dst = W0_dsts[i] ^ delta;
                    uint8_t raw_dst0[16], raw_dst1[16];
                    memcpy(raw_dst0, &W0_dsts[i], 16);
                    memcpy(raw_dst1, &W1_dst, 16);
                    for (int j = 0; j < 16; j++) encs[i][j] = pxt_pool[tid]->EncodeSender(byteToBits(raw_dst0[j]), byteToBits(raw_dst1[j]));
                }
                for (int i = 0; i < count; i++) {
                    int wire = pi.boundary_in[base + i].first;
                    W0_wire[wire] = W0_dsts[i];
                    for (int j = 0; j < 16; j++) {
                        const auto& se = encs[i][j];
                        const auto tag = boundaryShareTag(c, wire, j, pi.num_wires);
                        relay.sendPair(*io, se.ot_enc.enc1, se.ot_enc.enc2, tag, packBoundaryMask(se.r), pi.shares, pp, metrics);
                    }
                }
            }
            metrics.boundary_are_bytes += (size_t)n_boundary * 16 * 2 * ENCODED_DATA_SIZE;
        }
    }
    // ── Phase 1b: Garble gates ──────────────────────────────────────────────
    std::vector<emp::block> garbled_tables;
    {
        ScopedTimer gt(metrics.garble_time_us);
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
    {
        ScopedTimer bt(metrics.boundary_time_us);
        int n_prod = (int)pi.boundary_out.size();
        for (int base = 0; base < n_prod; base += 128) {
            int count = std::min(128, n_prod - base);
            std::vector<std::array<PXTReceiverEnc,16>> encs(count);
            #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 4)
            for (int i = 0; i < count; i++) {
                int tid = omp_get_thread_num();
                auto [wire, consumer] = pi.boundary_out[base + i];
                emp::block W0_w = W0_wire.at(wire);
                int perm_bit = emp::getLSB(W0_w);
                auto Kp0 = perm_bit ? (W0_w ^ delta) : W0_w;
                auto Kp1 = perm_bit ? W0_w : (W0_w ^ delta);
                emp::block H_Kp0 = hashBoundaryLabel(Kp0, wire, consumer);
                emp::block H_Kp1 = hashBoundaryLabel(Kp1, wire, consumer);
                uint8_t raw_HKp0[16], raw_HKp1[16];
                memcpy(raw_HKp0, &H_Kp0, 16);
                memcpy(raw_HKp1, &H_Kp1, 16);
                for (int j = 0; j < 16; j++) encs[i][j] = pxt_pool[tid]->EncodeReceiver(perm_bit, byteToBits(raw_HKp0[j]), byteToBits(raw_HKp1[j]));
            }
            for (int i = 0; i < count; i++) {
                auto [wire, consumer] = pi.boundary_out[base + i];
                for (int j = 0; j < 16; j++) {
                    const auto& re = encs[i][j];
                    const auto tag = boundaryShareTag(consumer, wire, j, pi.num_wires);
                    relay.sendPair(*io, re.ot_enc.enc1, re.ot_enc.enc2, tag, packBoundaryMask(re.s_concat), pi.shares, pp, metrics);
                }
            }
        }
        metrics.boundary_are_bytes += (size_t)n_prod * 16 * 2 * ENCODED_DATA_SIZE;
    }

    // ── Send output decoding bits ──────────────────────────────────────────
    sendInt(io, (int)pi.output_wires.size());
    for (int w : pi.output_wires) {
        sendInt(io, w);
        sendBool(io, emp::getLSB(W0_wire.at(w)));
    }

    // ── Compute and send OT-ARE encodings for input wires ───────────────────
    io->flush();
    sendShuffledInputs(*io, relay, pi, args.input_bits, W0_wire, delta, pp, ot_pool, metrics);
    io->flush();
    relay.finish();
    const double online_s = double(monotonicNanos() - start_ns) / 1e9;
    metrics.wire_total_bytes = io->counter + relay.wire_bytes();

    relay.report(c, metrics, io->counter, online_s);
    if (const char* directory = std::getenv("ARE_BENCHMARK_SYNC")) {
        auto result = readExperiment(args.setup);
        result.circuit_gates = pi.num_gates;
        std::ofstream csv(std::filesystem::path(directory) / ("client-" + std::to_string(c) + ".csv"));
        csv << CSV_HEADER << '\n';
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

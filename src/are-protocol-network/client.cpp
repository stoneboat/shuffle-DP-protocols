#include "net_serialize.h"
#include "gc_protocol.h"
#ifdef ARE_SHUFFLER_PREFLIGHT
#include "../secure-shuffler/integration/client_sink.h"
#endif
#include <iostream>
#include <cstring>
#include <memory>
#include <array>
#include <random>
#ifdef _OPENMP
#include <omp.h>
#endif

struct ClientArgs {
    std::string host = "127.0.0.1";
    int base_port = 12345;
    int client_id = 0;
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
        else if ((arg == "--input") && i+1 < argc) a.input_bits = argv[++i];
        else if (arg == "-q") a.verbose = false;
    }
    return a;
}

int main(int argc, char** argv) {
    ClientArgs args = parseArgs(argc, argv);
    int c = args.client_id;

    // Connect to evaluator
    if (args.verbose)
        std::cout << "[Client " << c << "] Connecting to " << args.host
                  << ":" << (args.base_port + c) << std::endl;
    emp::NetIO* io = new emp::NetIO(args.host.c_str(), args.base_port + c, /*quiet=*/true);
    if (args.verbose) std::cout << "[Client " << c << "] Connected." << std::endl;

    // ── Phase 0: Receive partition info ──────────────────────────────────────
    PartitionInfo pi = recvPartitionInfo(io);
    assert(pi.client_id == c);
#ifdef ARE_SHUFFLER_PREFLIGHT
    if (pi.shares < 2) throw std::invalid_argument("shuffler preflight requires split shares");
    secure_shuffler::integration::ClientSink relay(io, args.host.c_str(), args.base_port + pi.num_clients + c);
    auto* share_io = &relay;
    auto phase_int = [&](int value) { relay.send_phase_int(io, value); };
    auto phase_flush = [&] { relay.flush_phase(io); };
    auto wire_id = [](int) {};  // Tags travel inside sealed share records.
#else
    auto* share_io = io;
    auto phase_int = [&](int value) { sendInt(io, value); };
    auto phase_flush = [&] { io->flush(); };
    auto wire_id = phase_int;
#endif
    if (args.verbose) {
        std::cout << "[Client " << c << "] Partition: inputs [" << pi.inp_start << "," << pi.inp_end << ")  gates [" << pi.gate_start << "," << pi.gate_end << ")" << "  boundary_in=" << pi.boundary_in.size() << "  boundary_out=" << pi.boundary_out.size() << "  output_wires=" << pi.output_wires.size() << std::endl;
    }

    emp::block delta, mitccrh_seed;
    deriveDeltaAndSeed(delta, mitccrh_seed);
    if (args.verbose)
        std::cout << "[Client " << c << "] Delta+seed derived locally." << std::endl;

    emp::MITCCRH<8> garble_mitccrh;
    garble_mitccrh.setS(mitccrh_seed);

    StringOTARE ot_input(8, 4);
    ot_input.Setup(/*build_table=*/false);

    int n_inputs = pi.inp_end - pi.inp_start;
    std::vector<emp::block> W0_inputs(n_inputs);
    if (n_inputs > 0) {
        emp::PRG prg_inp;
        prg_inp.random_block(W0_inputs.data(), n_inputs);
    }

    std::map<int, emp::block> W0_wire;
    for (int i = 0; i < n_inputs; i++)
        W0_wire[pi.inp_start + i] = W0_inputs[i];

    std::vector<int> my_input_bits(n_inputs);
    if (!args.input_bits.empty() && (int)args.input_bits.size() >= n_inputs) {
        for (int i = 0; i < n_inputs; i++)
            my_input_bits[i] = args.input_bits[i] - '0';
    } else {
        std::mt19937 rng(42 + c);
        std::uniform_int_distribution<int> bit_dist(0, 1);
        for (int i = 0; i < n_inputs; i++)
            my_input_bits[i] = bit_dist(rng);
    }

    // Metrics
    ClientMetrics metrics;
    metrics.client_id = c;
    metrics.share_count = pi.shares;
    metrics.num_gates = pi.gate_end - pi.gate_start;
    metrics.num_input_wires = n_inputs;
    metrics.num_boundary_in = (int)pi.boundary_in.size();
    metrics.num_boundary_out = (int)pi.boundary_out.size();
    uint64_t wire_snap_start = io->counter;

    // ── Phase 1: Boundary handling (as consumer) ────────────────────────────
    int nthreads = 1;
#ifdef _OPENMP
    nthreads = omp_get_max_threads();
#endif
    std::vector<std::unique_ptr<PermXOTARE>> pxt_pool(nthreads);
    {
        int n_boundary = recvInt(io);
        if (n_boundary != (int)pi.boundary_in.size()) throw std::runtime_error("Boundary count mismatch");
        ScopedTimer bt(metrics.boundary_time_us);
        if (n_boundary || !pi.boundary_out.empty()) {
            for (auto& pxt : pxt_pool) {
                pxt.reset(new PermXOTARE(8, 4));
                pxt->Setup(/*build_table=*/false);
            }
        }
        if (n_boundary > 0) {
            phase_int(n_boundary);
            for (int base = 0; base < n_boundary; base += 128) {
                int count = std::min(128, n_boundary - base);
                std::vector<std::array<PXTSenderEnc,16>> encs(count);
                std::vector<emp::block> W0_dsts(count);
                #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 4)
                for (int i = 0; i < count; i++) {
                    int tid = 0;
                #ifdef _OPENMP
                    tid = omp_get_thread_num();
                #endif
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
                    wire_id(wire);
                    for (int j = 0; j < 16; j++) {
                        const auto& se = encs[i][j];
                        sendBoundaryEncodingShares(share_io, se.ot_enc.enc1, se.ot_enc.enc2, packBoundaryMask(se.r), boundaryShareTag(c, wire, j, pi.num_wires), pi.shares, ot_input.getParams(), metrics);
                    }
                }
            }
            metrics.boundary_are_bytes += (size_t)n_boundary * 16 * 2 * ENCODED_DATA_SIZE;
            phase_flush();
        }
    }
    recvInt(io);
    uint64_t wire_snap_after_boundary_consumer = io->counter;
    metrics.wire_boundary_bytes = wire_snap_after_boundary_consumer - wire_snap_start;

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
    sendInt(io, (int)garbled_tables.size());
    if (!garbled_tables.empty())
        io->send_block(garbled_tables.data(), (int)garbled_tables.size());
    metrics.wire_garble_bytes = io->counter - wire_snap_before_garble_send;

    // ── Send boundary producer data ─────────────────────────────────────────
    uint64_t wire_snap_before_producer = io->counter;
    {
        ScopedTimer bt(metrics.boundary_time_us);
        int n_prod = (int)pi.boundary_out.size();
        phase_int(n_prod);
        for (int base = 0; base < n_prod; base += 128) {
            int count = std::min(128, n_prod - base);
            std::vector<std::array<PXTReceiverEnc,16>> encs(count);
            #pragma omp parallel for num_threads(nthreads) schedule(dynamic, 4)
            for (int i = 0; i < count; i++) {
                int tid = 0;
            #ifdef _OPENMP
                tid = omp_get_thread_num();
            #endif
                int wire = pi.boundary_out[base + i].first;
                emp::block W0_w = W0_wire.at(wire);
                int perm_bit = emp::getLSB(W0_w);
                emp::block H_Kp0 = hashBlock(perm_bit ? (W0_w ^ delta) : W0_w);
                emp::block H_Kp1 = hashBlock(perm_bit ? W0_w : (W0_w ^ delta));
                uint8_t raw_HKp0[16], raw_HKp1[16];
                memcpy(raw_HKp0, &H_Kp0, 16);
                memcpy(raw_HKp1, &H_Kp1, 16);
                for (int j = 0; j < 16; j++) encs[i][j] = pxt_pool[tid]->EncodeReceiver(perm_bit, byteToBits(raw_HKp0[j]), byteToBits(raw_HKp1[j]));
            }
            for (int i = 0; i < count; i++) {
                auto [wire, consumer] = pi.boundary_out[base + i];
                wire_id(wire);
                wire_id(consumer);
                for (int j = 0; j < 16; j++) {
                    const auto& re = encs[i][j];
                    sendBoundaryEncodingShares(share_io, re.ot_enc.enc1, re.ot_enc.enc2, packBoundaryMask(re.s_concat), boundaryShareTag(consumer, wire, j, pi.num_wires), pi.shares, ot_input.getParams(), metrics);
                }
            }
        }
        metrics.boundary_are_bytes += (size_t)n_prod * 16 * 2 * ENCODED_DATA_SIZE;
    }
    metrics.wire_boundary_bytes += io->counter - wire_snap_before_producer;

    // ── Send output W0 labels ───────────────────────────────────────────────
    sendInt(io, (int)pi.output_wires.size());
    for (int w : pi.output_wires) {
        sendInt(io, w);
        sendBlock(io, W0_wire[w]);
    }

    // ── Compute and send OT-ARE encodings for input wires ───────────────────
    {
        ScopedTimer ot_t(metrics.ot_are_time_us);

        // Compute all encodings in parallel into a buffer, then send sequentially.
        struct InputWireEnc {
            int w;
            SenderEncoding se[16];
            ReceiverEncoding re[16];
        };
        std::vector<InputWireEnc> inp_encs(n_inputs);
        int nthreads = 1;
    #ifdef _OPENMP
        nthreads = omp_get_max_threads();
    #endif
        std::vector<std::unique_ptr<StringOTARE>> ot_pool(nthreads);
        for (int t = 0; t < nthreads; t++) {
            ot_pool[t] = std::unique_ptr<StringOTARE>(new StringOTARE(8, 4));
            ot_pool[t]->Setup(/*build_table=*/false);
        }

        #pragma omp parallel num_threads(nthreads)
        {
            int tid = 0;
        #ifdef _OPENMP
            tid = omp_get_thread_num();
        #endif
            StringOTARE& local_ot = *ot_pool[tid];

            #pragma omp for schedule(dynamic, 4)
            for (int i = 0; i < n_inputs; i++) {
                int w = pi.inp_start + i;
                int bit = my_input_bits[i];
                emp::block W0 = W0_inputs[i];
                emp::block W1 = W0 ^ delta;

                uint8_t raw0[16], raw1[16];
                memcpy(raw0, &W0, 16);
                memcpy(raw1, &W1, 16);

                inp_encs[i].w = w;
                for (int j = 0; j < 16; j++) {
                    inp_encs[i].se[j] = local_ot.EncodeSender(byteToBits(raw0[j]), byteToBits(raw1[j]));
                    inp_encs[i].re[j] = local_ot.EncodeReceiver(bit);
                }
            }
        }

        uint64_t wire_snap_before_ot_send = io->counter;
        phase_int(n_inputs);
        for (int i = 0; i < n_inputs; i++) {
            wire_id(inp_encs[i].w);
            for (int j = 0; j < 16; j++) {
                if (pi.shares > 1) {
                    ScopedTimer share_t(metrics.share_time_us);
                    sendInputEncodingShares(share_io, inp_encs[i].se[j], inp_encs[i].re[j], (uint64_t)inp_encs[i].w * 16 + j, pi.shares, ot_input.getParams());
                    metrics.share_messages += pi.shares;
                    metrics.share_bytes += pi.shares * INPUT_SHARE_BYTES;
                } else {
                    sendSenderEncoding(io, inp_encs[i].se[j]);
                    sendReceiverEncoding(io, inp_encs[i].re[j]);
                }
            }
        }
        metrics.ot_are_bytes      += (size_t)n_inputs * 16 * (2 * 480 + 2 * 480);
        metrics.wire_ot_are_bytes  = io->counter - wire_snap_before_ot_send;
    }
    metrics.wire_total_bytes = io->counter - wire_snap_start;

#ifdef ARE_SHUFFLER_PREFLIGHT
    relay.finish();
#endif

    // ── Send metrics ────────────────────────────────────────────────────────
    sendClientMetrics(io, metrics);
    io->flush();
#ifdef ARE_SHUFFLER_PREFLIGHT
    relay.report(c, metrics, io->counter);
#endif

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

    delete io;
    return 0;
}

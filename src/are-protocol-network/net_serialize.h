#pragma once

#include <emp-tool/emp-tool.h>
#include <vector>
#include <set>
#include <map>
#include <string>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <time.h>
#include <unistd.h>
#include <stdexcept>
#include "ot/rabin_ot_are.h"
#include "ot/string_ot_are.h"
#include "ot/permxor_are.h"
#include "metrics.h"

// ── Message types ────────────────────────────────────────────────────────────
enum MsgType : uint32_t {
    MSG_PARTITION_INFO    = 1,
    MSG_SETUP             = 2,
    MSG_GARBLED_TABLES    = 3,
    MSG_BOUNDARY_PROD     = 4,
    MSG_BOUNDARY_HASH_INFO= 5,
    MSG_BOUNDARY_RESULT   = 6,
    MSG_BOUNDARY_DONE     = 7,
    MSG_OT_ARE_ENCS       = 8,
    MSG_OUTPUT_W0         = 9,
    MSG_CLIENT_METRICS    = 10,
};

// ── mcl serialization sizes (BN254) ─────────────────────────────────────────
static constexpr size_t G1_SERIAL_SIZE = 32;
static constexpr size_t G2_SERIAL_SIZE = 64;
static constexpr size_t GT_SERIAL_SIZE = 384;
static constexpr size_t ENCODED_DATA_SIZE = G1_SERIAL_SIZE + G2_SERIAL_SIZE + GT_SERIAL_SIZE; // 480

// ── Partition information sent to each client ───────────────────────────────
struct PartitionInfo {
    int shares = 2;
    int num_clients;
    int client_id;
    int total_inputs;
    int num_wires;
    int num_gates;
    int out_n;
    int out_base;
    int gate_start;
    int gate_end;

    // Boundary wires this client needs (as consumer) — wire_id and producing client
    std::vector<std::pair<int,int>> boundary_in;  // (wire_id, producer_client_id)
    // Boundary wires this client produces (as producer) for later clients
    std::vector<std::pair<int,int>> boundary_out; // (wire_id, consumer_client_id)
    // Output wires owned by this client
    std::vector<int> output_wires;

    // Full gate data for this client's gate range: 4 ints per gate
    std::vector<int> gate_data;
    std::vector<int> owned_inputs, garbled_inputs;
    std::vector<std::pair<int, int>> input_selections;
};

// ── Compute partition (extracted from gc_protocol.h runProtocol) ─────────────
struct GlobalPartition {
    int num_clients;
    int total_inputs;
    int out_n;
    int out_base;
    std::vector<int> inp_start, inp_end;
    std::vector<int> gate_start, gate_end;
    std::vector<int> wire_partition;
    // per-client boundary info
    std::vector<std::vector<std::pair<int,int>>> boundary_in;  // [client] -> [(wire, producer)]
    std::vector<std::vector<std::pair<int,int>>> boundary_out; // [client] -> [(wire, consumer)]
    std::vector<std::vector<int>> output_wires; // [client] -> [wire_ids]
};

inline GlobalPartition computePartition(emp::BristolFormat* circ, int num_clients, bool balanced) {
    GlobalPartition gp;
    gp.num_clients = num_clients;
    gp.total_inputs = circ->n1 + circ->n2;
    gp.out_n = circ->n3;
    gp.out_base = circ->num_wire - circ->n3;

    gp.inp_start.resize(num_clients);
    gp.inp_end.resize(num_clients);
    gp.gate_start.resize(num_clients);
    gp.gate_end.resize(num_clients);

    // Partition input wires
    if (balanced) {
        int base = gp.total_inputs / num_clients, rem = gp.total_inputs % num_clients;
        gp.inp_start[0] = 0;
        for (int i = 0; i < num_clients; i++) {
            gp.inp_end[i] = gp.inp_start[i] + base + (i < rem ? 1 : 0);
            if (i + 1 < num_clients) gp.inp_start[i + 1] = gp.inp_end[i];
        }
    } else {
        gp.inp_start[0] = 0;
        gp.inp_end[0] = gp.total_inputs;
        for (int i = 1; i < num_clients; i++) {
            gp.inp_start[i] = gp.total_inputs;
            gp.inp_end[i] = gp.total_inputs;
        }
    }

    // Partition gates
    if (balanced) {
        int base = circ->num_gate / num_clients, rem = circ->num_gate % num_clients;
        gp.gate_start[0] = 0;
        for (int i = 0; i < num_clients; i++) {
            gp.gate_end[i] = gp.gate_start[i] + base + (i < rem ? 1 : 0);
            if (i + 1 < num_clients) gp.gate_start[i + 1] = gp.gate_end[i];
        }
    } else {
        gp.gate_start[0] = 0;
        gp.gate_end[0] = circ->num_gate;
        for (int i = 1; i < num_clients; i++) {
            gp.gate_start[i] = circ->num_gate;
            gp.gate_end[i] = circ->num_gate;
        }
    }

    // Wire partition
    gp.wire_partition.assign(circ->num_wire, -1);
    for (int c = 0; c < num_clients; c++)
        for (int w = gp.inp_start[c]; w < gp.inp_end[c]; w++)
            gp.wire_partition[w] = c;
    for (int c = 0; c < num_clients; c++)
        for (int g = gp.gate_start[c]; g < gp.gate_end[c]; g++)
            gp.wire_partition[circ->gates[4*g+2]] = c;

    // Boundary wires
    gp.boundary_in.resize(num_clients);
    gp.boundary_out.resize(num_clients);
    for (int c = 0; c < num_clients; c++) {
        std::set<int> need;
        for (int g = gp.gate_start[c]; g < gp.gate_end[c]; g++) {
            int in0 = circ->gates[4*g+0], in1 = circ->gates[4*g+1];
            if (gp.wire_partition[in0] >= 0 && gp.wire_partition[in0] != c) need.insert(in0);
            if (gp.wire_partition[in1] >= 0 && gp.wire_partition[in1] != c) need.insert(in1);
        }
        for (int w : need) {
            int producer = gp.wire_partition[w];
            gp.boundary_in[c].push_back({w, producer});
            gp.boundary_out[producer].push_back({w, c});
        }
    }

    // Output wires
    gp.output_wires.resize(num_clients);
    for (int i = 0; i < gp.out_n; i++) {
        int w = gp.out_base + i;
        int owner = gp.wire_partition[w];
        if (owner >= 0) gp.output_wires[owner].push_back(w);
    }

    return gp;
}

enum PartitionMode {
    PART_TOPOLOGICAL_BALANCED = 0,
    PART_UNBALANCED           = 1,
    PART_NONXOR_BALANCED      = 2,
    PART_MIN_CUT              = 3,
    PART_MIN_MAX_IN           = 4,
};

inline std::string partitionModeName(PartitionMode m) {
    switch (m) {
        case PART_TOPOLOGICAL_BALANCED: return "topo_bal";
        case PART_UNBALANCED:           return "unbal";
        case PART_NONXOR_BALANCED:      return "nonxor_bal";
        case PART_MIN_CUT:              return "min_cut";
        case PART_MIN_MAX_IN:           return "min_max_in";
    }
    return "unknown";
}

inline PartitionMode parsePartitionMode(const std::string& s) {
    if (s == "topo_bal" || s == "balanced" || s == "bal" || s == "topo")
        return PART_TOPOLOGICAL_BALANCED;
    if (s == "unbal" || s == "unbalanced")
        return PART_UNBALANCED;
    if (s == "nonxor_bal" || s == "nonxor" || s == "and_bal")
        return PART_NONXOR_BALANCED;
    if (s == "min_cut" || s == "mincut" || s == "cut")
        return PART_MIN_CUT;
    if (s == "min_max_in" || s == "minmax_in" || s == "minmax" || s == "min_max" || s == "mmi")
        return PART_MIN_MAX_IN;
    return PART_TOPOLOGICAL_BALANCED;
}

inline void fillGlobalPartitionFromCuts(GlobalPartition& gp, emp::BristolFormat* circ, const std::vector<int>& inp_start, const std::vector<int>& inp_end, const std::vector<int>& gate_start, const std::vector<int>& gate_end) {
    int num_clients = (int)inp_start.size();
    gp.num_clients  = num_clients;
    gp.total_inputs = circ->n1 + circ->n2;
    gp.out_n        = circ->n3;
    gp.out_base     = circ->num_wire - circ->n3;
    gp.inp_start    = inp_start;
    gp.inp_end      = inp_end;
    gp.gate_start   = gate_start;
    gp.gate_end     = gate_end;

    gp.wire_partition.assign(circ->num_wire, -1);
    for (int c = 0; c < num_clients; c++)
        for (int w = inp_start[c]; w < inp_end[c]; w++)
            gp.wire_partition[w] = c;
    for (int c = 0; c < num_clients; c++)
        for (int g = gate_start[c]; g < gate_end[c]; g++)
            gp.wire_partition[circ->gates[4*g+2]] = c;

    gp.boundary_in.assign(num_clients, {});
    gp.boundary_out.assign(num_clients, {});
    for (int c = 0; c < num_clients; c++) {
        std::set<int> need;
        for (int g = gate_start[c]; g < gate_end[c]; g++) {
            int in0 = circ->gates[4*g+0], in1 = circ->gates[4*g+1];
            if (gp.wire_partition[in0] >= 0 && gp.wire_partition[in0] != c) need.insert(in0);
            if (gp.wire_partition[in1] >= 0 && gp.wire_partition[in1] != c) need.insert(in1);
        }
        for (int w : need) {
            int producer = gp.wire_partition[w];
            gp.boundary_in[c].push_back({w, producer});
            gp.boundary_out[producer].push_back({w, c});
        }
    }

    gp.output_wires.assign(num_clients, {});
    for (int i = 0; i < gp.out_n; i++) {
        int w = gp.out_base + i;
        int owner = gp.wire_partition[w];
        if (owner >= 0) gp.output_wires[owner].push_back(w);
    }
}

// Equal-size input partition shared by all extended modes.
inline void balancedInputCuts(int total_inputs, int num_clients, std::vector<int>& inp_start, std::vector<int>& inp_end) {
    inp_start.assign(num_clients, 0);
    inp_end.assign(num_clients, 0);
    int base = total_inputs / num_clients, rem = total_inputs % num_clients;
    inp_start[0] = 0;
    for (int c = 0; c < num_clients; c++) {
        inp_end[c] = inp_start[c] + base + (c < rem ? 1 : 0);
        if (c + 1 < num_clients) inp_start[c+1] = inp_end[c];
    }
}

// Paper Def 7.2: Balanced non-XOR weighted n-way partition.
inline GlobalPartition computePartitionNonXOR(emp::BristolFormat* circ, int num_clients) {
    GlobalPartition gp;
    int total_inputs = circ->n1 + circ->n2;
    int num_gate     = circ->num_gate;

    std::vector<int> inp_start, inp_end;
    balancedInputCuts(total_inputs, num_clients, inp_start, inp_end);

    std::vector<int> gate_start(num_clients, 0), gate_end(num_clients, 0);

    if (num_gate == 0 || num_clients == 1) {
        gate_end[num_clients - 1] = num_gate;
        fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
        return gp;
    }

    // prefix_nonxor[g] = # of non-XOR/non-NOT gates in [0, g)
    std::vector<int> prefix_nonxor(num_gate + 1, 0);
    for (int g = 0; g < num_gate; g++) {
        int type = circ->gates[4*g+3];
        bool is_nonxor = (type != XOR_GATE && type != NOT_GATE);
        prefix_nonxor[g+1] = prefix_nonxor[g] + (is_nonxor ? 1 : 0);
    }
    int total_nonxor = prefix_nonxor[num_gate];

    // If there are no non-XOR gates at all, fall back to gate-count balance.
    if (total_nonxor == 0) {
        int base = num_gate / num_clients, rem = num_gate % num_clients;
        gate_start[0] = 0;
        for (int c = 0; c < num_clients; c++) {
            gate_end[c] = gate_start[c] + base + (c < rem ? 1 : 0);
            if (c + 1 < num_clients) gate_start[c+1] = gate_end[c];
        }
        fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
        return gp;
    }

    gate_start[0] = 0;
    for (int c = 0; c < num_clients; c++) {
        if (c == num_clients - 1) {
            gate_end[c] = num_gate;
        } else {
            int target = (int)std::round((double)(c+1) * total_nonxor / num_clients);
            auto it = std::lower_bound(prefix_nonxor.begin() + gate_start[c],
                                       prefix_nonxor.end(), target);
            int p = (int)(it - prefix_nonxor.begin());
            int min_p = gate_start[c] + 1;
            int max_p = num_gate - (num_clients - 1 - c);
            if (p < min_p) p = min_p;
            if (p > max_p) p = max_p;
            gate_end[c] = p;
            gate_start[c+1] = p;
        }
    }

    fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
    return gp;
}

// Paper Problem 1: Balanced non-XOR min-cut partitioning.
inline GlobalPartition computePartitionMinCut(emp::BristolFormat* circ, int num_clients,
                                              double gamma = 0.2) {
    GlobalPartition gp;
    int total_inputs = circ->n1 + circ->n2;
    int num_gate     = circ->num_gate;

    std::vector<int> inp_start, inp_end;
    balancedInputCuts(total_inputs, num_clients, inp_start, inp_end);

    std::vector<int> gate_start(num_clients, 0), gate_end(num_clients, 0);

    if (num_gate == 0 || num_clients == 1) {
        gate_end[num_clients - 1] = num_gate;
        fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
        return gp;
    }

    std::vector<int> wire_producer(circ->num_wire, -1);
    for (int g = 0; g < num_gate; g++)
        wire_producer[circ->gates[4*g+2]] = g;

    std::vector<int> diff(num_gate + 2, 0);
    for (int v = 0; v < num_gate; v++) {
        int in0 = circ->gates[4*v+0], in1 = circ->gates[4*v+1];
        int t   = circ->gates[4*v+3];
        int u0 = wire_producer[in0];
        if (u0 >= 0 && u0 < v) { diff[u0+1] += 1; diff[v+1] -= 1; }
        if (t != NOT_GATE) {
            int u1 = wire_producer[in1];
            if (u1 >= 0 && u1 < v) { diff[u1+1] += 1; diff[v+1] -= 1; }
        }
    }
    std::vector<int> crossings(num_gate + 2, 0);
    int run = 0;
    for (int p = 0; p <= num_gate + 1; p++) { run += diff[p]; crossings[p] = run; }

    // Non-XOR prefix.
    std::vector<int> prefix_nonxor(num_gate + 1, 0);
    for (int g = 0; g < num_gate; g++) {
        int type = circ->gates[4*g+3];
        bool is_nonxor = (type != XOR_GATE && type != NOT_GATE);
        prefix_nonxor[g+1] = prefix_nonxor[g] + (is_nonxor ? 1 : 0);
    }
    int total_nonxor = prefix_nonxor[num_gate];

    // If there are no non-XOR gates, balance by gate count instead.
    int weight_unit = (total_nonxor > 0) ? 1 : 0;
    std::vector<int>& prefix_w = prefix_nonxor;
    int total_w = total_nonxor;
    std::vector<int> prefix_count;
    if (weight_unit == 0) {
        prefix_count.resize(num_gate + 1);
        for (int g = 0; g <= num_gate; g++) prefix_count[g] = g;
        prefix_w = prefix_count;
        total_w = num_gate;
    }

    gate_start[0] = 0;
    for (int c = 0; c < num_clients - 1; c++) {
        double target = (double)(c+1) * total_w / num_clients;
        double tol    = gamma * total_w / (2.0 * num_clients);
        int lo_target = std::max(0, (int)std::ceil(target - tol));
        int hi_target = (int)std::floor(target + tol);
        // Window must cover at least one feasible position.
        if (hi_target < lo_target) hi_target = lo_target;

        int seg_lo = gate_start[c] + 1;
        int seg_hi = num_gate - (num_clients - 1 - c);
        if (seg_hi < seg_lo) seg_hi = seg_lo;

        // Find p range where prefix_w[p] ∈ [lo_target, hi_target].
        auto it_lo = std::lower_bound(prefix_w.begin() + seg_lo, prefix_w.begin() + seg_hi + 1, lo_target);
        auto it_hi = std::upper_bound(prefix_w.begin() + seg_lo, prefix_w.begin() + seg_hi + 1, hi_target);
        int p_lo = (int)(it_lo - prefix_w.begin());
        int p_hi = (int)(it_hi - prefix_w.begin()) - 1;
        if (p_lo < seg_lo) p_lo = seg_lo;
        if (p_hi > seg_hi) p_hi = seg_hi;
        if (p_hi < p_lo) p_hi = p_lo;

        // Pick p ∈ [p_lo, p_hi] minimising crossings[p].
        int best_p = p_lo, best_cr = crossings[p_lo];
        for (int p = p_lo + 1; p <= p_hi; p++) {
            if (crossings[p] < best_cr) { best_cr = crossings[p]; best_p = p; }
        }
        gate_end[c] = best_p;
        gate_start[c+1] = best_p;
    }
    gate_end[num_clients - 1] = num_gate;

    fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
    return gp;
}

// Paper Problem 2 (with μ_in): Balanced non-XOR min-max boundary partitioning.
inline GlobalPartition computePartitionMinMaxBoundary(emp::BristolFormat* circ, int num_clients, double gamma = 0.2) {
    GlobalPartition gp = computePartitionMinCut(circ, num_clients, gamma);
    if (num_clients <= 1 || circ->num_gate == 0) return gp;

    int num_gate = circ->num_gate;

    // prefix non-XOR for feasibility windows (mirrors min-cut / non-XOR modes)
    std::vector<int> prefix_nonxor(num_gate + 1, 0);
    for (int g = 0; g < num_gate; g++) {
        int type = circ->gates[4*g+3];
        bool is_nonxor = (type != XOR_GATE && type != NOT_GATE);
        prefix_nonxor[g+1] = prefix_nonxor[g] + (is_nonxor ? 1 : 0);
    }
    int total_nonxor = prefix_nonxor[num_gate];
    std::vector<int> prefix_count;
    std::vector<int>* prefix_w_ptr = &prefix_nonxor;
    int total_w = total_nonxor;
    if (total_nonxor == 0) {
        prefix_count.resize(num_gate + 1);
        for (int g = 0; g <= num_gate; g++) prefix_count[g] = g;
        prefix_w_ptr = &prefix_count;
        total_w = num_gate;
    }
    std::vector<int>& prefix_w = *prefix_w_ptr;

    std::vector<int> gate_start = gp.gate_start;
    std::vector<int> gate_end   = gp.gate_end;
    const std::vector<int>& inp_start = gp.inp_start;
    const std::vector<int>& inp_end   = gp.inp_end;

    auto recomputeBoundaryIn = [&](const std::vector<int>& gs,
                                   const std::vector<int>& ge) -> std::vector<int> {
        std::vector<int> wp(circ->num_wire, -1);
        for (int c = 0; c < num_clients; c++)
            for (int w = inp_start[c]; w < inp_end[c]; w++) wp[w] = c;
        for (int c = 0; c < num_clients; c++)
            for (int g = gs[c]; g < ge[c]; g++) wp[circ->gates[4*g+2]] = c;

        std::vector<int> counts(num_clients, 0);
        std::vector<int> last_seen(circ->num_wire, -1);
        for (int c = 1; c < num_clients; c++) {
            for (int g = gs[c]; g < ge[c]; g++) {
                int in0 = circ->gates[4*g+0];
                int in1 = circ->gates[4*g+1];
                int t   = circ->gates[4*g+3];
                if (wp[in0] >= 0 && wp[in0] < c && last_seen[in0] != c) {
                    last_seen[in0] = c; counts[c]++;
                }
                if (t != NOT_GATE && wp[in1] >= 0 && wp[in1] < c && last_seen[in1] != c) {
                    last_seen[in1] = c; counts[c]++;
                }
            }
        }
        return counts;
    };

    auto windowForCut = [&](int c, const std::vector<int>& gs) -> std::pair<int,int> {
        // Cut c is the boundary between client c-1 and c (gate_end[c-1]==gate_start[c]).
        double target = (double)c * total_w / num_clients;
        double tol    = gamma * total_w / (2.0 * num_clients);
        int lo_target = std::max(0, (int)std::ceil(target - tol));
        int hi_target = (int)std::floor(target + tol);
        if (hi_target < lo_target) hi_target = lo_target;

        int seg_lo = gs[c-1] + 1;
        int seg_hi = num_gate - (num_clients - c);
        if (seg_hi < seg_lo) seg_hi = seg_lo;

        auto it_lo = std::lower_bound(prefix_w.begin() + seg_lo,
                                      prefix_w.begin() + seg_hi + 1, lo_target);
        auto it_hi = std::upper_bound(prefix_w.begin() + seg_lo,
                                      prefix_w.begin() + seg_hi + 1, hi_target);
        int p_lo = (int)(it_lo - prefix_w.begin());
        int p_hi = (int)(it_hi - prefix_w.begin()) - 1;
        if (p_lo < seg_lo) p_lo = seg_lo;
        if (p_hi > seg_hi) p_hi = seg_hi;
        if (p_hi < p_lo) p_hi = p_lo;
        return {p_lo, p_hi};
    };

    auto vecMax = [](const std::vector<int>& v) {
        int m = 0; for (int x : v) if (x > m) m = x; return m;
    };

    if (auto topo = computePartition(circ, num_clients, true); vecMax(recomputeBoundaryIn(topo.gate_start, topo.gate_end)) < vecMax(recomputeBoundaryIn(gate_start, gate_end))) { gate_start = topo.gate_start; gate_end = topo.gate_end; }

    std::vector<int> cur_counts = recomputeBoundaryIn(gate_start, gate_end);
    int cur_max = vecMax(cur_counts);

    const int max_passes           = 6;
    const int interior_candidates  = 10;

    for (int pass = 0; pass < max_passes; pass++) {
        bool improved = false;
        for (int c = 1; c < num_clients; c++) {
            auto [p_lo, p_hi] = windowForCut(c, gate_start);
            int cur_p = gate_start[c];

            std::vector<int> cands = {cur_p, p_lo, p_hi};
            int span = p_hi - p_lo;
            if (span > 0) {
                int step = std::max(1, span / std::max(1, interior_candidates));
                for (int p = p_lo; p <= p_hi; p += step) cands.push_back(p);
            }
            std::sort(cands.begin(), cands.end());
            cands.erase(std::unique(cands.begin(), cands.end()), cands.end());

            int best_p   = cur_p;
            int best_max = cur_max;
            std::vector<int> best_counts = cur_counts;
            for (int p : cands) {
                if (p == cur_p) continue;
                std::vector<int> gs = gate_start, ge = gate_end;
                gs[c]   = p;
                ge[c-1] = p;
                std::vector<int> cnts = recomputeBoundaryIn(gs, ge);
                int m = vecMax(cnts);
                if (m < best_max) {
                    best_max    = m;
                    best_p      = p;
                    best_counts = std::move(cnts);
                }
            }
            if (best_p != cur_p) {
                gate_end[c-1] = best_p;
                gate_start[c] = best_p;
                cur_counts    = std::move(best_counts);
                cur_max       = best_max;
                improved = true;
            }
        }
        if (!improved) break;
    }

    GlobalPartition out;
    fillGlobalPartitionFromCuts(out, circ, inp_start, inp_end, gate_start, gate_end);
    return out;
}

// Unified dispatch.
inline GlobalPartition computePartitionByMode(emp::BristolFormat* circ, int num_clients, PartitionMode mode, double gamma = 0.2) {
    switch (mode) {
        case PART_TOPOLOGICAL_BALANCED: return computePartition(circ, num_clients, true);
        case PART_UNBALANCED:           return computePartition(circ, num_clients, false);
        case PART_NONXOR_BALANCED:      return computePartitionNonXOR(circ, num_clients);
        case PART_MIN_CUT:              return computePartitionMinCut(circ, num_clients, gamma);
        case PART_MIN_MAX_IN:           return computePartitionMinMaxBoundary(circ, num_clients, gamma);
    }
    return computePartition(circ, num_clients, true);
}

// Sum of |boundary_in[c]| across clients
inline int totalBoundaryPins(const GlobalPartition& gp) {
    int s = 0;
    for (auto& v : gp.boundary_in) s += (int)v.size();
    return s;
}

struct ShuffledInputs {
    std::vector<std::vector<int>> owned, garbled;
    std::vector<std::vector<std::pair<int, int>>> selections;
};

inline ShuffledInputs planShuffledInputs(GlobalPartition& gp, const emp::BristolFormat& circ,
                                         const std::vector<int>& owners) {
    ShuffledInputs plan;
    plan.owned.resize(gp.num_clients);
    plan.garbled.resize(gp.num_clients);
    plan.selections.resize(gp.num_clients);
    for (int w = 0; w < gp.total_inputs; ++w)
        plan.owned[owners.at(w)].push_back(w);
    for (int c = 0; c < gp.num_clients; ++c) {
        auto primary = [&](const auto& edge) { return edge.first < gp.total_inputs; };
        auto& in = gp.boundary_in[c];
        auto& out = gp.boundary_out[c];
        in.erase(std::remove_if(in.begin(), in.end(), primary), in.end());
        out.erase(std::remove_if(out.begin(), out.end(), primary), out.end());

        std::set<int> inputs;
        for (int g = gp.gate_start[c]; g < gp.gate_end[c]; ++g) {
            const auto* gate = &circ.gates[4 * g];
            if (gate[0] < gp.total_inputs) inputs.insert(gate[0]);
            if (gate[3] != NOT_GATE && gate[1] < gp.total_inputs) inputs.insert(gate[1]);
        }
        for (int w : gp.output_wires[c])
            if (w < gp.total_inputs) inputs.insert(w);
        plan.garbled[c].assign(inputs.begin(), inputs.end());
        for (int w : inputs) plan.selections[owners[w]].push_back({w, c});
    }
    return plan;
}

inline emp::block hashBoundaryLabel(emp::block label, int wire, int consumer) {
    const uint64_t idx = (uint64_t(consumer) << 32) | uint32_t(wire);
    emp::Hash hash;
    hash.put(&idx, sizeof(idx));
    hash.put(&label, sizeof(label));
    char digest[emp::Hash::DIGEST_SIZE];
    hash.digest(digest);
    memcpy(&label, digest, sizeof(label));
    return label;
}

inline PartitionInfo makePartitionInfo(const GlobalPartition& gp, emp::BristolFormat* circ, int c) {
    PartitionInfo pi;
    pi.num_clients = gp.num_clients;
    pi.client_id = c;
    pi.total_inputs = gp.total_inputs;
    pi.num_wires = circ->num_wire;
    pi.num_gates = circ->num_gate;
    pi.out_n = gp.out_n;
    pi.out_base = gp.out_base;
    pi.gate_start = gp.gate_start[c];
    pi.gate_end = gp.gate_end[c];
    pi.boundary_in = gp.boundary_in[c];
    pi.boundary_out = gp.boundary_out[c];
    pi.output_wires = gp.output_wires[c];
    int ng = pi.gate_end - pi.gate_start;
    pi.gate_data.resize(ng * 4);
    for (int g = 0; g < ng; g++)
        for (int j = 0; j < 4; j++)
            pi.gate_data[g*4+j] = circ->gates[4*(pi.gate_start + g) + j];
    return pi;
}

// ── Low-level send/recv helpers ─────────────────────────────────────────────

template<typename IO>
inline void sendInt(IO* io, int v) {
    io->send_data(&v, sizeof(int));
}
template<typename IO>
inline int recvInt(IO* io) {
    int v; io->recv_data(&v, sizeof(int)); return v;
}
inline void sendUint32(emp::NetIO* io, uint32_t v) {
    io->send_data(&v, sizeof(uint32_t));
}
inline uint32_t recvUint32(emp::NetIO* io) {
    uint32_t v; io->recv_data(&v, sizeof(uint32_t)); return v;
}
inline void sendBool(emp::NetIO* io, bool v) {
    uint8_t b = v ? 1 : 0;
    io->send_data(&b, 1);
}
inline bool recvBool(emp::NetIO* io) {
    uint8_t b; io->recv_data(&b, 1); return b != 0;
}
inline void sendBlock(emp::NetIO* io, emp::block b) {
    io->send_block(&b, 1);
}
inline emp::block recvBlock(emp::NetIO* io) {
    emp::block b; io->recv_block(&b, 1); return b;
}
template<typename IO>
inline void sendIntVec(IO* io, const std::vector<int>& v) {
    int n = (int)v.size();
    sendInt(io, n);
    if (n > 0) io->send_data(v.data(), n * sizeof(int));
}
template<typename IO>
inline size_t recvCount(IO* io) {
    int n = recvInt(io);
    if (n < 0) throw std::runtime_error("Negative element count");
    return (size_t)n;
}
template<typename IO>
inline std::vector<int> recvIntVec(IO* io) {
    size_t n = recvCount(io);
    std::vector<int> v(n);
    if (n > 0) io->recv_data(v.data(), n * sizeof(int));
    return v;
}

static constexpr size_t BOUNDARY_SHARE_BYTES = sizeof(uint64_t) + 2 * ENCODED_DATA_SIZE + sizeof(uint32_t);
static constexpr size_t INPUT_OT_SHARE_BYTES = sizeof(uint64_t) + 2 * ENCODED_DATA_SIZE;

template<bool HasMask = true, typename IO>
inline void sendEncodingShares(IO* io, const EncodedData* values, size_t count, uint32_t mask, uint64_t tag, int shares, const PublicParams& pp) {
    if (shares < 1) throw std::invalid_argument("Share count must be positive");
    std::vector<EncodedData> remaining(values, values + count);
    std::vector<char> buffer(sizeof(tag) + count * ENCODED_DATA_SIZE + (HasMask ? sizeof(mask) : 0));
    emp::PRG prg;
    for (int s = 0; s < shares; s++) {
        memcpy(buffer.data(), &tag, sizeof(tag));
        size_t offset = sizeof(tag);
        for (auto& value : remaining) {
            EncodedData share = value;
            if (s + 1 < shares) {
                Fr r;
                r.setByCSPRNG(); G1::mul(share.part1, pp.g1, r);
                r.setByCSPRNG(); G2::mul(share.part2, pp.g2, r);
                r.setByCSPRNG(); GT::pow(share.part3, pp.gT, r);
                G1::sub(value.part1, value.part1, share.part1);
                G2::sub(value.part2, value.part2, share.part2);
                GT inverse;
                GT::inv(inverse, share.part3);
                GT::mul(value.part3, value.part3, inverse);
            }
            offset += share.part1.serialize(buffer.data() + offset, G1_SERIAL_SIZE);
            offset += share.part2.serialize(buffer.data() + offset, G2_SERIAL_SIZE);
            offset += share.part3.serialize(buffer.data() + offset, GT_SERIAL_SIZE);
        }
        if (offset != sizeof(tag) + count * ENCODED_DATA_SIZE) throw std::runtime_error("Invalid share size");
        if constexpr (HasMask) {
            uint32_t part = mask;
            if (s + 1 < shares) { prg.random_data(&part, sizeof(part)); mask ^= part; }
            memcpy(buffer.data() + offset, &part, sizeof(part));
        }
        io->send_data(buffer.data(), buffer.size());
    }
}

template<bool HasMask = true, typename IO>
inline uint32_t recvEncodingShares(IO* io, EncodedData* sum, size_t count, uint64_t expected_tag, int shares) {
    if (shares < 1) throw std::invalid_argument("Share count must be positive");
    uint32_t mask = 0;
    std::vector<char> buffer(sizeof(uint64_t) + count * ENCODED_DATA_SIZE + (HasMask ? sizeof(mask) : 0));
    for (int s = 0; s < shares; s++) {
        io->recv_data(buffer.data(), buffer.size());
        uint64_t tag;
        memcpy(&tag, buffer.data(), sizeof(tag));
        if (tag != expected_tag) throw std::runtime_error("Unexpected encoding share tag");
        size_t offset = sizeof(tag);
        for (size_t i = 0; i < count; i++) {
            auto& value = sum[i];
            EncodedData share;
            if (share.part1.deserialize(buffer.data() + offset, G1_SERIAL_SIZE) != G1_SERIAL_SIZE) throw std::runtime_error("Invalid G1 share");
            offset += G1_SERIAL_SIZE;
            if (share.part2.deserialize(buffer.data() + offset, G2_SERIAL_SIZE) != G2_SERIAL_SIZE) throw std::runtime_error("Invalid G2 share");
            offset += G2_SERIAL_SIZE;
            if (share.part3.deserialize(buffer.data() + offset, GT_SERIAL_SIZE) != GT_SERIAL_SIZE || !isValidGT(share.part3)) throw std::runtime_error("Invalid GT share");
            offset += GT_SERIAL_SIZE;
            G1::add(value.part1, value.part1, share.part1);
            G2::add(value.part2, value.part2, share.part2);
            GT::mul(value.part3, value.part3, share.part3);
        }
        if constexpr (HasMask) {
            uint32_t part;
            memcpy(&part, buffer.data() + offset, sizeof(part));
            mask ^= part;
        }
    }
    return mask;
}

struct BoundaryEncodingSum {
    EncodedData enc[2];
    uint32_t mask = 0;
    BoundaryEncodingSum() { for (auto& value : enc) { value.part1.clear(); value.part2.clear(); value.part3.setOne(); } }
};

inline uint64_t boundaryShareTag(int consumer, int wire, int byte, int num_wires) { return ((uint64_t)consumer * num_wires + wire) * 16 + byte; }

inline uint64_t inputOTTag(int consumer, int wire, int byte, int total_inputs) {
    return (uint64_t(consumer) * total_inputs + wire) * 16 + byte;
}

inline void addOTEncoding(EncodedData& sum, const EncodedData& value) {
    G1::add(sum.part1, sum.part1, value.part1);
    G2::add(sum.part2, sum.part2, value.part2);
    GT::mul(sum.part3, sum.part3, value.part3);
}
inline uint32_t packBoundaryMask(const std::vector<int>& bits) {
    uint32_t mask = 0;
    for (size_t i = 0; i < bits.size(); i++) mask |= (uint32_t)bits[i] << i;
    return mask;
}

template<typename IO>
inline void sendBoundaryEncodingShares(IO* io, const EncodedData& first, const EncodedData& second, uint32_t mask, uint64_t tag, int shares, const PublicParams& pp, ClientMetrics& metrics) {
    ScopedTimer timer(metrics.share_time_us);
    EncodedData values[2] = {first, second};
    sendEncodingShares(io, values, 2, mask, tag, shares, pp);
    metrics.share_messages += shares;
    metrics.share_bytes += shares * BOUNDARY_SHARE_BYTES;
}

template<typename IO>
inline void recvBoundaryEncodingShares(IO* io, BoundaryEncodingSum& sum, uint64_t tag, int shares) { sum.mask ^= recvEncodingShares(io, sum.enc, 2, tag, shares); }

// ── PartitionInfo send/recv ─────────────────────────────────────────────────

template<typename IO>
inline void sendPartitionInfo(IO* io, const PartitionInfo& pi) {
    sendInt(io, pi.num_clients);
    sendInt(io, pi.shares);
    sendInt(io, pi.client_id);
    sendInt(io, pi.total_inputs);
    sendInt(io, pi.num_wires);
    sendInt(io, pi.num_gates);
    sendInt(io, pi.out_n);
    sendInt(io, pi.out_base);
    sendInt(io, pi.gate_start);
    sendInt(io, pi.gate_end);

    // boundary_in
    sendInt(io, (int)pi.boundary_in.size());
    for (auto& [w, prod] : pi.boundary_in) {
        sendInt(io, w); sendInt(io, prod);
    }
    // boundary_out
    sendInt(io, (int)pi.boundary_out.size());
    for (auto& [w, cons] : pi.boundary_out) {
        sendInt(io, w); sendInt(io, cons);
    }
    // output_wires
    sendIntVec(io, pi.output_wires);
    // gate_data
    sendIntVec(io, pi.gate_data);
    sendIntVec(io, pi.owned_inputs);
    sendIntVec(io, pi.garbled_inputs);
    sendInt(io, (int)pi.input_selections.size());
    for (auto [wire, consumer] : pi.input_selections) {
        sendInt(io, wire);
        sendInt(io, consumer);
    }
}

template<typename IO>
inline PartitionInfo recvPartitionInfo(IO* io) {
    PartitionInfo pi;
    pi.num_clients = recvInt(io);
    pi.shares = recvInt(io);
    if (pi.shares < 1) throw std::invalid_argument("Share count must be positive");
    pi.client_id = recvInt(io);
    pi.total_inputs = recvInt(io);
    pi.num_wires = recvInt(io);
    pi.num_gates = recvInt(io);
    pi.out_n = recvInt(io);
    pi.out_base = recvInt(io);
    pi.gate_start = recvInt(io);
    pi.gate_end = recvInt(io);

    pi.boundary_in.resize(recvCount(io));
    for (auto& [wire, producer] : pi.boundary_in) {
        wire = recvInt(io);
        producer = recvInt(io);
    }
    pi.boundary_out.resize(recvCount(io));
    for (auto& [wire, consumer] : pi.boundary_out) {
        wire = recvInt(io);
        consumer = recvInt(io);
    }
    pi.output_wires = recvIntVec(io);
    pi.gate_data = recvIntVec(io);
    pi.owned_inputs = recvIntVec(io);
    pi.garbled_inputs = recvIntVec(io);
    pi.input_selections.resize(recvCount(io));
    for (auto& [wire, consumer] : pi.input_selections) {
        wire = recvInt(io);
        consumer = recvInt(io);
    }
    return pi;
}

class SetupFile {
public:
    SetupFile(const std::filesystem::path& path, std::ios::openmode mode)
        : stream_(path, mode | std::ios::binary) {
        if (!stream_) throw std::runtime_error("Cannot open " + path.string());
        stream_.exceptions(std::ios::badbit | std::ios::failbit);
    }
    void send_data(const void* data, size_t length) {
        stream_.write(static_cast<const char*>(data), length);
    }
    void recv_data(void* data, size_t length) {
        stream_.read(static_cast<char*>(data), length);
    }
    void close() { stream_.close(); }

private:
    std::fstream stream_;
};

inline std::filesystem::path partitionFile(const std::filesystem::path& public_setup, int client) {
    return public_setup / ("client-" + std::to_string(client) + ".bin");
}

inline PartitionInfo readPartition(const std::filesystem::path& public_setup, int client) {
    SetupFile file(partitionFile(public_setup, client), std::ios::in);
    auto pi = recvPartitionInfo(&file);
    if (pi.client_id != client || pi.shares < 2 || pi.num_clients <= client)
        throw std::runtime_error("Invalid client partition");
    return pi;
}

inline RunResult readExperiment(const std::filesystem::path& public_setup) {
    RunResult result{};
    std::ifstream file(public_setup / "experiment.txt");
    if (!(file >> result.n_clients >> result.circuit_name >> result.bit_width
              >> result.partition_mode >> result.total_boundary_pins) ||
        result.n_clients < 1 || result.total_boundary_pins < 0)
        throw std::runtime_error("Invalid public experiment metadata");
    result.experiment = "net_" + result.circuit_name + "_N" + std::to_string(result.n_clients) +
                        "_" + result.partition_mode;
    result.balanced = result.partition_mode != "unbal";
    return result;
}

inline uint64_t monotonicNanos() {
    timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        throw std::runtime_error("Cannot read monotonic clock");
    return uint64_t(time.tv_sec) * 1000000000 + time.tv_nsec;
}

inline uint64_t waitForBenchmarkStart(const std::string& role) {
    const char* sync_dir = std::getenv("ARE_BENCHMARK_SYNC");
    if (!sync_dir) return 0;
    const std::filesystem::path dir(sync_dir);
    std::ofstream ready(dir / (role + ".ready"));
    ready.close();
    if (!ready) throw std::runtime_error("Cannot mark " + role + " ready");
    const auto gate = dir / "start";
    while (!std::filesystem::exists(gate)) usleep(1000);
    uint64_t start;
    if (!(std::ifstream(gate) >> start)) throw std::runtime_error("Invalid benchmark start time");
    return start;
}

// ── Boundary hash info (producer -> evaluator -> consumer) ──────────────────
struct BoundaryHashInfo {
    int wire_id;
    bool perm_bit;      // LSB(W0_src)
    emp::block H_Kp0;   // hash of permuted label 0
    emp::block H_Kp1;   // hash of permuted label 1
};

inline void sendBoundaryHashInfo(emp::NetIO* io, const BoundaryHashInfo& bh) {
    sendInt(io, bh.wire_id);
    sendBool(io, bh.perm_bit);
    sendBlock(io, bh.H_Kp0);
    sendBlock(io, bh.H_Kp1);
}

inline BoundaryHashInfo recvBoundaryHashInfo(emp::NetIO* io) {
    BoundaryHashInfo bh;
    bh.wire_id = recvInt(io);
    bh.perm_bit = recvBool(io);
    bh.H_Kp0 = recvBlock(io);
    bh.H_Kp1 = recvBlock(io);
    return bh;
}

// ── Boundary result (consumer -> evaluator) ─────────────────────────────────
struct BoundaryResultMsg {
    int wire_id;
    emp::block xor_diff_0;
    emp::block xor_diff_1;
    bool perm_bit;
};

inline void sendBoundaryResult(emp::NetIO* io, const BoundaryResultMsg& br) {
    sendInt(io, br.wire_id);
    sendBlock(io, br.xor_diff_0);
    sendBlock(io, br.xor_diff_1);
    sendBool(io, br.perm_bit);
}

inline BoundaryResultMsg recvBoundaryResult(emp::NetIO* io) {
    BoundaryResultMsg br;
    br.wire_id = recvInt(io);
    br.xor_diff_0 = recvBlock(io);
    br.xor_diff_1 = recvBlock(io);
    br.perm_bit = recvBool(io);
    return br;
}

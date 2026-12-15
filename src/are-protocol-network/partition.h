#pragma once

#include "net_serialize.h"
#include <cmath>
#include <numeric>
#include <set>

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

// Divide a contiguous range evenly, giving earlier clients any remainder.
inline void balancedCuts(int total_inputs, int num_clients, std::vector<int>& inp_start, std::vector<int>& inp_end) {
    inp_start.assign(num_clients, 0);
    inp_end.assign(num_clients, 0);
    int base = total_inputs / num_clients, rem = total_inputs % num_clients;
    inp_start[0] = 0;
    for (int c = 0; c < num_clients; c++) {
        inp_end[c] = inp_start[c] + base + (c < rem ? 1 : 0);
        if (c + 1 < num_clients) inp_start[c+1] = inp_end[c];
    }
}

inline GlobalPartition computePartition(emp::BristolFormat* circ, int clients, bool balanced) {
    const int inputs = circ->n1 + circ->n2;
    std::vector<int> starts(clients, inputs), ends(clients, inputs);
    std::vector<int> first(clients, circ->num_gate), last(clients, circ->num_gate);
    if (balanced) {
        balancedCuts(inputs, clients, starts, ends);
        balancedCuts(circ->num_gate, clients, first, last);
    } else {
        starts.front() = first.front() = 0;
    }
    GlobalPartition result;
    fillGlobalPartitionFromCuts(result, circ, starts, ends, first, last);
    return result;
}

// Prefix weights for the cut search. For XOR-only circuits use the gate count.
inline std::vector<int> gateWeights(const emp::BristolFormat& circuit) {
    std::vector<int> prefix(circuit.num_gate + 1);
    for (int g = 0; g < circuit.num_gate; ++g)
        prefix[g + 1] = prefix[g] + (circuit.gates[4 * g + 3] == AND_GATE);
    if (prefix.back() == 0) std::iota(prefix.begin(), prefix.end(), 0);
    return prefix;
}

// Reference split by AND gate count for the partition study.
inline GlobalPartition computePartitionNonXOR(emp::BristolFormat* circ, int num_clients) {
    GlobalPartition gp;
    int total_inputs = circ->n1 + circ->n2;
    int num_gate     = circ->num_gate;

    std::vector<int> inp_start, inp_end;
    balancedCuts(total_inputs, num_clients, inp_start, inp_end);

    std::vector<int> gate_start(num_clients, 0), gate_end(num_clients, 0);

    if (num_gate == 0 || num_clients == 1) {
        gate_end[num_clients - 1] = num_gate;
        fillGlobalPartitionFromCuts(gp, circ, inp_start, inp_end, gate_start, gate_end);
        return gp;
    }

    const auto prefix_nonxor = gateWeights(*circ);
    const int total_nonxor = prefix_nonxor.back();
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

// Initial cut for the min-max search.
inline GlobalPartition computePartitionMinCut(emp::BristolFormat* circ, int num_clients,
                                              double gamma = 0.2) {
    GlobalPartition gp;
    int total_inputs = circ->n1 + circ->n2;
    int num_gate     = circ->num_gate;

    std::vector<int> inp_start, inp_end;
    balancedCuts(total_inputs, num_clients, inp_start, inp_end);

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

    const auto prefix_w = gateWeights(*circ);
    const int total_w = prefix_w.back();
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

// Greedy refinement of the largest incoming boundary count.
inline GlobalPartition computePartitionMinMaxBoundary(emp::BristolFormat* circ, int num_clients, double gamma = 0.2) {
    GlobalPartition gp = computePartitionMinCut(circ, num_clients, gamma);
    if (num_clients <= 1 || circ->num_gate == 0) return gp;

    int num_gate = circ->num_gate;

    const auto prefix_w = gateWeights(*circ);
    const int total_w = prefix_w.back();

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

    std::vector<int> topo_start, topo_end;
    balancedCuts(num_gate, num_clients, topo_start, topo_end);
    if (vecMax(recomputeBoundaryIn(topo_start, topo_end)) < vecMax(recomputeBoundaryIn(gate_start, gate_end))) {
        gate_start = std::move(topo_start);
        gate_end = std::move(topo_end);
    }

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

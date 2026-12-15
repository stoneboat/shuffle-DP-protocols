#pragma once

#include <emp-tool/emp-tool.h>
#include <vector>
#include <cassert>
#include <algorithm>
#include <utility>

// ── DP Selection (report-noisy-max / Gumbel-max) ────────────────────────────
//
// Oblivious DP selection: n voters each cast a 1-bit vote among d choices.
// The circuit aggregates votes into a histogram, adds pre-scaled Gumbel noise,
// and outputs the index of the choice with the highest noisy score.
//
// Input layout (all bits, LSB first per value):
//   [0, n*d)                : vote bits — voter i, choice j at position i*d+j
//   [n*d, n*d + d*noise_bits) : Gumbel noise per choice (unsigned, noise_bits each)
//
// Output: idx_bits = ceil(log2(d)) bits — index of the selected choice.
//
// Score[j] = count[j] + gumbel[j]; a common noise bias preserves argmax.
//
// Gate counts:
//   Popcount (d choices × tree of n 1-bit values):  d * ~n * count_bits AND gates
//   Argmax: d-1 comparisons in ceil(log2(d)) tournament rounds
//
inline emp::BristolFormat* buildSelectionCircuit(int n_voters, int d_choices,
                                                  int noise_bits) {
    assert(n_voters >= 1 && d_choices >= 2 && noise_bits >= 1);

    // Bit widths
    int count_bits = 1;
    while ((1 << count_bits) <= n_voters) count_bits++;
    int score_bits = count_bits + noise_bits;

    int total_inputs = n_voters * d_choices + d_choices * noise_bits;
    int next_wire = total_inputs;
    std::vector<int> gates;

    // ── Adder helpers (same as sum circuits) ────────────────────────────────

    auto halfAdder = [&](int a, int b) -> std::pair<int, int> {
        int s = next_wire++, c = next_wire++;
        gates.insert(gates.end(), {a, b, s, XOR_GATE});
        gates.insert(gates.end(), {a, b, c, AND_GATE});
        return {s, c};
    };

    auto fullAdder = [&](int a, int b, int cin) -> std::pair<int, int> {
        int t1 = next_wire++, sw = next_wire++;
        int t2 = next_wire++, t3 = next_wire++, co = next_wire++;
        gates.insert(gates.end(), {a, b, t1, XOR_GATE});
        gates.insert(gates.end(), {t1, cin, sw, XOR_GATE});
        gates.insert(gates.end(), {a, b, t2, AND_GATE});
        gates.insert(gates.end(), {t1, cin, t3, AND_GATE});
        gates.insert(gates.end(), {t2, t3, co, XOR_GATE});
        return {sw, co};
    };

    auto rippleAdd = [&](const std::vector<int>& aw, const std::vector<int>& bw)
            -> std::vector<int> {
        int wa = (int)aw.size(), wb = (int)bw.size(), w = std::max(wa, wb);
        std::vector<int> res;
        int carry = -1;
        for (int i = 0; i < w; i++) {
            int ai = (i < wa) ? aw[i] : -1;
            int bi = (i < wb) ? bw[i] : -1;
            if (ai == -1 && bi == -1) {
                if (carry != -1) { res.push_back(carry); carry = -1; }
            } else if (ai == -1) {
                if (carry == -1) res.push_back(bi);
                else { auto [s, c] = halfAdder(bi, carry); res.push_back(s); carry = c; }
            } else if (bi == -1) {
                if (carry == -1) res.push_back(ai);
                else { auto [s, c] = halfAdder(ai, carry); res.push_back(s); carry = c; }
            } else {
                if (carry == -1) { auto [s, c] = halfAdder(ai, bi); res.push_back(s); carry = c; }
                else { auto [s, c] = fullAdder(ai, bi, carry); res.push_back(s); carry = c; }
            }
        }
        if (carry != -1) res.push_back(carry);
        return res;
    };

    const int zero_wire = next_wire++;
    gates.insert(gates.end(), {0, 0, zero_wire, XOR_GATE});

    // Tree-sum the votes for one choice and add its noise.
    auto buildScore = [&](int choice) {
        std::vector<std::vector<int>> vals(n_voters);
        for (int i = 0; i < n_voters; ++i)
            vals[i] = {i * d_choices + choice};

        while (vals.size() > 1) {
            std::vector<std::vector<int>> next;
            for (size_t i = 0; i + 1 < vals.size(); i += 2)
                next.push_back(rippleAdd(vals[i], vals[i + 1]));
            if (vals.size() % 2 == 1)
                next.push_back(std::move(vals.back()));
            vals = std::move(next);
        }

        const int noise_base = n_voters * d_choices + choice * noise_bits;
        std::vector<int> noise(noise_bits);
        for (int b = 0; b < noise_bits; ++b)
            noise[b] = noise_base + b;
        auto score = rippleAdd(vals.front(), noise);
        score.resize(score_bits, zero_wire);
        return score;
    };

    auto emitGate = [&](int a, int b, int type) {
        const int output = next_wire++;
        gates.insert(gates.end(), {a, b, output, type});
        return output;
    };
    auto selectWithDifference = [&](int left, int difference, int take_right) {
        return emitGate(left, emitGate(difference, take_right, AND_GATE), XOR_GATE);
    };

    struct Candidate {
        std::vector<int> score;
        std::vector<int> index;
    };
    auto chooseWinner = [&](const Candidate& left, const Candidate& right, bool keep_score) {
        std::vector<int> score_diff(score_bits), right_greater(score_bits);
        for (int b = 0; b < score_bits; ++b) {
            score_diff[b] = emitGate(left.score[b], right.score[b], XOR_GATE);
            right_greater[b] = emitGate(right.score[b], score_diff[b], AND_GATE);
        }

        // A differing higher bit overrides the result from lower bits.
        int take_right = right_greater.front();
        for (int b = 1; b < score_bits; ++b) {
            const int override_lower = emitGate(take_right, score_diff[b], AND_GATE);
            const int either_greater = emitGate(right_greater[b], take_right, XOR_GATE);
            take_right = emitGate(either_greater, override_lower, XOR_GATE);
        }

        Candidate winner;
        if (keep_score) {
            winner.score.reserve(score_bits);
            for (int b = 0; b < score_bits; ++b)
                winner.score.push_back(selectWithDifference(left.score[b], score_diff[b], take_right));
        }
        winner.index.reserve(left.index.size() + 1);
        for (size_t b = 0; b < left.index.size(); ++b) {
            const int difference = emitGate(left.index[b], right.index[b], XOR_GATE);
            winner.index.push_back(selectWithDifference(left.index[b], difference, take_right));
        }
        // A strict comparison keeps the left block on ties.
        winner.index.push_back(take_right);
        return winner;
    };

    // Emit each subtree together for contiguous gate partitioning. The index
    // is relative to the bracket, so the right-winner bit is its next high bit.
    const auto choice_count = static_cast<size_t>(d_choices);
    auto buildBracket = [&](auto&& build, size_t first, size_t span, bool keep_score) -> Candidate {
        if (span == 1)
            return {buildScore(static_cast<int>(first)), {}};
        const size_t middle = first + span / 2;
        auto left = build(build, first, span / 2, true);
        if (middle >= choice_count) {
            left.index.push_back(zero_wire);
            return left;
        }
        auto right = build(build, middle, span / 2, true);
        return chooseWinner(left, right, keep_score);
    };

    size_t bracket_size = 1;
    while (bracket_size < choice_count)
        bracket_size *= 2;
    auto winner = buildBracket(buildBracket, 0, bracket_size, false);
    const int out_bits = (int)winner.index.size();
    for (int wire : winner.index)
        emitGate(wire, zero_wire, XOR_GATE);

    int n_gates = (int)gates.size() / 4;
    int n_wires = next_wire;
    return new emp::BristolFormat(n_gates, n_wires, total_inputs, 0, out_bits, gates.data());
}

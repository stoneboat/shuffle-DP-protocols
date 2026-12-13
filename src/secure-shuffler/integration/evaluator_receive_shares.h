#pragma once

#include "../crypto.h"
#include "masked_aggregation.h"
#include <limits>

namespace secure_shuffler::integration {

class EvaluatorShareReceiver {
    using Kind = masked_aggregation::Kind;
    using Key = std::pair<Kind, uint64_t>;
    std::map<Key, masked_aggregation::Bucket> groups_;

public:
    double decrypt_us = 0, aggregate_us = 0;
    size_t payload_bytes = 0, records = 0, input_records = 0;

    explicit EvaluatorShareReceiver(const std::vector<PartitionInfo>& parts) {
        const auto& circuit = parts.front();
        const int shares = circuit.shares;
        if (shares < 2 || shares > std::numeric_limits<int>::max() / 2)
            throw std::invalid_argument("The shuffler requires between 2 and INT_MAX/2 shares");
        std::vector<int> owners(circuit.total_inputs, -1);
        for (const auto& part : parts) {
            if (part.num_clients != circuit.num_clients || part.shares != shares ||
                part.total_inputs != circuit.total_inputs || part.num_wires != circuit.num_wires)
                throw std::runtime_error("Inconsistent public partitions");
            for (int wire : part.owned_inputs) {
                auto& owner = owners.at(wire);
                if (owner != -1) throw std::runtime_error("Duplicate public input owner");
                owner = part.client_id;
            }
        }
        if (std::find(owners.begin(), owners.end(), -1) != owners.end())
            throw std::runtime_error("Missing public input owner");
        auto add = [&](Kind kind, uint64_t tag, int contributors) {
            if (!groups_.try_emplace({kind, tag}, kind, contributors, shares).second)
                throw std::runtime_error("Duplicate expected share tag");
        };
        for (const auto& part : parts) {
            const int c = part.client_id;
            for (int wire : part.garbled_inputs)
                add(Kind::input, transferTag(c, wire), owners.at(wire) == c ? 1 : 2);
            for (const auto& edge : part.boundary_in)
                add(Kind::boundary, transferTag(c, edge.first), 2);
        }
    }

    void readDirect(emp::NetIO& io, Kind kind, uint64_t tag) {
        groups_.at({kind, tag}).readDirect(io, aggregate_us);
    }

    void receive(emp::NetIO& relay, const secure_shuffler::Analyzer& analyzer) {
        const size_t stride = sizeof(masked_aggregation::Share) + analyzer.overhead();
        Bytes sealed(masked_aggregation::batch_records * stride);
        bool end = false;
        while (!end) {
            size_t count = 0;
            while (count < masked_aggregation::batch_records) {
                uint32_t length;
                relay.recv_data(&length, sizeof(length));
                if (length == 0) { end = true; break; }
                if (length != stride) throw std::runtime_error("Unexpected encrypted share length");
                relay.recv_data(sealed.data() + count * stride, length);
                ++count;
            }
            if (count == 0) break;
            Bytes plain;
            {
                ScopedTimer timer(decrypt_us);
                plain = analyzer.decryptRecords(sealed.data(), stride, count);
            }
            ScopedTimer timer(aggregate_us);
            for (size_t i = 0; i < count; ++i) {
                masked_aggregation::Share share;
                std::memcpy(&share, plain.data() + i * sizeof(share), sizeof(share));
                auto group = groups_.find({share.kind, share.tag()});
                if (group == groups_.end()) throw std::runtime_error("Unexpected shuffled share kind or tag");
                group->second.addShare(share);
                input_records += share.kind == Kind::input;
            }
            records += count;
            payload_bytes += count * stride;
        }
    }

    masked_aggregation::PairSum unmaskLabel(Kind kind, uint64_t tag, const PublicParams& pp) {
        ScopedTimer timer(aggregate_us);
        auto bucket = groups_.extract({kind, tag});
        if (bucket.empty()) throw std::runtime_error("Unexpected aggregate tag");
        return bucket.mapped().unmask(pp);
    }
};

}

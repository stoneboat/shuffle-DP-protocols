#pragma once

#include "../crypto.h"
#include "../../are-protocol-network/net_serialize.h"
#include <array>
#include <limits>

namespace secure_shuffler::integration {

// Adapter to the original ARE recvEncodingShares parser. Records in a bucket
// all have the same public type and tag, regardless of their arrival order.
struct TagBucket {
    size_t expected;
    std::vector<secure_shuffler::Bytes> records;
    void recv_data(void* dest, size_t length) {
        if (records.empty() || records.back().size() != length)
            throw std::runtime_error("Incomplete shuffled share group");
        memcpy(dest, records.back().data(), length);
        records.pop_back();
    }
};

class EvaluatorShareReceiver {
    using Groups = std::map<uint64_t, TagBucket>;
    Groups inputs_, boundaries_;
    int shares_;
    size_t expected_records_ = 0;

public:
    double decrypt_us = 0, aggregate_us = 0;
    size_t payload_bytes = 0, records = 0, input_records = 0;

    explicit EvaluatorShareReceiver(const std::vector<PartitionInfo>& parts)
        : shares_(parts.front().shares) {
        if (shares_ < 2 || shares_ > std::numeric_limits<int>::max() / 2)
            throw std::invalid_argument("The shuffler requires between 2 and INT_MAX/2 shares");
        const auto& circuit = parts.front();
        std::vector<int> owners(circuit.total_inputs, -1);
        for (const auto& part : parts) {
            if (part.num_clients != circuit.num_clients || part.shares != shares_ ||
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
        auto add_bucket = [&](Groups& groups, uint64_t tag, size_t count) {
            if (!groups.emplace(tag, TagBucket{count, {}}).second)
                throw std::runtime_error("Duplicate expected share tag");
            expected_records_ += count;
        };
        for (const auto& part : parts) {
            const int c = part.client_id;
            for (int wire : part.garbled_inputs)
                for (int j = 0; j < 16; ++j)
                    add_bucket(inputs_, inputOTTag(c, wire, j, circuit.total_inputs),
                               owners.at(wire) == c ? shares_ : 2 * shares_);
            for (const auto& edge : part.boundary_in)
                for (int j = 0; j < 16; ++j)
                    add_bucket(boundaries_, boundaryShareTag(c, edge.first, j, circuit.num_wires), 2 * shares_);
        }
    }

    void receive(emp::NetIO& relay, const secure_shuffler::Analyzer& analyzer) {
        for (;;) {
            uint32_t length;
            relay.recv_data(&length, sizeof(length));
            if (length == 0) break;
            const bool input = length == INPUT_OT_SHARE_BYTES + crypto_box_SEALBYTES;
            if (!input && length != BOUNDARY_SHARE_BYTES + crypto_box_SEALBYTES)
                throw std::runtime_error("Unexpected sealed share length");
            secure_shuffler::Bytes sealed(length), plain;
            relay.recv_data(sealed.data(), length);
            {
                ScopedTimer timer(decrypt_us);
                plain = analyzer.decrypt(sealed);
            }
            {
                ScopedTimer timer(aggregate_us);
                uint64_t tag;
                memcpy(&tag, plain.data(), sizeof(tag));
                auto& groups = input ? inputs_ : boundaries_;
                auto it = groups.find(tag);
                if (it == groups.end() || it->second.records.size() >= it->second.expected)
                    throw std::runtime_error("Unexpected shuffled tag or record count");
                it->second.records.push_back(std::move(plain));
            }
            ++records;
            input_records += input;
            payload_bytes += length;
        }
        // No bucket can exceed its cap, so equality proves all buckets are full.
        if (records != expected_records_)
            throw std::runtime_error("Missing shuffled share records");
    }

    std::array<EncodedData, 2> input(uint64_t tag) {
        ScopedTimer timer(aggregate_us);
        auto& bucket = inputs_.at(tag);
        std::array<EncodedData, 2> sum;
        for (auto& value : sum) {
            value.part1.clear();
            value.part2.clear();
            value.part3.setOne();
        }
        recvEncodingShares<false>(&bucket, sum.data(), sum.size(), tag, (int)bucket.expected);
        return sum;
    }

    void boundary(uint64_t tag, BoundaryEncodingSum& sum) {
        ScopedTimer timer(aggregate_us);
        recvBoundaryEncodingShares(&boundaries_.at(tag), sum, tag, 2 * shares_);
    }
};

} // namespace secure_shuffler::integration

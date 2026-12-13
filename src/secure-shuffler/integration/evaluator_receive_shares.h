#pragma once

#include "../crypto.h"
#include "masked_aggregation.h"
#include "parallel_io.h"
#include <deque>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace secure_shuffler::integration {

// A bounded view into one completed client upload. Its backing bytes stay
// alive until the direct contributions have all been validated and added.
struct DirectView {
    const unsigned char* data = nullptr;
    size_t remaining = 0;

    DirectView take(size_t n) {
        if (n > remaining) throw std::runtime_error("Truncated client upload");
        DirectView result{data, n};
        data += n;
        remaining -= n;
        return result;
    }

    void recv_data(void* dst, size_t n) { std::memcpy(dst, take(n).data, n); }
};

class EvaluatorShareReceiver {
    using Kind = masked_aggregation::Kind;
    struct Group {
        masked_aggregation::Bucket bucket;
        std::mutex lock;
        std::array<DirectView, 2> direct{};
        size_t count = 0;

        Group(Kind kind, int contributors, int shares) : bucket(kind, contributors, shares) {}
    };
    std::deque<Group> groups_;
    std::array<std::unordered_map<uint64_t, size_t>, 2> indices_;
    size_t expected_records_ = 0;

public:
    size_t index(Kind kind, uint64_t tag) const {
        const auto& table = indices_.at(static_cast<size_t>(kind));
        auto it = table.find(tag);
        if (it == table.end()) throw std::runtime_error("Unexpected shuffled share kind or tag");
        return it->second;
    }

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
            if (!indices_.at(static_cast<size_t>(kind)).emplace(tag, groups_.size()).second)
                throw std::runtime_error("Duplicate expected share tag");
            groups_.emplace_back(kind, contributors, shares);
            const size_t lists = masked_aggregation::scalar_lists + (kind == Kind::boundary);
            expected_records_ += lists * contributors * shares;
            if (kind == Kind::input) input_records += lists * contributors * shares;
        };
        for (const auto& part : parts) {
            const int c = part.client_id;
            for (int wire : part.garbled_inputs)
                add(Kind::input, transferTag(c, wire), owners.at(wire) == c ? 1 : 2);
            for (const auto& edge : part.boundary_in)
                add(Kind::boundary, transferTag(c, edge.first), 2);
        }
    }

    void queueDirect(DirectView& io, Kind kind, uint64_t tag) {
        auto& group = groups_[index(kind, tag)];
        if (group.count == group.direct.size()) throw std::runtime_error("Extra direct contribution");
        group.direct[group.count++] = io.take(2 * ENCODED_DATA_SIZE);
    }

    void aggregateDirect() {
        ScopedTimer timer(aggregate_us);
        parallelFor(groups_.size(), [&](size_t i) {
            auto& g = groups_[i];
            for (size_t j = 0; j < g.count; ++j) g.bucket.readDirect(g.direct[j]);
            g.direct = {};
        });
    }

    void receive(emp::NetIO& relay, const ShareCipher& analyzer) {
        using masked_aggregation::Share;
        const size_t stride = sizeof(Share) + analyzer.overhead();
        const size_t frame = sizeof(uint32_t) + stride;
        constexpr size_t capacity = 32768;
        Bytes framed(capacity * frame), ciphertexts(capacity * stride);
        // The public partitions fix the exact record count. Read full blocks
        // from the single shuffled stream and still check every frame and tag.
        while (records < expected_records_) {
            const auto count = std::min(capacity, expected_records_ - records);
            relay.recv_data(framed.data(), count * frame);
            Bytes plain;
            {
                ScopedTimer timer(decrypt_us);
                for (size_t i = 0; i < count; ++i) {
                    const auto* src = framed.data() + i * frame;
                    uint32_t length;
                    std::memcpy(&length, src, sizeof(length));
                    if (length != stride) throw std::runtime_error("Unexpected encrypted share length");
                    std::memcpy(ciphertexts.data() + i * stride, src + sizeof(length), stride);
                }
                plain = analyzer.decryptRecords(ciphertexts.data(), stride, count);
            }
            ScopedTimer timer(aggregate_us);
            parallelFor(count, [&](size_t i) {
                Share share;
                std::memcpy(&share, plain.data() + i * sizeof(share), sizeof(share));
                auto& group = groups_[index(share.kind, share.tag())];
                std::lock_guard<std::mutex> guard(group.lock);
                group.bucket.addShare(share);
            });
            records += count;
            payload_bytes += count * stride;
        }
        if (recvUint32(&relay) != 0) throw std::runtime_error("Extra shuffled records");
    }

    std::vector<masked_aggregation::PairSum> unmask(const PublicParams& pp) {
        ScopedTimer timer(aggregate_us);
        std::vector<masked_aggregation::PairSum> result(groups_.size());
        parallelFor(groups_.size(), [&](size_t i) { result[i] = groups_[i].bucket.unmask(pp); });
        return result;
    }
};

} // namespace secure_shuffler::integration

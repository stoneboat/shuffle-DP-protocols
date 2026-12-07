#pragma once

#include "../crypto.h"
#include "../../are-protocol-network/net_serialize.h"
#include <limits>

namespace preflight {

// Adapter to the original ARE recvEncodingShares parser. Records in a bucket
// all have the same public type and tag, regardless of their arrival order.
struct TagBucket {
    std::vector<secure_shuffler::Bytes> records;
    void recv_data(void* dest, size_t length) {
        if (records.empty() || records.back().size() != length)
            throw std::runtime_error("Incomplete shuffled share group");
        memcpy(dest, records.back().data(), length);
        records.pop_back();
    }
};

class AnalyzerBatch {
    using Groups = std::map<uint64_t, TagBucket>;
    Groups inputs_, boundaries_;
    int shares_;

public:
    double decrypt_us = 0, aggregate_us = 0;
    size_t payload_bytes = 0, records = 0, input_records = 0;

    AnalyzerBatch(const GlobalPartition& gp, int num_wires, int shares) : shares_(shares) {
        if (shares < 2 || shares > std::numeric_limits<int>::max() / 2)
            throw std::invalid_argument("Preflight requires between 2 and INT_MAX/2 shares");
        for (int w = 0; w < gp.total_inputs; ++w)
            for (int j = 0; j < 16; ++j)
                inputs_.try_emplace(uint64_t(w) * 16 + j);
        for (size_t c = 0; c < gp.boundary_in.size(); ++c)
            for (const auto& edge : gp.boundary_in[c])
                for (int j = 0; j < 16; ++j)
                    boundaries_.try_emplace(boundaryShareTag(c, edge.first, j, num_wires));
    }

    void receive(emp::NetIO& relay, const secure_shuffler::Analyzer& analyzer) {
        for (;;) {
            uint32_t length;
            relay.recv_data(&length, sizeof(length));
            if (length == 0) break;
            const bool input = length == INPUT_SHARE_BYTES + crypto_box_SEALBYTES;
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
                size_t count = input ? shares_ : 2 * shares_;
                if (it == groups.end() || it->second.records.size() >= count)
                    throw std::runtime_error("Unexpected shuffled tag or record count");
                it->second.records.push_back(std::move(plain));
            }
            ++records;
            input_records += input;
            payload_bytes += length;
        }
        // No bucket can exceed its cap, so equality proves all buckets are full.
        if (records != (inputs_.size() + 2 * boundaries_.size()) * shares_)
            throw std::runtime_error("Missing shuffled share records");
    }

    void input(uint64_t tag, SenderEncoding& se, ReceiverEncoding& re) {
        ScopedTimer timer(aggregate_us);
        recvInputEncodingShares(&inputs_.at(tag), se, re, tag, shares_);
    }

    void boundary(uint64_t tag, BoundaryEncodingSum& sum) {
        ScopedTimer timer(aggregate_us);
        recvBoundaryEncodingShares(&boundaries_.at(tag), sum, tag, 2 * shares_);
    }
};

} // namespace preflight

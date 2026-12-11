#pragma once

#include "../crypto.h"
#include "masked_aggregation.h"

#include <cinttypes>
#include <cstdio>

namespace secure_shuffler::integration {

class ClientShareSender {
public:
    ClientShareSender(const Client& cipher, const char* host, int relay_port)
        : client_(cipher), relay_(host, relay_port, true) {}

    void send_data(const void* record, std::size_t length) {
        if (length != sizeof(masked_aggregation::Share)) {
            throw std::invalid_argument("unexpected ARE share size");
        }
        const auto* bytes = static_cast<const unsigned char*>(record);
        Bytes sealed;
        {
            ScopedTimer timing(encryption_us_);
            sealed = client_.encrypt(Bytes(bytes, bytes + length));
        }
        const auto frame_size = static_cast<std::uint32_t>(sealed.size());
        {
            ScopedTimer timing(write_us_);
            relay_.send_data(&frame_size, sizeof(frame_size));
            relay_.send_data(sealed.data(), frame_size);
        }
        payload_bytes_ += frame_size;
        ++records_;
    }

    void sendPair(emp::NetIO& direct, const EncodedData& first, const EncodedData& second, uint64_t tag,
                  std::optional<uint32_t> boundary_mask, int shares, const PublicParams& pp, ClientMetrics& metrics) {
        ScopedTimer timer(metrics.share_time_us);
        const auto before = direct.counter + relay_.counter;
        const auto previous_records = records_;
        masked_aggregation::sendPair(direct, *this, first, second, tag, boundary_mask, shares, pp, write_us_);
        metrics.share_messages += records_ - previous_records;
        metrics.share_bytes += (records_ - previous_records) * sizeof(masked_aggregation::Share);
        auto& wire_bytes = boundary_mask ? metrics.wire_boundary_bytes : metrics.wire_ot_are_bytes;
        wire_bytes += direct.counter + relay_.counter - before;
    }

    void finish() {
        const std::uint32_t end = 0;
        relay_.send_data(&end, sizeof(end));
        relay_.flush();
    }

    std::uint64_t wire_bytes() const { return relay_.counter; }

    void report(int id, const ClientMetrics& metrics, std::uint64_t direct_bytes) const {
        const double are_us = metrics.total_time_us() - encryption_us_ - write_us_;
        std::printf("P3_CLIENT id=%d are_s=%.9f encrypt_s=%.9f payload_bytes=%" PRIu64
                    " records=%" PRIu64 " relay_wire_bytes=%" PRIu64 " direct_bytes=%" PRIu64 "\n",
                    id, are_us / 1e6, encryption_us_ / 1e6, payload_bytes_, records_,
                    static_cast<std::uint64_t>(relay_.counter), direct_bytes);
        std::fflush(stdout);
    }

private:
    const Client& client_;
    emp::NetIO relay_;
    double encryption_us_ = 0;
    double write_us_ = 0;
    std::uint64_t records_ = 0;
    std::uint64_t payload_bytes_ = 0;
};

} // namespace secure_shuffler::integration

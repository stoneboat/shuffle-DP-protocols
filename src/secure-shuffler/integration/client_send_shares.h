#pragma once

#include "../crypto.h"
#include "masked_aggregation.h"

#include <cinttypes>
#include <cstdio>
#include <omp.h>

namespace secure_shuffler::integration {

class ClientShareSender {
public:
    ClientShareSender(const ShareCipher& cipher, const char* host, int relay_port)
        : client_(cipher), relay_(host, relay_port, true) {
        pending_.reserve(masked_aggregation::batch_records);
    }

    void send_data(const void* record, size_t length) {
        if (length != sizeof(masked_aggregation::Share)) throw std::invalid_argument("Unexpected ARE share size");
        std::memcpy(&pending_.emplace_back(), record, length);
        if (pending_.size() == masked_aggregation::batch_records) flushShares();
    }

    void sendPair(emp::NetIO& direct, const EncodedData& first, const EncodedData& second, uint64_t tag,
                  std::optional<masked_aggregation::XorMask> boundary_mask, int shares, const PublicParams& pp, ClientMetrics& metrics) {
        ClientTimer timer(metrics.share_time_us);
        const auto before = direct.counter + relay_.counter;
        const auto previous_records = records_;
        const double previous_writes = write_us_;
        masked_aggregation::sendPair(direct, *this, first, second, tag, boundary_mask, shares, pp, write_us_);
        flushShares();
        const double socket_us = write_us_ - previous_writes;
        metrics.share_time_us -= socket_us;
        auto& phase_us = boundary_mask ? metrics.boundary_time_us : metrics.ot_are_time_us;
        phase_us -= socket_us;
        metrics.share_messages += records_ - previous_records;
        metrics.share_bytes += (records_ - previous_records) * sizeof(masked_aggregation::Share);
        auto& wire_bytes = boundary_mask ? metrics.wire_boundary_bytes : metrics.wire_ot_are_bytes;
        wire_bytes += direct.counter + relay_.counter - before;
    }

    void finish() {
        const std::uint32_t end = 0;
        relay_.send_data(&end, sizeof(end));
        relay_.flush();
        if (shutdown(relay_.consocket, SHUT_WR) != 0) throw std::runtime_error("Cannot finish relay upload");
    }

    std::uint64_t wire_bytes() const { return relay_.counter; }

    void report(int id, const ClientMetrics& metrics, std::uint64_t direct_bytes, double online_s) const {
        const double are_us = metrics.total_time_us() - encryption_us_;
        std::printf("P3_CLIENT id=%d client_timer=process_cpu are_s=%.9f encrypt_s=%.9f online_s=%.9f threads=%d payload_bytes=%" PRIu64
                    " records=%" PRIu64 " relay_wire_bytes=%" PRIu64 " direct_bytes=%" PRIu64 "\n",
                    id, are_us / 1e6, encryption_us_ / 1e6, online_s, omp_get_max_threads(), payload_bytes_, records_,
                    static_cast<std::uint64_t>(relay_.counter), direct_bytes);
        std::fflush(stdout);
    }

private:
    void flushShares() {
        if (pending_.empty()) return;
        constexpr auto width = sizeof(masked_aggregation::Share);
        const auto count = pending_.size();
        const auto stride = static_cast<uint32_t>(width + client_.overhead());
        Bytes ciphertexts;
        {
            ClientTimer timer(encryption_us_);
            ciphertexts = client_.encryptRecords(reinterpret_cast<const unsigned char*>(pending_.data()), width, count);
        }
        frames_.resize(count * (sizeof(stride) + stride));
        auto* frame = frames_.data();
        for (size_t i = 0; i < count; ++i) {
            std::memcpy(frame, &stride, sizeof(stride));
            std::memcpy(frame + sizeof(stride), ciphertexts.data() + i * stride, stride);
            frame += sizeof(stride) + stride;
        }
        {
            ClientTimer timer(write_us_);
            relay_.send_data(frames_.data(), frames_.size());
        }
        records_ += count;
        payload_bytes_ += ciphertexts.size();
        pending_.clear();
    }

    std::vector<masked_aggregation::Share> pending_;
    Bytes frames_;
    const ShareCipher& client_;
    emp::NetIO relay_;
    double encryption_us_ = 0;
    double write_us_ = 0;
    std::uint64_t records_ = 0;
    std::uint64_t payload_bytes_ = 0;
};

} // namespace secure_shuffler::integration

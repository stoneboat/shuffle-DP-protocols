#pragma once

#include "../crypto.h"
#include "net_serialize.h"

#include <cinttypes>
#include <cstdio>

namespace secure_shuffler::integration {

// The original ARE serializer calls send_data once per complete tagged share.
class ClientSink {
public:
    ClientSink(emp::NetIO* control, const char* host, int relay_port)
        : client_(receive_public_key(control)), relay_(host, relay_port, true) {}

    void send_data(const void* record, std::size_t length) {
        if (length != INPUT_SHARE_BYTES && length != BOUNDARY_SHARE_BYTES) {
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
            ScopedTimer timing(relay_write_us_);
            relay_.send_data(&frame_size, sizeof(frame_size));
            relay_.send_data(sealed.data(), frame_size);
        }
        payload_bytes_ += frame_size;
        ++records_;
    }

    // Time the public headers sent inside the ARE phase timers as well.
    void send_phase_int(emp::NetIO* control, int value) {
        ScopedTimer timing(control_write_us_);
        sendInt(control, value);
    }

    void flush_phase(emp::NetIO* control) {
        ScopedTimer timing(control_write_us_);
        control->flush();
    }

    void finish() {
        const std::uint32_t end = 0;
        relay_.send_data(&end, sizeof(end));
        relay_.flush();
    }

    void report(int id, const ClientMetrics& metrics, std::uint64_t direct_bytes) const {
        const double are_us = metrics.total_time_us() - encryption_us_ - relay_write_us_ - control_write_us_;
        std::printf("P3_CLIENT id=%d are_s=%.9f encrypt_s=%.9f payload_bytes=%" PRIu64
                    " records=%" PRIu64 " relay_wire_bytes=%" PRIu64 " direct_bytes=%" PRIu64 "\n",
                    id, are_us / 1e6, encryption_us_ / 1e6, payload_bytes_, records_,
                    static_cast<std::uint64_t>(relay_.counter), direct_bytes);
        std::fflush(stdout);
    }

private:
    static PublicKey receive_public_key(emp::NetIO* control) {
        PublicKey key;
        control->recv_data(key.data(), key.size());
        return key;
    }

    Client client_;
    emp::NetIO relay_;
    double encryption_us_ = 0;
    double relay_write_us_ = 0;
    double control_write_us_ = 0;
    std::uint64_t records_ = 0;
    std::uint64_t payload_bytes_ = 0;
};

} // namespace secure_shuffler::integration

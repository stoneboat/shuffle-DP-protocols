#include "../shuffler.h"

#include <emp-tool/io/net_io_channel.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <omp.h>
#include <stdexcept>
#include <string_view>

namespace {
using Clock = std::chrono::steady_clock;
constexpr std::uint32_t max_frame_bytes = 1024 * 1024;

int positive_int(std::string_view arg) {
    int value = 0;
    const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != arg.data() + arg.size() || value < 1) {
        throw std::invalid_argument("expected a positive integer");
    }
    return value;
}

void relay(int clients, int base_port) {
    if (base_port > 65535 || clients > (65535 - base_port) / 2) {
        throw std::invalid_argument("shuffler ports exceed TCP range");
    }
    secure_shuffler::Shuffler shuffler;
    std::uint64_t payload_bytes = 0;
    std::uint64_t ingress_wire_bytes = 0;
    Clock::duration enqueue_time{};

    std::vector<std::unique_ptr<emp::NetIO>> inputs;
    inputs.reserve(clients);
    for (int c = 0; c < clients; ++c)
        inputs.push_back(std::make_unique<emp::NetIO>(nullptr, base_port + clients + c, true));
    emp::NetIO output(nullptr, base_port + 2 * clients, true);
    for (const auto& input : inputs) {
        for (;;) {
            std::uint32_t length;
            input->recv_data(&length, sizeof(length));
            ingress_wire_bytes += sizeof(length);
            if (length == 0) break;
            // Bound the allocation without inspecting the application record format.
            if (length > max_frame_bytes) {
                throw std::runtime_error("shuffler frame exceeds 1 MiB limit");
            }
            secure_shuffler::Bytes box(length);
            input->recv_data(box.data(), box.size());
            ingress_wire_bytes += length;
            payload_bytes += length;
            const auto start = Clock::now();
            shuffler.submit(std::move(box));
            enqueue_time += Clock::now() - start;
        }
    }

    const auto before_permute = Clock::now();
    const int shuffle_workers = omp_get_max_threads();
    auto batch = shuffler.flush(shuffle_workers);
    const auto permute_time = Clock::now() - before_permute;

    // A single outgoing stream carries only shuffled boxes and record lengths.
    for (const auto& record : batch) {
        const auto length = static_cast<std::uint32_t>(record.size());
        output.send_data(&length, sizeof(length));
        output.send_data(record.data(), record.size());
    }
    const std::uint32_t end = 0;
    output.send_data(&end, sizeof(end));
    output.flush();
    const auto forward_time = Clock::now() - (before_permute + permute_time);
    std::cout << std::fixed << std::setprecision(9)
              << "P3_RELAY ingress_s=" << std::chrono::duration<double>(enqueue_time).count()
              << " permute_s=" << std::chrono::duration<double>(permute_time).count()
              << " worker_limit=" << shuffle_workers
              << " forward_s=" << std::chrono::duration<double>(forward_time).count()
              << " payload_bytes=" << payload_bytes << " records=" << batch.size()
              << " ingress_wire_bytes=" << ingress_wire_bytes
              << " egress_wire_bytes=" << output.counter << '\n';
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: relay N BASE_PORT\n";
        return 2;
    }
    try {
        relay(positive_int(argv[1]), positive_int(argv[2]));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Shuffler failed: " << error.what() << '\n';
        return 1;
    }
}

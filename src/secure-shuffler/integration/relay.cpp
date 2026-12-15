#include "../shuffler.h"
#include "parallel_io.h"

#include <emp-tool/io/net_io_channel.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <ctime>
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
    using secure_shuffler::Bytes;
    secure_shuffler::integration::ClientSockets inputs(clients, base_port + clients);
    emp::NetIO output(nullptr, base_port + 2 * clients, true);
    std::vector<std::vector<Bytes>> ciphertexts(inputs.workers);
    std::vector<Bytes> pending(clients);
    std::vector<uint64_t> wire_bytes(clients);
    const auto ingress_start = std::clock();
    inputs.drain([&](size_t worker, size_t c, const unsigned char* data, size_t size) {
        auto& tail = pending[c];
        if (!size) {
            if (tail.size() != sizeof(uint32_t) || std::any_of(tail.begin(), tail.end(), [](auto b) { return b; }))
                throw std::runtime_error("Missing relay end marker");
            return;
        }
        wire_bytes[c] += size;
        tail.insert(tail.end(), data, data + size);
        size_t offset = 0;
        while (tail.size() - offset >= sizeof(uint32_t)) {
            uint32_t length;
            std::memcpy(&length, tail.data() + offset, sizeof(length));
            if (length > max_frame_bytes) throw std::runtime_error("Shuffler frame exceeds 1 MiB limit");
            if (length == 0) {
                if (tail.size() - offset != sizeof(length)) throw std::runtime_error("Data after relay end marker");
                break;
            }
            if (tail.size() - offset < sizeof(length) + length) break;
            offset += sizeof(length);
            ciphertexts[worker].emplace_back(tail.data() + offset, tail.data() + offset + length);
            offset += length;
        }
        tail.erase(tail.begin(), tail.begin() + offset);
    });
    shuffler.collect(ciphertexts);
    const double ingress_cpu_s = double(std::clock() - ingress_start) / CLOCKS_PER_SEC;
    const auto ingress_wire_bytes = std::accumulate(wire_bytes.begin(), wire_bytes.end(), uint64_t{0});

    const auto before_permute = Clock::now();
    const int shuffle_workers = omp_get_max_threads();
    auto batch = shuffler.flush(shuffle_workers);
    const auto permute_time = Clock::now() - before_permute;

    const auto payload_bytes = ingress_wire_bytes - sizeof(uint32_t) * (batch.size() + clients);
    // A single outgoing stream carries only shuffled ciphertexts and record lengths.
    Bytes frames;
    frames.reserve(256 * 1024);
    for (const auto& record : batch) {
        const auto length = static_cast<std::uint32_t>(record.size());
        const auto offset = frames.size();
        frames.resize(offset + sizeof(length) + length);
        std::memcpy(frames.data() + offset, &length, sizeof(length));
        std::memcpy(frames.data() + offset + sizeof(length), record.data(), length);
        if (frames.size() >= 256 * 1024) {
            output.send_data(frames.data(), frames.size());
            frames.clear();
        }
    }
    if (!frames.empty()) output.send_data(frames.data(), frames.size());
    const std::uint32_t end = 0;
    output.send_data(&end, sizeof(end));
    output.flush();
    const auto forward_time = Clock::now() - (before_permute + permute_time);
    std::cout << std::fixed << std::setprecision(9)
              << "P3_RELAY ingress_s=" << ingress_cpu_s << " ingress_timer=process_cpu"
              << " permute_s=" << std::chrono::duration<double>(permute_time).count()
              << " readers=" << inputs.workers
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

#include "shuffler.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <future>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <sys/resource.h>

using secure_shuffler::Analyzer;
using secure_shuffler::Bytes;
using secure_shuffler::Client;
using secure_shuffler::Shuffler;

namespace {
using Clock = std::chrono::steady_clock;

constexpr char header[] =
    "messages,threads,repetition,plaintext_bytes,ciphertext_bytes,"
    "client_encrypt_s,shuffler_ingress_s,shuffler_permute_s,analyzer_decrypt_s,processing_s,"
    "client_shuffler_bytes,shuffler_analyzer_bytes,encrypt_msg_s,decrypt_msg_s,end_to_end_msg_s,peak_rss_kib";

template<class Integer = std::uint32_t>
Integer positive_number(std::string_view text) {
    Integer value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || value == 0) {
        throw std::invalid_argument("expected a positive integer");
    }
    return value;
}

// Each worker owns a contiguous slice. Joining each phase also propagates worker errors.
template<class F>
void parallel_records(std::size_t messages, std::size_t threads, F handle) {
    const auto per_worker = messages / threads;
    const auto extra = messages % threads;
    auto run = [&](std::size_t worker) {
        const auto begin = per_worker * worker + std::min(worker, extra);
        const auto end = begin + per_worker + (worker < extra);
        for (std::size_t i = begin; i < end; ++i) {
            handle(i);
        }
    };
    std::vector<std::future<void>> workers;
    for (std::size_t i = 1; i < threads; ++i) {
        workers.push_back(std::async(std::launch::async, run, i));
    }
    run(0);
    for (auto& worker : workers) worker.get();
}

double seconds(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double>(to - from).count();
}

void benchmark(std::size_t count, std::size_t threads, std::size_t size, std::uint32_t repetition) {
    if (threads > count) throw std::invalid_argument("threads exceed message count");
    Analyzer analyzer;
    Client client(analyzer.public_key());
    Shuffler shuffler;
    Bytes payload(size);
    for (std::size_t i = 0; i < size; ++i) payload[i] = static_cast<unsigned char>(i);
    std::vector<Bytes> sealed(count), opened(count);

    const auto start = Clock::now();
    parallel_records(count, threads, [&](std::size_t i) { sealed[i] = client.encrypt(payload); });
    const auto encrypted = Clock::now();
    for (auto& box : sealed) shuffler.submit(std::move(box));
    const auto submitted = Clock::now();
    auto shuffled = shuffler.flush(threads);
    const auto permuted = Clock::now();
    parallel_records(count, threads, [&](std::size_t i) { opened[i] = analyzer.decrypt(shuffled.at(i)); });
    const auto decrypted = Clock::now();

    if (shuffled.size() != count ||
        !std::all_of(opened.begin(), opened.end(), [&](const Bytes& p) { return p == payload; })) {
        throw std::runtime_error("batch failed round-trip validation");
    }
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) throw std::runtime_error("getrusage failed");
    const auto box_bytes = size + crypto_box_SEALBYTES;
    const auto hop_bytes = static_cast<std::uint64_t>(count) * box_bytes;
    const double enc = seconds(start, encrypted);
    const double dec = seconds(permuted, decrypted);
    const double total = seconds(start, decrypted);
    std::cout << std::fixed << std::setprecision(9)
              << count << ',' << threads << ',' << repetition << ',' << size << ',' << box_bytes << ','
              << enc << ',' << seconds(encrypted, submitted) << ',' << seconds(submitted, permuted)
              << ',' << dec << ',' << total << ',' << hop_bytes << ',' << hop_bytes << ','
              << count / enc << ',' << count / dec << ',' << count / total << ',' << usage.ru_maxrss << '\n';
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--header") {
            std::cout << header << '\n';
            return 0;
        }
        if (argc != 5) throw std::invalid_argument("usage: benchmark MESSAGES THREADS PLAINTEXT_BYTES REPETITION");
        benchmark(positive_number<std::size_t>(argv[1]), positive_number(argv[2]),
                  positive_number(argv[3]), positive_number(argv[4]));
        return 0;
    } catch (const std::exception& err) {
        std::cerr << err.what() << '\n';
        return 1;
    }
}

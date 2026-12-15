#pragma once

#include <emp-tool/emp-tool.h>
#include <vector>
#include <set>
#include <map>
#include <string>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <time.h>
#include <unistd.h>
#include <stdexcept>
#include "ot/rabin_ot_are.h"
#include "metrics.h"

// ── mcl serialization sizes (BN254) ─────────────────────────────────────────
static constexpr size_t G1_SERIAL_SIZE = 32;
static constexpr size_t G2_SERIAL_SIZE = 64;
static constexpr size_t GT_SERIAL_SIZE = 384;
static constexpr size_t ENCODED_DATA_SIZE = G1_SERIAL_SIZE + G2_SERIAL_SIZE + GT_SERIAL_SIZE; // 480

// ── Partition information sent to each client ───────────────────────────────
struct PartitionInfo {
    static constexpr int shares = 184;
    int num_clients;
    int client_id;
    int total_inputs;
    int num_wires;
    int num_gates;
    int out_n;
    int out_base;
    int gate_start;
    int gate_end;

    // Boundary wires this client needs (as consumer) — wire_id and producing client
    std::vector<std::pair<int,int>> boundary_in;  // (wire_id, producer_client_id)
    // Boundary wires this client produces (as producer) for later clients
    std::vector<std::pair<int,int>> boundary_out; // (wire_id, consumer_client_id)
    // Output wires owned by this client
    std::vector<int> output_wires;

    // Full gate data for this client's gate range: 4 ints per gate
    std::vector<int> gate_data;
    std::vector<int> owned_inputs, garbled_inputs;
    std::vector<std::pair<int, int>> input_selections;
};

inline emp::block hashBoundaryLabel(emp::block label, int wire, int consumer) {
    const uint64_t idx = (uint64_t(consumer) << 32) | uint32_t(wire);
    emp::Hash hash;
    hash.put(&idx, sizeof(idx));
    hash.put(&label, sizeof(label));
    char digest[emp::Hash::DIGEST_SIZE];
    hash.digest(digest);
    memcpy(&label, digest, sizeof(label));
    return label;
}

// ── Low-level send/recv helpers ─────────────────────────────────────────────

template<typename IO>
inline void sendInt(IO* io, int v) {
    io->send_data(&v, sizeof(int));
}
template<typename IO>
inline int recvInt(IO* io) {
    int v; io->recv_data(&v, sizeof(int)); return v;
}
inline uint32_t recvUint32(emp::NetIO* io) {
    uint32_t v; io->recv_data(&v, sizeof(uint32_t)); return v;
}
inline void sendBool(emp::NetIO* io, bool v) {
    uint8_t b = v ? 1 : 0;
    io->send_data(&b, 1);
}
inline void sendBlock(emp::NetIO* io, emp::block b) {
    io->send_block(&b, 1);
}
template<typename IO>
inline void sendIntVec(IO* io, const std::vector<int>& v) {
    int n = (int)v.size();
    sendInt(io, n);
    if (n > 0) io->send_data(v.data(), n * sizeof(int));
}
template<typename IO>
inline size_t recvCount(IO* io) {
    int n = recvInt(io);
    if (n < 0) throw std::runtime_error("Negative element count");
    return (size_t)n;
}
template<typename IO>
inline std::vector<int> recvIntVec(IO* io) {
    size_t n = recvCount(io);
    std::vector<int> v(n);
    if (n > 0) io->recv_data(v.data(), n * sizeof(int));
    return v;
}

// The public transfer kind distinguishes input wires from boundary wires.
inline uint64_t transferTag(int consumer, int wire) {
    return (uint64_t(consumer) << 32) | uint32_t(wire);
}

inline std::vector<std::pair<int, int>> inputContributions(const PartitionInfo& part) {
    std::vector<std::pair<int, int>> result;
    for (int wire : part.garbled_inputs) result.emplace_back(wire, part.client_id);
    for (auto entry : part.input_selections)
        if (entry.second != part.client_id) result.push_back(entry);
    return result;
}

inline void addOTEncoding(EncodedData& sum, const EncodedData& value) {
    G1::add(sum.part1, sum.part1, value.part1);
    G2::add(sum.part2, sum.part2, value.part2);
    GT::mul(sum.part3, sum.part3, value.part3);
}
// ── PartitionInfo send/recv ─────────────────────────────────────────────────

template<typename IO>
inline void sendPartitionInfo(IO* io, const PartitionInfo& pi) {
    sendInt(io, pi.num_clients);
    sendInt(io, pi.client_id);
    sendInt(io, pi.total_inputs);
    sendInt(io, pi.num_wires);
    sendInt(io, pi.num_gates);
    sendInt(io, pi.out_n);
    sendInt(io, pi.out_base);
    sendInt(io, pi.gate_start);
    sendInt(io, pi.gate_end);

    // boundary_in
    sendInt(io, (int)pi.boundary_in.size());
    for (auto& [w, prod] : pi.boundary_in) {
        sendInt(io, w); sendInt(io, prod);
    }
    // boundary_out
    sendInt(io, (int)pi.boundary_out.size());
    for (auto& [w, cons] : pi.boundary_out) {
        sendInt(io, w); sendInt(io, cons);
    }
    // output_wires
    sendIntVec(io, pi.output_wires);
    // gate_data
    sendIntVec(io, pi.gate_data);
    sendIntVec(io, pi.owned_inputs);
    sendIntVec(io, pi.garbled_inputs);
    sendInt(io, (int)pi.input_selections.size());
    for (auto [wire, consumer] : pi.input_selections) {
        sendInt(io, wire);
        sendInt(io, consumer);
    }
}

template<typename IO>
inline PartitionInfo recvPartitionInfo(IO* io) {
    PartitionInfo pi;
    pi.num_clients = recvInt(io);
    pi.client_id = recvInt(io);
    pi.total_inputs = recvInt(io);
    pi.num_wires = recvInt(io);
    pi.num_gates = recvInt(io);
    pi.out_n = recvInt(io);
    pi.out_base = recvInt(io);
    pi.gate_start = recvInt(io);
    pi.gate_end = recvInt(io);

    pi.boundary_in.resize(recvCount(io));
    for (auto& [wire, producer] : pi.boundary_in) {
        wire = recvInt(io);
        producer = recvInt(io);
    }
    pi.boundary_out.resize(recvCount(io));
    for (auto& [wire, consumer] : pi.boundary_out) {
        wire = recvInt(io);
        consumer = recvInt(io);
    }
    pi.output_wires = recvIntVec(io);
    pi.gate_data = recvIntVec(io);
    pi.owned_inputs = recvIntVec(io);
    pi.garbled_inputs = recvIntVec(io);
    pi.input_selections.resize(recvCount(io));
    for (auto& [wire, consumer] : pi.input_selections) {
        wire = recvInt(io);
        consumer = recvInt(io);
    }
    return pi;
}

class SetupFile {
public:
    SetupFile(const std::filesystem::path& path, std::ios::openmode mode)
        : stream_(path, mode | std::ios::binary) {
        if (!stream_) throw std::runtime_error("Cannot open " + path.string());
        stream_.exceptions(std::ios::badbit | std::ios::failbit);
    }
    void send_data(const void* data, size_t length) {
        stream_.write(static_cast<const char*>(data), length);
    }
    void recv_data(void* data, size_t length) {
        stream_.read(static_cast<char*>(data), length);
    }
    void close() { stream_.close(); }

private:
    std::fstream stream_;
};

inline std::filesystem::path partitionFile(const std::filesystem::path& public_setup, int client) {
    return public_setup / ("client-" + std::to_string(client) + ".bin");
}

inline PartitionInfo readPartition(const std::filesystem::path& public_setup, int client) {
    SetupFile file(partitionFile(public_setup, client), std::ios::in);
    auto pi = recvPartitionInfo(&file);
    if (pi.client_id != client || pi.num_clients <= client)
        throw std::runtime_error("Invalid client partition");
    return pi;
}

inline RunResult readExperiment(const std::filesystem::path& public_setup) {
    RunResult result{};
    std::ifstream file(public_setup / "experiment.txt");
    if (!(file >> result.n_clients >> result.circuit_name >> result.bit_width
              >> result.partition_mode >> result.total_boundary_pins) ||
        result.n_clients < 1 || result.total_boundary_pins < 0)
        throw std::runtime_error("Invalid public experiment metadata");
    result.experiment = "net_" + result.circuit_name + "_N" + std::to_string(result.n_clients) +
                        "_" + result.partition_mode;
    result.balanced = result.partition_mode != "unbal";
    return result;
}

inline uint64_t monotonicNanos() {
    timespec time;
    if (clock_gettime(CLOCK_MONOTONIC, &time) != 0)
        throw std::runtime_error("Cannot read monotonic clock");
    return uint64_t(time.tv_sec) * 1000000000 + time.tv_nsec;
}

inline uint64_t waitForBenchmarkStart(const std::string& role) {
    const char* sync_dir = std::getenv("ARE_BENCHMARK_SYNC");
    if (!sync_dir) return 0;
    const std::filesystem::path dir(sync_dir);
    std::ofstream ready(dir / (role + ".ready"));
    ready.close();
    if (!ready) throw std::runtime_error("Cannot mark " + role + " ready");
    const auto gate = dir / "start";
    while (!std::filesystem::exists(gate)) usleep(1000);
    uint64_t start;
    if (!(std::ifstream(gate) >> start)) throw std::runtime_error("Invalid benchmark start time");
    return start;
}

#pragma once

#include "net_serialize.h"
#include <cmath>
#include <limits>
#include <random>

namespace workload_noise {

struct InputConfig {
    std::string circuit;
    int owner;
    int first_wire;
    int width;
    int rounds;
};

inline bool supports(const std::string& circuit) {
    return circuit == "select" || circuit == "distinct" || circuit == "distincthist" || circuit == "lcb";
}

inline bool supportedWidth(int width) { return width >= 1 && width <= 30; }

struct PrivateRandom {
    using result_type = uint64_t;
    static constexpr result_type min() { return 0; }
    static constexpr result_type max() { return std::numeric_limits<result_type>::max(); }

    result_type operator()() {
        result_type draw;
        fillAREPrivateBytes(reinterpret_cast<unsigned char*>(&draw), sizeof(draw));
        return draw;
    }
};

// The existing workload circuits consume noise rounded and clamped to their wire widths.
template<typename Random>
int sampleGumbel(Random& rng, int width) {
    std::uniform_real_distribution<double> u01(1e-12, 1.0);
    const double noise = -2.0 * std::log(-std::log(u01(rng)));  // scale 2 at epsilon = 1
    const int bias = 1 << (width - 1);
    return static_cast<int>(std::clamp(std::round(noise + bias), 0.0, double((1 << width) - 1)));
}

template<typename Random>
int sampleLaplace(Random& rng, int width, double rate) {
    std::exponential_distribution<double> magnitude(rate);
    std::uniform_int_distribution<int> sign(0, 1);
    const double noise = (sign(rng) ? 1.0 : -1.0) * magnitude(rng);
    const int half_range = 1 << (width - 1);
    return static_cast<int>(std::clamp(std::round(noise), double(-half_range), double(half_range - 1)));
}

inline double lcbRate(int rounds) { return 1.0 / std::log(double(std::max(rounds, 2))); }

inline bool supplyInput(const std::filesystem::path& public_setup, const PartitionInfo& pi, std::string& bits) {
    const auto path = public_setup / "noise.txt";
    if (!std::filesystem::exists(path)) return false;

    std::ifstream file(path);
    InputConfig config{};
    if (!(file >> config.circuit >> config.owner >> config.first_wire >> config.width >> config.rounds)
        || !supports(config.circuit) || config.owner < 0 || config.owner >= pi.num_clients
        || !supportedWidth(config.width) || config.rounds < 1)
        throw std::runtime_error("Invalid client noise setup");

    const bool has_constant = config.circuit == "distincthist";
    const int noise_end = pi.total_inputs - has_constant;
    if (config.first_wire < 1 || config.first_wire >= noise_end
        || (noise_end - config.first_wire) % config.width != 0)
        throw std::runtime_error("Client noise does not fit the circuit's input wires");

    const auto first = std::lower_bound(pi.owned_inputs.begin(), pi.owned_inputs.end(), config.first_wire);
    const auto end = std::lower_bound(first, pi.owned_inputs.end(), noise_end);
    const bool is_noise_owner = pi.client_id == config.owner;
    const int owned_noise = is_noise_owner ? noise_end - config.first_wire : 0;
    if (bits.size() != static_cast<size_t>(first - pi.owned_inputs.begin())
        || bits.find_first_not_of("01") != std::string::npos || end - first != owned_noise)
        throw std::invalid_argument("Client noise sampling requires exactly the client's data bits");

    if (is_noise_owner) {
        PrivateRandom rng;
        const bool selection = config.circuit == "select";
        const double rate = config.circuit == "lcb" ? lcbRate(config.rounds) : 1.0;
        for (int wire = config.first_wire; wire < noise_end; wire += config.width) {
            const uint32_t value = selection ? sampleGumbel(rng, config.width)
                                             : sampleLaplace(rng, config.width, rate);
            for (int bit = 0; bit < config.width; ++bit)
                bits.push_back('0' + ((value >> bit) & 1));
        }
    }
    if (has_constant && end != pi.owned_inputs.end()) bits.push_back('1');
    return true;
}

} // namespace workload_noise

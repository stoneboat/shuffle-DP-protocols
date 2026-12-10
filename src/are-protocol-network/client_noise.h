#pragma once

#include "net_serialize.h"
#include "../are-protocol/noise.h"
#include <limits>

namespace client_noise {

struct InputConfig {
    std::string circuit;
    int owner;
    int first_wire;
    int width;
    int rounds;
    uint64_t scale = 0;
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

inline void supplyGaussianInput(const std::filesystem::path& public_setup, const PartitionInfo& pi, std::string& bits) {
    const auto path = public_setup / "gaussian.txt";
    if (!std::filesystem::exists(path)) return;
    std::ifstream file(path);
    int owner, first_noise_wire;
    int64_t limit;
    uint64_t sigma;
    if (!(file >> owner >> first_noise_wire >> limit >> sigma) ||
        owner < 0 || owner >= pi.num_clients || first_noise_wire < 1 || limit < 1 || sigma == 0)
        throw std::runtime_error("Invalid Gaussian setup");
    const int constant_wire = pi.total_inputs - 1;
    const int noise_width = constant_wire - first_noise_wire;
    if (noise_width < 2 || noise_width > 62 || limit >= (int64_t(1) << (noise_width - 1)))
        throw std::runtime_error("Gaussian noise does not fit the circuit's input wires");
    const auto first_noise = std::lower_bound(pi.owned_inputs.begin(), pi.owned_inputs.end(), first_noise_wire);
    const auto constant = std::lower_bound(first_noise, pi.owned_inputs.end(), constant_wire);
    const int owned_noise = int(constant - first_noise);
    if (bits.size() != size_t(first_noise - pi.owned_inputs.begin()) ||
        bits.find_first_not_of("01") != std::string::npos ||
        owned_noise != (pi.client_id == owner ? noise_width : 0))
        throw std::invalid_argument("Gaussian input must supply exactly the client's data bits");
    if (pi.client_id == owner) {
        const auto draw = uint64_t(noise::discreteGaussian(sigma, limit));
        for (int i = 0; i < noise_width; ++i) bits.push_back('0' + ((draw >> i) & 1));
    }
    if (constant != pi.owned_inputs.end()) bits.push_back('1');
}

inline double lcbRate(int rounds) { return 1.0 / std::log(double(std::max(rounds, 2))); }

inline void supplyInput(const std::filesystem::path& public_setup, const PartitionInfo& pi, std::string& bits) {
    const auto path = public_setup / "noise.txt";
    if (!std::filesystem::exists(path)) {
        supplyGaussianInput(public_setup, pi, bits);
        return;
    }

    std::ifstream file(path);
    InputConfig config{};
    if (!(file >> config.circuit >> config.owner >> config.first_wire >> config.width >> config.rounds)
        || !supports(config.circuit) || config.owner >= pi.num_clients
        || (config.owner < 0 && !(config.circuit == "lcb" && config.owner == -1))
        || config.width < 1 || config.width > 64 || config.rounds < 1)
        throw std::runtime_error("Invalid client noise setup");

    file >> std::ws;
    const bool discrete_lcb = config.circuit == "lcb" && !file.eof();
    if (discrete_lcb && (!(file >> config.scale) || !config.scale || config.owner != -1))
        throw std::runtime_error("Invalid discrete LCB scale or ownership");
    if (!discrete_lcb && !supportedWidth(config.width))
        throw std::runtime_error("Invalid noise width");

    const bool has_constant = config.circuit == "distincthist";
    const int noise_end = pi.total_inputs - has_constant;
    const bool local_nodes = config.circuit == "lcb" && config.owner == -1;
    if (config.first_wire < 1 || config.first_wire >= noise_end
        || (local_nodes && !discrete_lcb && pi.total_inputs - config.first_wire != config.first_wire))
        throw std::runtime_error("Client noise does not fit the circuit's input wires");

    const auto first = std::lower_bound(pi.owned_inputs.begin(), pi.owned_inputs.end(), config.first_wire);
    const auto end = std::lower_bound(first, pi.owned_inputs.end(), noise_end);
    const int owned_noise = int(end - first);
    const bool is_owner = pi.client_id == config.owner;
    if (bits.size() != static_cast<size_t>(first - pi.owned_inputs.begin())
        || bits.find_first_not_of("01") != std::string::npos
        || (!local_nodes && owned_noise != (is_owner ? noise_end - config.first_wire : 0)))
        throw std::invalid_argument("Client noise sampling requires exactly the client's data bits");

    const int sample_bits = config.circuit == "lcb" && is_owner ? config.first_wire : owned_noise;
    if (sample_bits % config.width != 0)
        throw std::runtime_error("Incomplete client noise word");
    if (sample_bits) {
        PrivateRandom rng;
        const bool selection = config.circuit == "select";
        // Three-field node layouts from saved runs use the historical rounded sampler.
        const double rate = config.circuit == "lcb" && !discrete_lcb ? lcbRate(config.rounds) : 1.0;
        for (int bit_offset = 0; bit_offset < sample_bits; bit_offset += config.width) {
            uint64_t value;
            if (discrete_lcb) value = noise::discreteLaplaceWord(config.scale);
            else if (selection) value = noise::biasedGumbel(rng, config.width);
            else value = noise::roundedLaplace(rng, config.width, rate);
            for (int bit = 0; bit < config.width; ++bit)
                bits.push_back('0' + ((value >> bit) & 1));
        }
    }
    if (has_constant && end != pi.owned_inputs.end()) bits.push_back('1');
}

} // namespace client_noise

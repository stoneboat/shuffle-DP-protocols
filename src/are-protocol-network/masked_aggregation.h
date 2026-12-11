#pragma once

#include "net_serialize.h"
#include <array>
#include <optional>

namespace masked_aggregation {

enum class Kind : uint8_t { input, boundary };

constexpr size_t scalar_bytes = 32;
constexpr size_t scalar_lists = 6;
constexpr size_t xor_list = scalar_lists;

struct Share {
    std::array<unsigned char, sizeof(uint64_t)> tag_bytes;
    Kind kind;
    uint8_t coordinate;
    std::array<unsigned char, scalar_bytes> payload;

    uint64_t tag() const {
        uint64_t value;
        memcpy(&value, tag_bytes.data(), sizeof(value));
        return value;
    }
};
static_assert(sizeof(Share) == sizeof(uint64_t) + 2 + scalar_bytes);
inline constexpr size_t batch_records = 2048;

using Masks = std::array<Fr, 3>;

inline void applyMask(EncodedData& value, const Masks& masks, const PublicParams& pp) {
    EncodedData pad;
    G1::mul(pad.part1, pp.g1, masks[0]);
    G2::mul(pad.part2, pp.g2, masks[1]);
    GT::pow(pad.part3, pp.gT, masks[2]);
    addOTEncoding(value, pad);
}

template<typename Direct, typename Relay>
void sendPair(Direct& direct, Relay& relay, const EncodedData& first, const EncodedData& second,
              uint64_t tag, std::optional<uint32_t> boundary_mask, int shares,
              const PublicParams& pp, double& write_us) {
    if (shares < 2) throw std::invalid_argument("Expected at least two shares per mask");
    Share record{};
    memcpy(record.tag_bytes.data(), &tag, sizeof(tag));
    record.kind = boundary_mask ? Kind::boundary : Kind::input;
    for (const auto* original : {&first, &second}) {
        Masks masks{sampleAREScalar(), sampleAREScalar(), sampleAREScalar()};
        EncodedData value = *original;
        applyMask(value, masks, pp);
        std::array<unsigned char, ENCODED_DATA_SIZE> bytes;
        if (value.part1.serialize(bytes.data(), G1_SERIAL_SIZE) != G1_SERIAL_SIZE ||
            value.part2.serialize(bytes.data() + G1_SERIAL_SIZE, G2_SERIAL_SIZE) != G2_SERIAL_SIZE ||
            value.part3.serialize(bytes.data() + G1_SERIAL_SIZE + G2_SERIAL_SIZE, GT_SERIAL_SIZE) != GT_SERIAL_SIZE)
            throw std::runtime_error("Cannot serialize masked BN254 triple");
        {
            ScopedTimer timer(write_us);
            direct.send_data(bytes.data(), bytes.size());
        }
        for (auto& remaining : masks) {
            for (int i = 0; i < shares; ++i) {
                Fr part = remaining;
                if (i + 1 < shares) {
                    part = sampleAREScalar();
                    remaining -= part;
                }
                if (part.serialize(record.payload.data(), scalar_bytes) != scalar_bytes)
                    throw std::runtime_error("Cannot serialize scalar share");
                relay.send_data(&record, sizeof(record));
            }
            ++record.coordinate;
        }
    }
    if (boundary_mask) {
        record.payload.fill(0);
        uint32_t remaining = *boundary_mask;
        for (int i = 0; i < shares; ++i) {
            uint32_t part = remaining;
            if (i + 1 < shares) {
                fillAREPrivateBytes(reinterpret_cast<unsigned char*>(&part), sizeof(part));
                remaining ^= part;
            }
            memcpy(record.payload.data(), &part, sizeof(part));
            relay.send_data(&record, sizeof(record));
        }
    }
}

struct PairSum {
    std::array<EncodedData, 2> enc;
    uint32_t mask = 0;
};

class Bucket {
    PairSum sum_;
    std::array<Masks, 2> masks_;
    std::array<int, scalar_lists + 1> remaining_;
    int direct_remaining_;

public:
    Bucket(Kind kind, int contributors, int shares) : direct_remaining_(contributors) {
        for (auto& value : sum_.enc) {
            value.part1.clear();
            value.part2.clear();
            value.part3.setOne();
        }
        for (auto& triple : masks_)
            for (auto& mask : triple) mask.clear();
        remaining_.fill(contributors * shares);
        if (kind == Kind::input) remaining_[xor_list] = 0;
    }

    template<typename Direct>
    void readDirect(Direct& direct, double& aggregate_us) {
        if (direct_remaining_ == 0) throw std::runtime_error("Unexpected direct contribution");
        for (auto& sum : sum_.enc) {
            std::array<unsigned char, ENCODED_DATA_SIZE> bytes;
            direct.recv_data(bytes.data(), bytes.size());
            ScopedTimer timer(aggregate_us);
            EncodedData value;
            if (value.part1.deserialize(bytes.data(), G1_SERIAL_SIZE) != G1_SERIAL_SIZE ||
                value.part2.deserialize(bytes.data() + G1_SERIAL_SIZE, G2_SERIAL_SIZE) != G2_SERIAL_SIZE ||
                value.part3.deserialize(bytes.data() + G1_SERIAL_SIZE + G2_SERIAL_SIZE, GT_SERIAL_SIZE) != GT_SERIAL_SIZE ||
                !value.part1.isValidOrder() || !value.part2.isValidOrder() || !isValidGT(value.part3))
                throw std::runtime_error("Invalid masked BN254 triple");
            addOTEncoding(sum, value);
        }
        --direct_remaining_;
    }

    void addShare(const Share& share) {
        const size_t coordinate = share.coordinate;
        if (coordinate >= remaining_.size() || remaining_[coordinate] == 0)
            throw std::runtime_error("Unexpected mask share coordinate or count");
        if (coordinate == xor_list) {
            uint32_t part;
            memcpy(&part, share.payload.data(), sizeof(part));
            if (std::any_of(share.payload.begin() + sizeof(part), share.payload.end(),
                            [](unsigned char byte) { return byte != 0; }))
                throw std::runtime_error("Invalid XOR share padding");
            sum_.mask ^= part;
        } else {
            Fr part;
            if (part.deserialize(share.payload.data(), scalar_bytes) != scalar_bytes)
                throw std::runtime_error("Invalid scalar mask share");
            masks_[coordinate / 3][coordinate % 3] += part;
        }
        --remaining_[coordinate];
    }

    PairSum unmask(const PublicParams& pp) const {
        if (direct_remaining_ || std::any_of(remaining_.begin(), remaining_.end(), [](int n) { return n != 0; }))
            throw std::runtime_error("Missing masked contribution or mask share");
        PairSum result = sum_;
        for (size_t i = 0; i < result.enc.size(); ++i) {
            const auto& masks = masks_[i];
            applyMask(result.enc[i], {-masks[0], -masks[1], -masks[2]}, pp);
        }
        return result;
    }
};

}

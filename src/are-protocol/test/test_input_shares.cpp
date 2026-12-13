#include "../../are-protocol-network/masked_aggregation.h"
#include "../../are-protocol-network/whole_label.h"
#include <random>

using namespace masked_aggregation;

struct Relay {
    std::vector<Share> records;
    void send_data(const void* data, size_t size) {
        assert(size == sizeof(Share));
        records.push_back(*static_cast<const Share*>(data));
    }
};

template<typename F>
static void expectFailure(F f) {
    try {
        f();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Expected invalid aggregation to fail");
}

static PairSum aggregate(const whole_label::Encoding& sender, const whole_label::Encoding& receiver,
                         std::optional<XorMask> a, std::optional<XorMask> b,
                         int shares, const PublicParams& pp) {
    const Kind kind = a ? Kind::boundary : Kind::input;
    emp::MemIO alice, bob;
    Relay relay;
    double write_us = 0;
    sendPair(alice, relay, sender[0], sender[1], 713, a, shares, pp, write_us);
    sendPair(bob, relay, receiver[0], receiver[1], 713, b, shares, pp, write_us);
    const size_t lists = a ? 7 : 6;
    assert(relay.records.size() == 2 * lists * shares);
    assert(alice.size == 960 && bob.size == 960);

    Bucket bucket(kind, 2, shares);
    double elapsed = 0;
    bucket.readDirect(bob, elapsed);
    bucket.readDirect(alice, elapsed);
    expectFailure([&] { bucket.unmask(pp); });
    std::mt19937 rng(42);
    std::shuffle(relay.records.begin(), relay.records.end(), rng);
    auto corrupt = relay.records.front();
    corrupt.coordinate = 0;
    corrupt.payload.fill(255);
    expectFailure([&] { bucket.addShare(corrupt); });
    corrupt.coordinate = 7;
    expectFailure([&] { bucket.addShare(corrupt); });
    std::array<int, 7> counts{};
    for (const auto& record : relay.records) {
        assert(record.tag() == 713 && record.kind == kind && record.coordinate < lists);
        ++counts.at(record.coordinate);
        bucket.addShare(record);
    }
    for (size_t i = 0; i < lists; ++i)
        assert(counts[i] == 2 * shares);
    expectFailure([&] { bucket.addShare(relay.records.front()); });
    return bucket.unmask(pp);
}

static void checkWholeLabels() {
    using namespace whole_label;
    if (sodium_init() < 0) throw std::runtime_error("Cannot initialize libsodium");
    RabinOTARE ot;
    ot.Setup();
    constexpr int shares = 184;
    const auto first = emp::makeBlock(0x1234, 0x5678);
    const auto second = emp::makeBlock(0x90ab, 0xcdef);
    for (int choice : {0, 1}) {
        Ciphertexts<16> payload;
        auto sender = encodeSender<16>(ot, {bytes(first), bytes(second)}, 713, payload);
        auto receiver = encodeReceiver(ot, choice);
        auto sum = aggregate(sender, receiver,
                             std::nullopt, std::nullopt, shares, ot.getParams());
        assert(decode<16>(sum.enc, payload, 713) == bytes(choice ? second : first));
        expectFailure([&] { decode<16>(sum.enc, payload, 714); });
        for (auto& slot : payload) slot.back() ^= 1;
        expectFailure([&] { decode<16>(sum.enc, payload, 713); });
        for (unsigned char j = 0; j < 2; ++j)
            payload[j] = derive<16>(RabinOTARE::DecodeElement(sum.enc[j]), 713, j);
        expectFailure([&] { decode<16>(sum.enc, payload, 713); });

        Boundary mask, hashes;
        fillAREPrivateBytes(mask.data(), mask.size());
        fillAREPrivateBytes(hashes.data(), hashes.size());
        const auto regular = concatenate(first, second);
        const auto swapped = concatenate(second, first);
        Ciphertexts<32> rows;
        sender = encodeSender<32>(ot, {xorMask(regular, mask), xorMask(swapped, mask)}, 713, rows);
        receiver = encodeReceiver(ot, choice);
        sum = aggregate(sender, receiver,
                        mask, hashes, shares, ot.getParams());
        assert(xorMask(decode<32>(sum.enc, rows, 713), sum.mask) == xorMask(choice ? swapped : regular, hashes));
    }
}

int main() {
    checkWholeLabels();
    RabinOTARE ot;
    ot.Setup();
    EncodedData identity;
    identity.part1.clear();
    identity.part2.clear();
    identity.part3.setOne();
    emp::MemIO direct;
    Relay relay;
    double write_us = 0;
    expectFailure([&] { sendPair(direct, relay, identity, identity, 1, std::nullopt, 0,
                                 ot.getParams(), write_us); });
    constexpr int shares = 2;
    sendPair(direct, relay, identity, identity, 1, XorMask{}, shares, ot.getParams(), write_us);
    Bucket bucket(Kind::boundary, 1, shares);
    for (const auto& record : relay.records) bucket.addShare(record);
    expectFailure([&] { bucket.unmask(ot.getParams()); });
    double elapsed = 0;
    bucket.readDirect(direct, elapsed);
    auto sum = bucket.unmask(ot.getParams());
    for (const auto& value : sum.enc)
        assert(value.part1.isZero() && value.part2.isZero() && value.part3.isOne());
    assert(sum.mask == XorMask{});
    std::cout << "Masked input and boundary aggregation checks passed\n";
}

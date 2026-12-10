#include "../../are-protocol-network/masked_aggregation.h"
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

static PairSum aggregate(const SenderEncoding& sender, const ReceiverEncoding& receiver,
                         std::optional<uint32_t> a, std::optional<uint32_t> b, int shares, const PublicParams& pp) {
    const Kind kind = a ? Kind::boundary : Kind::input;
    emp::MemIO alice, bob;
    Relay relay;
    double write_us = 0;
    sendPair(alice, relay, sender.enc1, sender.enc2, 713, a, shares, pp, write_us);
    sendPair(bob, relay, receiver.enc1, receiver.enc2, 713, b, shares, pp, write_us);
    const size_t lists = a ? 7 : 6;
    assert(relay.records.size() == lists * 2 * shares);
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
    for (size_t i = 0; i < lists; ++i) assert(counts[i] == 2 * shares);
    expectFailure([&] { bucket.addShare(relay.records.front()); });
    return bucket.unmask(pp);
}

int main() {
    StringOTARE ot(8, 4);
    ot.Setup();
    const std::vector<int> first{1,0,1,0,1,0,0,1}, second{0,1,0,1,0,1,1,0};
    for (int choice : {0, 1}) for (int shares : {2, 3, 184}) {
        auto sender = ot.EncodeSender(first, second);
        auto receiver = ot.EncodeReceiver(choice);
        auto sum = aggregate(sender, receiver, std::nullopt, std::nullopt, shares, ot.getParams());
        assert(ot.DecodeAggregated(sum.enc[0], sum.enc[1]) == (choice ? second : first));
    }
    PermXOTARE pxt(2, 4);
    pxt.Setup();
    for (int choice : {0, 1}) for (int shares : {2, 184}) {
        auto sender = pxt.EncodeSender({0,1}, {1,0});
        auto receiver = pxt.EncodeReceiver(choice, {1,1}, {0,0});
        auto sum = aggregate(sender.ot_enc, receiver.ot_enc, packBoundaryMask(sender.r),
                             packBoundaryMask(receiver.s_concat), shares, ot.getParams());
        std::vector<int> mask(4);
        for (int i = 0; i < 4; ++i) mask[i] = (sum.mask >> i) & 1;
        assert(pxt.DecodeAggregated(sum.enc[0], sum.enc[1], mask) == pxt.Decode(sender, receiver));
    }

    EncodedData identity;
    identity.part1.clear();
    identity.part2.clear();
    identity.part3.setOne();
    emp::MemIO direct;
    Relay relay;
    double write_us = 0;
    expectFailure([&] { sendPair(direct, relay, identity, identity, 1, std::nullopt, 0, ot.getParams(), write_us); });
    sendPair(direct, relay, identity, identity, 1, 0, 2, ot.getParams(), write_us);
    Bucket bucket(Kind::boundary, 1, 2);
    for (const auto& record : relay.records) bucket.addShare(record);
    expectFailure([&] { bucket.unmask(ot.getParams()); });
    double elapsed = 0;
    bucket.readDirect(direct, elapsed);
    auto sum = bucket.unmask(ot.getParams());
    for (const auto& value : sum.enc)
        assert(value.part1.isZero() && value.part2.isZero() && value.part3.isOne());
    assert(sum.mask == 0);
    std::cout << "Masked input and boundary aggregation checks passed\n";
}

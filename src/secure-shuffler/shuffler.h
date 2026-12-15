#pragma once

#include "crypto.h"

#include <algorithm>
#include <cstdint>
#include <future>
#include <iterator>
#include <string_view>
#include <utility>

namespace secure_shuffler {

namespace detail {
template<class Draw>
inline std::uint64_t uniform_index64(std::uint64_t bound, Draw draw) {
    const std::uint64_t threshold = (std::uint64_t{0} - bound) % bound;
    std::uint64_t value;
    do {
        value = draw();
    } while (value < threshold);
    return value % bound;
}

// Fisher-Yates with a draw uniform in [0, remaining).
template<class Draw>
inline void permute(Bytes* batch, std::size_t count, Draw draw) {
    for (auto remaining = count; remaining > 1; --remaining) {
        auto index = draw(remaining);
        std::swap(batch[remaining - 1], batch[index]);
    }
}

class RandomWords {
public:
    std::uint64_t next() {
        if (cursor_ == words_.size()) {
            randombytes_buf(words_.data(), sizeof(words_));
            cursor_ = 0;
        }
        return words_[cursor_++];
    }
    ~RandomWords() { sodium_memzero(words_.data(), sizeof(words_)); }
private:
    std::array<std::uint64_t, 512> words_;
    std::size_t cursor_ = words_.size();
};

// Give each record an independent fair bucket bit. A worker only touches its own range.
template<class DrawWord>
inline std::size_t splitBuckets(Bytes* batch, std::size_t count, DrawWord draw) {
    std::size_t left = 0;
    for (std::size_t base = 0; base < count;) {
        const auto block = std::min<std::size_t>(64, count - base);
        std::uint64_t bits = draw();
        if (block < 64) bits &= (std::uint64_t{1} << block) - 1;
        while (bits) {
            const auto offset = __builtin_ctzll(bits);
            std::swap(batch[left++], batch[base + offset]);
            bits &= bits - 1; // Consume the lowest set bit.
        }
        base += block;
    }
    return left;
}

inline constexpr std::size_t min_worker_records = 1U << 20;

inline void shuffleRange(Bytes* batch, std::size_t count, std::size_t workers) {
    RandomWords random;
    if (workers < 2 || count < 2 * min_worker_records) {
        permute(batch, count, [&](std::size_t bound) {
            return uniform_index64(bound, [&] { return random.next(); });
        });
        return;
    }
    const auto left = splitBuckets(batch, count, [&] { return random.next(); });
    auto first = std::async(std::launch::async, shuffleRange, batch, left, workers / 2);
    shuffleRange(batch + left, count - left, workers - workers / 2);
    first.get();
}
} // namespace detail

class Shuffler {
public:
    Shuffler() { detail::initialize_sodium(); }

    // Only the ciphertext is queued. Transport metadata is borrowed for this call.
    void submit(Bytes ciphertext, std::string_view /*sender_metadata*/ = {}) {
        pending_.push_back(std::move(ciphertext));
    }

    // Pool every reader's ciphertexts before drawing a single global permutation.
    void collect(std::vector<std::vector<Bytes>>& readers) {
        auto count = pending_.size();
        for (const auto& reader : readers) count += reader.size();
        pending_.reserve(count);
        for (auto& reader : readers) {
            std::move(reader.begin(), reader.end(), std::back_inserter(pending_));
            std::vector<Bytes>().swap(reader);
        }
    }

    std::vector<Bytes> flush(std::size_t workers = 1) {
        std::vector<Bytes> outgoing;
        outgoing.swap(pending_);
        detail::shuffleRange(outgoing.data(), outgoing.size(), workers);
        return outgoing;
    }

private:
    std::vector<Bytes> pending_;
};

} // namespace secure_shuffler

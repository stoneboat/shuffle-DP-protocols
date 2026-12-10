#pragma once

#include "crypto.h"

#include <cstdint>
#include <limits>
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

inline std::size_t shuffle_index(std::size_t bound) {
    if (bound <= std::numeric_limits<std::uint32_t>::max())
        return randombytes_uniform(static_cast<std::uint32_t>(bound));
    return uniform_index64(bound, [] {
        std::uint64_t value;
        randombytes_buf(&value, sizeof(value));
        return value;
    });
}

// Fisher-Yates with a draw uniform in [0, remaining).
template<class Draw>
inline void permute(std::vector<Bytes>& batch, Draw draw) {
    for (auto remaining = batch.size(); remaining > 1; --remaining) {
        auto index = draw(remaining);
        std::swap(batch[remaining - 1], batch[index]);
    }
}
} // namespace detail

class Shuffler {
public:
    Shuffler() { detail::initialize_sodium(); }

    // Only the ciphertext is queued. Transport metadata is borrowed for this call.
    void submit(Bytes ciphertext, std::string_view /*sender_metadata*/ = {}) {
        pending_.push_back(std::move(ciphertext));
    }

    std::vector<Bytes> flush() {
        std::vector<Bytes> outgoing;
        outgoing.swap(pending_);
        detail::permute(outgoing, detail::shuffle_index);
        return outgoing;
    }

private:
    std::vector<Bytes> pending_;
};

} // namespace secure_shuffler

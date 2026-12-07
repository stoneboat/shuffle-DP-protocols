#pragma once

#include "crypto.h"

#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

namespace secure_shuffler {

namespace detail {
// Fisher-Yates with a draw uniform in [0, remaining).
template<class Draw>
inline void permute(std::vector<Bytes>& batch, Draw draw) {
    for (auto remaining = batch.size(); remaining > 1; --remaining) {
        auto index = draw(static_cast<std::uint32_t>(remaining));
        std::swap(batch[remaining - 1], batch[index]);
    }
}
} // namespace detail

class Shuffler {
public:
    Shuffler() { detail::initialize_sodium(); }

    // Only the ciphertext is queued. Transport metadata is borrowed for this call.
    void submit(Bytes ciphertext, std::string_view /*sender_metadata*/ = {}) {
        if (pending_.size() == std::numeric_limits<std::uint32_t>::max()) {
            throw std::length_error("batch exceeds randombytes_uniform range");
        }
        pending_.push_back(std::move(ciphertext));
    }

    std::vector<Bytes> flush() {
        std::vector<Bytes> outgoing;
        outgoing.swap(pending_);
        detail::permute(outgoing, randombytes_uniform);
        return outgoing;
    }

private:
    std::vector<Bytes> pending_;
};

} // namespace secure_shuffler

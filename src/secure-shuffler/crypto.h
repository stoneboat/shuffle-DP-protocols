#pragma once

#include <sodium.h>

#include <array>
#include <stdexcept>
#include <vector>

namespace secure_shuffler {

using Bytes = std::vector<unsigned char>;
using PublicKey = std::array<unsigned char, crypto_box_PUBLICKEYBYTES>;
using SecretKey = std::array<unsigned char, crypto_box_SECRETKEYBYTES>;

namespace detail {
inline void initialize_sodium() {
    static const int status = sodium_init();
    if (status < 0) throw std::runtime_error("libsodium initialization failed");
}
} // namespace detail

class Client {
public:
    explicit Client(const PublicKey& analyzer_key) : public_key_(analyzer_key) {
        detail::initialize_sodium();
    }

    Bytes encrypt(const Bytes& message) const {
        Bytes sealed;
        if (message.size() > sealed.max_size() - crypto_box_SEALBYTES ||
            message.size() > crypto_box_MESSAGEBYTES_MAX) {
            throw std::length_error("message exceeds sealed-box capacity");
        }
        sealed.resize(message.size() + crypto_box_SEALBYTES);
        if (crypto_box_seal(sealed.data(), message.data(), message.size(), public_key_.data()) != 0) {
            throw std::runtime_error("sealed-box encryption failed");
        }
        return sealed;
    }

private:
    PublicKey public_key_;
};

class Analyzer {
public:
    Analyzer() {
        detail::initialize_sodium();
        if (crypto_box_keypair(public_key_.data(), secret_key_.data()) != 0) {
            sodium_memzero(secret_key_.data(), secret_key_.size());
            throw std::runtime_error("analyzer key generation failed");
        }
    }

    Analyzer(const PublicKey& public_key, const SecretKey& secret_key)
        : public_key_(public_key), secret_key_(secret_key) {
        detail::initialize_sodium();
    }

    Analyzer(const Analyzer&) = delete;
    Analyzer& operator=(const Analyzer&) = delete;
    ~Analyzer() { sodium_memzero(secret_key_.data(), secret_key_.size()); }

    PublicKey public_key() const { return public_key_; }

    Bytes decrypt(const Bytes& sealed) const {
        if (sealed.size() < crypto_box_SEALBYTES) {
            throw std::invalid_argument("invalid sealed box");
        }
        Bytes message(sealed.size() - crypto_box_SEALBYTES);
        if (crypto_box_seal_open(message.data(), sealed.data(), sealed.size(),
                                 public_key_.data(), secret_key_.data()) != 0) {
            throw std::invalid_argument("invalid sealed box");
        }
        return message;
    }

private:
    PublicKey public_key_{};
    SecretKey secret_key_{};
};

} // namespace secure_shuffler

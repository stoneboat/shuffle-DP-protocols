#pragma once

#include <sodium.h>

#include <array>
#include <optional>
#include <stdexcept>
#include <vector>

namespace secure_shuffler {

using Bytes = std::vector<unsigned char>;
using PublicKey = std::array<unsigned char, crypto_box_PUBLICKEYBYTES>;
using SecretKey = std::array<unsigned char, crypto_box_SECRETKEYBYTES>;

struct SessionKey {
    std::array<unsigned char, crypto_aead_xchacha20poly1305_ietf_KEYBYTES> bytes{};
    ~SessionKey() { sodium_memzero(bytes.data(), bytes.size()); }
};

inline constexpr std::size_t nonce_bytes = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
inline constexpr std::size_t common_key_overhead = nonce_bytes + crypto_aead_xchacha20poly1305_ietf_ABYTES;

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

    explicit Client(const SessionKey& key) : session_key_(key) {
        detail::initialize_sodium();
    }

    Bytes encrypt(const Bytes& message) const {
        Bytes sealed;
        if (session_key_) {
            if (message.size() > sealed.max_size() - common_key_overhead ||
                message.size() > crypto_aead_xchacha20poly1305_ietf_MESSAGEBYTES_MAX)
                throw std::length_error("message exceeds XChaCha20-Poly1305 capacity");
            sealed.resize(message.size() + common_key_overhead);
            auto* nonce = sealed.data();
            randombytes_buf(nonce, nonce_bytes);
            if (crypto_aead_xchacha20poly1305_ietf_encrypt(
                    nonce + nonce_bytes, nullptr, message.data(), message.size(), nullptr, 0,
                    nullptr, nonce, session_key_->bytes.data()) != 0)
                throw std::runtime_error("share encryption failed");
            return sealed;
        }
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
    PublicKey public_key_{};
    std::optional<SessionKey> session_key_;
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

    explicit Analyzer(const SessionKey& key) : session_key_(key) {
        detail::initialize_sodium();
    }

    Analyzer(const Analyzer&) = delete;
    Analyzer& operator=(const Analyzer&) = delete;
    ~Analyzer() { sodium_memzero(secret_key_.data(), secret_key_.size()); }

    PublicKey public_key() const {
        if (session_key_) throw std::logic_error("common-key mode has no public key");
        return public_key_;
    }

    std::size_t overhead() const { return session_key_ ? common_key_overhead : crypto_box_SEALBYTES; }

    Bytes decrypt(const Bytes& sealed) const {
        if (sealed.size() < overhead()) throw std::invalid_argument("truncated encrypted record");
        Bytes message(sealed.size() - overhead());
        if (session_key_) {
            const auto* nonce = sealed.data();
            if (crypto_aead_xchacha20poly1305_ietf_decrypt(
                    message.data(), nullptr, nullptr, nonce + nonce_bytes, sealed.size() - nonce_bytes,
                    nullptr, 0, nonce, session_key_->bytes.data()) != 0)
                throw std::invalid_argument("share authentication failed");
            return message;
        }
        if (crypto_box_seal_open(message.data(), sealed.data(), sealed.size(),
                                 public_key_.data(), secret_key_.data()) != 0) {
            throw std::invalid_argument("invalid sealed box");
        }
        return message;
    }

private:
    PublicKey public_key_{};
    SecretKey secret_key_{};
    std::optional<SessionKey> session_key_;
};

} // namespace secure_shuffler

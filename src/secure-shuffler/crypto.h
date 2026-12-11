#pragma once

#include <sodium.h>

#ifndef crypto_aead_aegis128l_KEYBYTES
#error "AEGIS-128L requires libsodium >= 1.0.19. Use the MPC libsodium 1.0.20 install prefix."
#endif

#include <array>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace secure_shuffler {

using Bytes = std::vector<unsigned char>;
using PublicKey = std::array<unsigned char, crypto_box_PUBLICKEYBYTES>;
using SecretKey = std::array<unsigned char, crypto_box_SECRETKEYBYTES>;

struct SessionKey {
    std::array<unsigned char, crypto_aead_xchacha20poly1305_ietf_KEYBYTES> bytes{};
    ~SessionKey() { sodium_memzero(bytes.data(), bytes.size()); }
};

enum class CommonCipher { aegis128l, xchacha, xsalsa };
inline constexpr auto default_cipher = CommonCipher::aegis128l;

inline const char* cipherName(CommonCipher cipher) {
    if (cipher == CommonCipher::aegis128l) return "aegis-128l";
    return cipher == CommonCipher::xchacha ? "xchacha20-poly1305" : "xsalsa20-poly1305";
}

inline CommonCipher parseCipher(std::string_view name) {
    for (const auto cipher : {CommonCipher::aegis128l, CommonCipher::xchacha, CommonCipher::xsalsa})
        if (name == cipherName(cipher)) return cipher;
    throw std::invalid_argument("Unknown common-key cipher");
}

inline constexpr std::size_t nonceBytes(CommonCipher cipher) {
    return cipher == CommonCipher::aegis128l ? crypto_aead_aegis128l_NPUBBYTES : crypto_secretbox_NONCEBYTES;
}
inline constexpr std::size_t cipherOverhead(CommonCipher cipher) {
    return nonceBytes(cipher) + (cipher == CommonCipher::aegis128l ? crypto_aead_aegis128l_ABYTES : crypto_secretbox_MACBYTES);
}
static_assert(crypto_secretbox_NONCEBYTES == crypto_aead_xchacha20poly1305_ietf_NPUBBYTES
              && crypto_secretbox_MACBYTES == crypto_aead_xchacha20poly1305_ietf_ABYTES);
static_assert(crypto_aead_aegis128l_KEYBYTES <= sizeof(SessionKey));

namespace detail {
inline void initialize_sodium() {
    static const int status = sodium_init();
    if (status < 0) throw std::runtime_error("libsodium initialization failed");
}

inline std::size_t batchBytes(std::size_t width, std::size_t count) {
    if (count && width > Bytes().max_size() / count) throw std::length_error("Encrypted batch too large");
    return width * count;
}
} // namespace detail

class Client {
public:
    explicit Client(const PublicKey& analyzer_key) : public_key_(analyzer_key) {
        detail::initialize_sodium();
    }

    explicit Client(const SessionKey& key, CommonCipher cipher = default_cipher)
        : session_key_(key), cipher_(cipher) { detail::initialize_sodium(); }

    std::size_t overhead() const { return session_key_ ? cipherOverhead(cipher_) : crypto_box_SEALBYTES; }

    // Each output is an independently authenticated record, including its own nonce.
    Bytes encryptRecords(const unsigned char* messages, std::size_t width, std::size_t count) const {
        if (width > Bytes().max_size() - overhead() || width > crypto_box_MESSAGEBYTES_MAX ||
            (session_key_ && cipher_ == CommonCipher::aegis128l && width > crypto_aead_aegis128l_MESSAGEBYTES_MAX) ||
            width > crypto_aead_xchacha20poly1305_ietf_MESSAGEBYTES_MAX || width > crypto_secretbox_MESSAGEBYTES_MAX)
            throw std::length_error("Message exceeds cipher capacity");
        const auto stride = width + overhead();
        Bytes out(detail::batchBytes(stride, count));
        const auto nonce_bytes = nonceBytes(cipher_);
        Bytes nonces;
        if (session_key_ && count) {
            nonces.resize(count * nonce_bytes);
            randombytes_buf(nonces.data(), nonces.size());
        }
        int failed = 0;
#ifdef _OPENMP
        #pragma omp parallel for if(count >= 128) schedule(static) reduction(|:failed)
#endif
        for (std::size_t i = 0; i < count; ++i) {
            auto* box = out.data() + i * stride;
            const auto* msg = width ? messages + i * width : messages;
            if (!session_key_) {
                failed |= crypto_box_seal(box, msg, width, public_key_.data());
            } else {
                std::memcpy(box, nonces.data() + i * nonce_bytes, nonce_bytes);
                if (cipher_ == CommonCipher::aegis128l)
                    failed |= crypto_aead_aegis128l_encrypt(box + nonce_bytes, nullptr, msg, width, nullptr, 0,
                                                            nullptr, box, session_key_->bytes.data());
                else if (cipher_ == CommonCipher::xsalsa)
                    failed |= crypto_secretbox_easy(box + nonce_bytes, msg, width, box, session_key_->bytes.data());
                else
                    failed |= crypto_aead_xchacha20poly1305_ietf_encrypt(box + nonce_bytes, nullptr, msg, width,
                                                nullptr, 0, nullptr, box, session_key_->bytes.data());
            }
        }
        if (failed) throw std::runtime_error("Share encryption failed");
        return out;
    }

    Bytes encrypt(const Bytes& message) const { return encryptRecords(message.data(), message.size(), 1); }

private:
    PublicKey public_key_{};
    std::optional<SessionKey> session_key_;
    CommonCipher cipher_ = default_cipher;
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
        : public_key_(public_key), secret_key_(secret_key) { detail::initialize_sodium(); }

    explicit Analyzer(const SessionKey& key, CommonCipher cipher = default_cipher)
        : session_key_(key), cipher_(cipher) { detail::initialize_sodium(); }

    Analyzer(const Analyzer&) = delete;
    Analyzer& operator=(const Analyzer&) = delete;
    ~Analyzer() { sodium_memzero(secret_key_.data(), secret_key_.size()); }

    PublicKey public_key() const {
        if (session_key_) throw std::logic_error("common-key mode has no public key");
        return public_key_;
    }

    std::size_t overhead() const { return session_key_ ? cipherOverhead(cipher_) : crypto_box_SEALBYTES; }
    const char* cipherName() const {
        return session_key_ ? secure_shuffler::cipherName(cipher_) : "sealed-box";
    }

    Bytes decryptRecords(const unsigned char* boxes, std::size_t stride, std::size_t count) const {
        if (stride < overhead()) throw std::invalid_argument("Truncated encrypted record");
        detail::batchBytes(stride, count);
        const auto width = stride - overhead();
        const auto nonce_bytes = nonceBytes(cipher_);
        Bytes out(detail::batchBytes(width, count));
        int failed = 0;
#ifdef _OPENMP
        #pragma omp parallel for if(count >= 128) schedule(static) reduction(|:failed)
#endif
        for (std::size_t i = 0; i < count; ++i) {
            const auto* box = boxes + i * stride;
            unsigned char empty;
            auto* msg = width ? out.data() + i * width : &empty;
            if (!session_key_)
                failed |= crypto_box_seal_open(msg, box, stride, public_key_.data(), secret_key_.data());
            else if (cipher_ == CommonCipher::aegis128l)
                failed |= crypto_aead_aegis128l_decrypt(msg, nullptr, nullptr, box + nonce_bytes, stride - nonce_bytes,
                                                         nullptr, 0, box, session_key_->bytes.data());
            else if (cipher_ == CommonCipher::xsalsa)
                failed |= crypto_secretbox_open_easy(msg, box + nonce_bytes, stride - nonce_bytes,
                                                     box, session_key_->bytes.data());
            else
                failed |= crypto_aead_xchacha20poly1305_ietf_decrypt(msg, nullptr, nullptr, box + nonce_bytes,
                                             stride - nonce_bytes, nullptr, 0, box, session_key_->bytes.data());
        }
        if (failed) throw std::invalid_argument("Share authentication failed");
        return out;
    }

    Bytes decrypt(const Bytes& sealed) const { return decryptRecords(sealed.data(), sealed.size(), 1); }

private:
    PublicKey public_key_{};
    SecretKey secret_key_{};
    std::optional<SessionKey> session_key_;
    CommonCipher cipher_ = default_cipher;
};

} // namespace secure_shuffler

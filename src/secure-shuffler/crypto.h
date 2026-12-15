#pragma once

#include <sodium.h>
#ifndef crypto_aead_aegis128l_KEYBYTES
#error "AEGIS-128L requires libsodium >= 1.0.19"
#endif

#include <array>
#include <cstring>
#include <istream>
#include <stdexcept>
#include <vector>

namespace secure_shuffler {

using Bytes = std::vector<unsigned char>;
inline constexpr size_t nonce_bytes = crypto_aead_aegis128l_NPUBBYTES;

namespace detail {
inline void initialize_sodium() {
    static const int status = sodium_init();
    if (status < 0) throw std::runtime_error("libsodium initialization failed");
}

inline size_t batchBytes(size_t width, size_t count) {
    if (count && width > Bytes().max_size() / count) throw std::length_error("Encrypted batch too large");
    return width * count;
}
} // namespace detail

struct SessionKey {
    std::array<unsigned char, crypto_aead_aegis128l_KEYBYTES> bytes{};
    ~SessionKey() { sodium_memzero(bytes.data(), bytes.size()); }

    static SessionKey generate() {
        detail::initialize_sodium();
        SessionKey key;
        crypto_aead_aegis128l_keygen(key.bytes.data());
        return key;
    }

    static SessionKey read(std::istream& input) {
        SessionKey key;
        if (!input.read(reinterpret_cast<char*>(key.bytes.data()), key.bytes.size()) ||
            input.peek() != std::char_traits<char>::eof() || input.bad())
            throw std::runtime_error("Expected one AEGIS-128L session key on stdin");
        return key;
    }
};

// Each record carries its own random nonce and authentication tag. The relay
// can permute the records without knowing which client encrypted any plaintext.
class ShareCipher {
    SessionKey key_;
public:
    explicit ShareCipher(const SessionKey& key) : key_(key) { detail::initialize_sodium(); }

    static constexpr size_t overhead() { return nonce_bytes + crypto_aead_aegis128l_ABYTES; }

    Bytes encryptRecords(const unsigned char* messages, size_t width, size_t count) const {
        if (width > Bytes().max_size() - overhead() || width > crypto_aead_aegis128l_MESSAGEBYTES_MAX)
            throw std::length_error("Message exceeds cipher capacity");
        const auto stride = width + overhead();
        Bytes out(detail::batchBytes(stride, count));
        Bytes nonces(count * nonce_bytes);
        if (count) randombytes_buf(nonces.data(), nonces.size());
        int failed = 0;
#ifdef _OPENMP
        #pragma omp parallel for if(count >= 128) schedule(static) reduction(|:failed)
#endif
        for (size_t i = 0; i < count; ++i) {
            auto* record = out.data() + i * stride;
            std::memcpy(record, nonces.data() + i * nonce_bytes, nonce_bytes);
            const auto* msg = width ? messages + i * width : messages;
            failed |= crypto_aead_aegis128l_encrypt(record + nonce_bytes, nullptr, msg, width,
                                                     nullptr, 0, nullptr, record, key_.bytes.data());
        }
        if (failed) throw std::runtime_error("Share encryption failed");
        return out;
    }

    Bytes decryptRecords(const unsigned char* records, size_t stride, size_t count) const {
        if (stride < overhead()) throw std::invalid_argument("Truncated encrypted record");
        detail::batchBytes(stride, count);
        const auto width = stride - overhead();
        Bytes out(detail::batchBytes(width, count));
        int failed = 0;
#ifdef _OPENMP
        #pragma omp parallel for if(count >= 128) schedule(static) reduction(|:failed)
#endif
        for (size_t i = 0; i < count; ++i) {
            const auto* record = records + i * stride;
            unsigned char empty;
            auto* msg = width ? out.data() + i * width : &empty;
            failed |= crypto_aead_aegis128l_decrypt(msg, nullptr, nullptr, record + nonce_bytes,
                                                     stride - nonce_bytes, nullptr, 0, record, key_.bytes.data());
        }
        if (failed) throw std::invalid_argument("Share authentication failed");
        return out;
    }

    Bytes encrypt(const Bytes& message) const { return encryptRecords(message.data(), message.size(), 1); }
    Bytes decrypt(const Bytes& record) const { return decryptRecords(record.data(), record.size(), 1); }
};

} // namespace secure_shuffler

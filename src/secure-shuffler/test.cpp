#include "shuffler.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

using secure_shuffler::Analyzer;
using secure_shuffler::Bytes;
using secure_shuffler::Client;
using secure_shuffler::Shuffler;

void check(bool passed, const char* message) {
    if (!passed) {
        throw std::runtime_error(message);
    }
}

Bytes binary_message(std::size_t size) {
    Bytes data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<unsigned char>(i % 256);
    }
    return data;
}

void test_encryption() {
    Analyzer analyzer;
    const auto public_key = analyzer.public_key();
    Client alice(public_key);
    Client bob(public_key);

    for (std::size_t size : {0, 1, 16, 255, 256, 257, 4096, 65537}) {
        const Bytes message = binary_message(size);
        const Bytes first = alice.encrypt(message);
        const Bytes second = alice.encrypt(message);
        const Bytes third = bob.encrypt(message);
        check(first.size() == message.size() + crypto_box_SEALBYTES, "Unexpected sealed-box size");
        check(first != second && first != third && second != third,
              "Independent encryptions of the same message produced equal ciphertexts");
        check(analyzer.decrypt(first) == message && analyzer.decrypt(second) == message
                  && analyzer.decrypt(third) == message,
              "Decryption did not recover the input bytes");
    }
}

void expect_rejection(Analyzer& analyzer, const Bytes& invalid, const char* failure) {
    try {
        (void)analyzer.decrypt(invalid);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(failure);
}

void test_rejection() {
    Analyzer analyzer;
    Analyzer different_analyzer;
    Client client(analyzer.public_key());
    const Bytes original = client.encrypt(binary_message(256));
    check(!original.empty(), "Encryption returned an empty envelope");
    expect_rejection(different_analyzer, original, "Decryption accepted the wrong key");
    expect_rejection(analyzer, {}, "Decryption accepted an empty envelope");
    Bytes truncated = original;
    truncated.pop_back();
    expect_rejection(analyzer, truncated, "Decryption accepted a truncated envelope");
    for (std::size_t offset : {std::size_t(0), std::size_t(crypto_box_PUBLICKEYBYTES), original.size() - 1}) {
        Bytes tampered = original;
        tampered[offset] ^= 1;
        expect_rejection(analyzer, tampered, "Decryption accepted a corrupted envelope");
    }
    check(analyzer.decrypt(original) == binary_message(256),
          "Valid decryption failed after rejection of a malformed envelope");
}

void test_common_key() {
    secure_shuffler::detail::initialize_sodium();
    secure_shuffler::SessionKey key, other;
    crypto_aead_xchacha20poly1305_ietf_keygen(key.bytes.data());
    crypto_aead_xchacha20poly1305_ietf_keygen(other.bytes.data());
    Client alice(key), bob(key);
    Analyzer analyzer(key), wrong_session(other);
    for (const auto& message : {Bytes{}, binary_message(42)}) {
        const auto first = alice.encrypt(message);
        const auto second = alice.encrypt(message);
        const auto third = bob.encrypt(message);
        check(first.size() == message.size() + 24 + 16, "Wrong common-key envelope size");
        std::set<Bytes> nonces;
        Shuffler shuffler;
        for (const auto& record : {first, second, third}) {
            nonces.emplace(record.begin(), record.begin() + 24);
            shuffler.submit(record);
        }
        check(nonces.size() == 3, "Repeated common-key nonce");
        for (const auto& record : shuffler.flush())
            check(analyzer.decrypt(record) == message, "Common-key shuffle round trip failed");
        expect_rejection(wrong_session, first, "Accepted a different session key");
        for (std::size_t offset : {std::size_t(0), std::size_t(24), first.size() - 1}) {
            auto damaged = first;
            damaged[offset] ^= 1;
            expect_rejection(analyzer, damaged, "Accepted a modified nonce, ciphertext, or tag");
        }
        expect_rejection(analyzer, Bytes(first.begin(), first.end() - 1), "Accepted a truncated record");
    }
}

// Exhaust all legal draws for three elements. Identity is one valid outcome.
void test_three_element_permutations() {
    const std::vector<Bytes> input = {{0}, {1}, {2}};
    std::set<std::vector<Bytes>> seen;
    for (std::uint32_t first = 0; first < 3; ++first) {
        for (std::uint32_t second = 0; second < 2; ++second) {
            auto order = input;
            unsigned calls = 0;
            secure_shuffler::detail::permute(order, [&](std::size_t bound) {
                check(calls < 2 && bound == 3 - calls, "Unexpected shuffle draw");
                return calls++ == 0 ? first : second;
            });
            check(calls == 2, "Wrong number of shuffle draws");
            check(std::multiset<Bytes>(order.begin(), order.end()) ==
                  std::multiset<Bytes>(input.begin(), input.end()), "Invalid permutation");
            seen.insert(order);
        }
    }
    check(seen.size() == 6, "Distinct draws must produce all six permutations");
}

void test_wide_shuffle_indices() {
    const std::uint64_t high = std::uint64_t{1} << 32;
    unsigned draws = 0;
    const auto index = secure_shuffler::detail::uniform_index64(high + 1, [&] {
        return draws++ == 0 ? std::uint64_t{0} : high;
    });
    check(draws == 2 && index == high, "Incorrect rejection or truncation of a wide shuffle index");
    const auto max_word = std::numeric_limits<std::uint64_t>::max();
    check(secure_shuffler::detail::uniform_index64(high, [=] { return max_word; }) == high - 1,
          "Incorrect shuffle index at the 32-bit boundary");
}

void test_batches() {
    Analyzer analyzer;
    Client alice(analyzer.public_key());
    Client bob(analyzer.public_key());
    Shuffler shuffler;
    check(shuffler.flush().empty(), "A new shuffler contained unexpected messages");

    for (int count : {1, 2, 7, 64, 0, 3}) {
        std::multiset<Bytes> submitted_messages;
        std::multiset<Bytes> submitted_ciphertexts;
        const Bytes repeated_message = {0, 255, 0, 11};
        const Bytes repeated_ciphertext = alice.encrypt(repeated_message);
        for (int i = 0; i < count; ++i) {
            // Include duplicate ciphertexts, independently encrypted duplicates, and empty inputs.
            const Bytes message = i % 3 == 2 ? binary_message(i % 5) : repeated_message;
            const Bytes ciphertext = i % 3 == 0 ? repeated_ciphertext : bob.encrypt(message);
            shuffler.submit(ciphertext, i % 3 == 0 ? "alice" : "bob");
            submitted_messages.insert(message);
            submitted_ciphertexts.insert(ciphertext);
        }

        const auto batch = shuffler.flush();
        check(batch.size() == static_cast<std::size_t>(count), "Batch size changed");
        check(std::multiset<Bytes>(batch.begin(), batch.end()) == submitted_ciphertexts,
              "Shuffling did not preserve each ciphertext and its multiplicity");
        std::multiset<Bytes> recovered;
        for (const Bytes& ciphertext : batch) {
            recovered.insert(analyzer.decrypt(ciphertext));
        }
        check(recovered == submitted_messages, "Shuffling changed the plaintext multiset");
        check(shuffler.flush().empty(), "A flushed batch was returned more than once");
    }
}

}  // namespace

int main() {
    try {
        test_encryption();
        test_rejection();
        test_common_key();
        test_three_element_permutations();
        test_wide_shuffle_indices();
        test_batches();
        std::cout << "Secure shuffler tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Secure shuffler test failed: " << error.what() << '\n';
        return 1;
    }
}

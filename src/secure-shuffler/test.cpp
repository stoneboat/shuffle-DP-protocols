#include "shuffler.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <set>
#include <map>
#include <algorithm>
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

void test_common_key(secure_shuffler::CommonCipher cipher) {
    secure_shuffler::detail::initialize_sodium();
    secure_shuffler::SessionKey key, other;
    crypto_aead_xchacha20poly1305_ietf_keygen(key.bytes.data());
    crypto_aead_xchacha20poly1305_ietf_keygen(other.bytes.data());
    const auto nonce_size = secure_shuffler::nonceBytes(cipher);
    Client alice(key, cipher), bob(key, cipher);
    Analyzer analyzer(key, cipher), wrong_session(other, cipher);
    for (const auto& message : {Bytes{}, binary_message(42)}) {
        const auto first = alice.encrypt(message);
        const auto second = alice.encrypt(message);
        const auto third = bob.encrypt(message);
        check(first.size() == message.size() + alice.overhead(), "Wrong common-key envelope size");
        std::set<Bytes> nonces;
        Shuffler shuffler;
        for (const auto& record : {first, second, third}) {
            nonces.emplace(record.begin(), record.begin() + nonce_size);
            shuffler.submit(record);
        }
        check(nonces.size() == 3, "Repeated common-key nonce");
        for (const auto& record : shuffler.flush())
            check(analyzer.decrypt(record) == message, "Common-key shuffle round trip failed");
        expect_rejection(wrong_session, first, "Accepted a different session key");
        for (std::size_t offset : {std::size_t(0), nonce_size, first.size() - 1}) {
            auto damaged = first;
            damaged[offset] ^= 1;
            expect_rejection(analyzer, damaged, "Accepted a modified nonce, ciphertext, or tag");
        }
        expect_rejection(analyzer, Bytes(first.begin(), first.end() - 1), "Accepted a truncated record");
    }
    constexpr std::size_t count = 2049, width = 42;
    const std::size_t stride = width + alice.overhead();
    const Bytes messages = binary_message(count * width);
    auto boxes = alice.encryptRecords(messages.data(), width, count);
    check(boxes.size() == count * stride, "Incorrect batch framing");
    check(analyzer.decryptRecords(boxes.data(), stride, count) == messages, "Batch round trip failed");
    std::set<Bytes> nonces;
    for (std::size_t i = 0; i < count; ++i) {
        const auto* box = boxes.data() + i * stride;
        nonces.emplace(box, box + nonce_size);
        Bytes opened(width);
        const auto* body = box + nonce_size;
        const auto body_size = stride - nonce_size;
        int rc;
        if (cipher == secure_shuffler::CommonCipher::aegis128l)
            rc = crypto_aead_aegis128l_decrypt(opened.data(), nullptr, nullptr, body, body_size,
                                               nullptr, 0, box, key.bytes.data());
        else if (cipher == secure_shuffler::CommonCipher::xsalsa)
            rc = crypto_secretbox_open_easy(opened.data(), body, body_size, box, key.bytes.data());
        else
            rc = crypto_aead_xchacha20poly1305_ietf_decrypt(opened.data(), nullptr, nullptr, body, body_size,
                                                            nullptr, 0, box, key.bytes.data());
        check(rc == 0 && std::equal(opened.begin(), opened.end(), messages.begin() + i * width),
              "Individual batch record could not be authenticated by libsodium");
    }
    check(nonces.size() == count, "Repeated nonce within batch");
    boxes[(count / 2) * stride] ^= 1;
    try {
        (void)analyzer.decryptRecords(boxes.data(), stride, count);
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("Accepted corrupted record in middle of batch");
}

// Exhaust all legal draws for three elements. Identity is one valid outcome.
void test_three_element_permutations() {
    const std::vector<Bytes> input = {{0}, {1}, {2}};
    std::set<std::vector<Bytes>> seen;
    for (std::uint32_t first = 0; first < 3; ++first) {
        for (std::uint32_t second = 0; second < 2; ++second) {
            auto order = input;
            unsigned calls = 0;
            secure_shuffler::detail::permute(order.data(), order.size(), [&](std::size_t bound) {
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

void test_bucket_distribution() {
    const std::vector<Bytes> input{{0}, {1}, {2}, {3}};
    std::map<std::vector<Bytes>, int> weights;
    // Each bit assignment is equally likely. Weight its conditional permutations by 1/(L! R!).
    const int factorial[] = {1, 1, 2, 6, 24};
    for (unsigned mask = 0; mask < 16; ++mask) {
        auto order = input;
        const auto left = secure_shuffler::detail::splitBuckets(order.data(), order.size(), [mask] { return mask; });
        const auto middle = order.begin() + left;
        std::sort(order.begin(), middle);
        std::sort(middle, order.end());
        do {
            do { weights[order] += 24 / (factorial[left] * factorial[4 - left]); }
            while (std::next_permutation(middle, order.end()));
        } while (std::next_permutation(order.begin(), middle));
    }
    check(weights.size() == 24, "Missing cross-bucket permutation");
    for (const auto& entry : weights) check(entry.second == 16, "Biased bucket permutation");
}

void test_parallel_batch() {
    constexpr std::uint32_t count = 2 * secure_shuffler::detail::min_worker_records;
    Shuffler relay;
    for (std::uint32_t i = 0; i < count; ++i) {
        Bytes box(sizeof(i));
        std::memcpy(box.data(), &i, sizeof(i));
        relay.submit(std::move(box));
    }
    std::vector<bool> seen(count);
    const auto shuffled = relay.flush(3);
    check(shuffled.size() == count, "Parallel shuffle changed count");
    for (const auto& box : shuffled) {
        std::uint32_t id;
        check(box.size() == sizeof(id), "Parallel shuffle changed record size");
        std::memcpy(&id, box.data(), sizeof(id));
        check(id < count && !seen[id], "Parallel shuffle corrupted or repeated a record");
        seen[id] = true;
    }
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
        std::vector<std::vector<Bytes>> readers(4);
        std::multiset<Bytes> submitted_messages;
        std::multiset<Bytes> submitted_ciphertexts;
        const Bytes repeated_message = {0, 255, 0, 11};
        const Bytes repeated_ciphertext = alice.encrypt(repeated_message);
        for (int i = 0; i < count; ++i) {
            // Include duplicate ciphertexts, independently encrypted duplicates, and empty inputs.
            const Bytes message = i % 3 == 2 ? binary_message(i % 5) : repeated_message;
            const Bytes ciphertext = i % 3 == 0 ? repeated_ciphertext : bob.encrypt(message);
            if (i % 3 == 0) shuffler.submit(ciphertext, "alice");
            else readers[i % readers.size()].push_back(ciphertext);
            submitted_messages.insert(message);
            submitted_ciphertexts.insert(ciphertext);
        }

        shuffler.collect(readers);
        for (const auto& reader : readers) check(reader.empty(), "Reader retained records after collection");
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
        test_common_key(secure_shuffler::default_cipher);
        test_common_key(secure_shuffler::CommonCipher::xchacha);
        test_common_key(secure_shuffler::CommonCipher::xsalsa);
        test_three_element_permutations();
        test_wide_shuffle_indices();
        test_bucket_distribution();
        test_parallel_batch();
        test_batches();
        std::cout << "Secure shuffler tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Secure shuffler test failed: " << error.what() << '\n';
        return 1;
    }
}

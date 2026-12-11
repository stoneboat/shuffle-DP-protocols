#pragma once

#include "net_serialize.h"
#include "../secure-shuffler/crypto.h"
#include <iostream>

namespace share_keys {

enum class Mode { common_key, sealed_box };

struct BoxSecretKey {
    secure_shuffler::SecretKey bytes{};
    ~BoxSecretKey() { sodium_memzero(bytes.data(), bytes.size()); }
};

inline Mode parse(const std::string& name) {
    if (name == "common-key") return Mode::common_key;
    if (name == "sealed-box") return Mode::sealed_box;
    throw std::invalid_argument("Expected share encryption common-key or sealed-box");
}

inline const char* name(Mode mode) {
    return mode == Mode::common_key ? "common-key" : "sealed-box";
}

inline Mode readMode(const std::filesystem::path& public_dir) {
    const auto path = public_dir / "share-encryption.txt";
    if (!std::filesystem::exists(path) && std::filesystem::is_regular_file(public_dir / "key.bin"))
        return Mode::sealed_box;  // Saved setups predating the mode field.
    std::ifstream file(path);
    std::string value, extra;
    if (!(file >> value) || file >> extra) throw std::runtime_error("Invalid share encryption metadata");
    return parse(value);
}

inline secure_shuffler::SessionKey readSessionKey(const std::filesystem::path& path) {
    if (path.empty()) throw std::invalid_argument("Common-key mode requires --session-key-file PATH or - for stdin");
    std::ifstream file;
    if (path != "-") {
        file.open(path, std::ios::binary);
        if (!file) throw std::runtime_error("Cannot open session key file");
    }
    std::istream& input = path == "-" ? std::cin : static_cast<std::istream&>(file);
    secure_shuffler::SessionKey key;
    if (!input.read(reinterpret_cast<char*>(key.bytes.data()), key.bytes.size()) ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("Expected exactly 32 bytes of session key");
    return key;
}

inline secure_shuffler::CommonCipher readCipher(const std::filesystem::path& public_dir) {
    const auto path = public_dir / "share-cipher.txt";
    if (!std::filesystem::exists(path)) return secure_shuffler::CommonCipher::xchacha;
    std::ifstream file(path);
    std::string value, extra;
    if (!(file >> value) || file >> extra) throw std::runtime_error("Invalid share cipher metadata");
    return secure_shuffler::parseCipher(value);
}

inline secure_shuffler::PublicKey readPublicKey(const std::filesystem::path& public_dir,
                                                const std::filesystem::path& session_key) {
    if (!session_key.empty()) throw std::invalid_argument("A sealed-box setup cannot use a session key");
    secure_shuffler::PublicKey key;
    SetupFile file(public_dir / "key.bin", std::ios::in);
    file.recv_data(key.data(), key.size());
    return key;
}

inline secure_shuffler::Analyzer loadAnalyzer(Mode mode, const std::filesystem::path& setup,
                                              const std::filesystem::path& session_key) {
    if (mode == Mode::common_key)
        return secure_shuffler::Analyzer(readSessionKey(session_key), readCipher(setup / "public"));
    const auto public_key = readPublicKey(setup / "public", session_key);
    BoxSecretKey secret;
    SetupFile file(setup / "private" / "evaluator-key.bin", std::ios::in);
    file.recv_data(secret.bytes.data(), secret.bytes.size());
    return secure_shuffler::Analyzer(public_key, secret.bytes);
}

} // namespace share_keys

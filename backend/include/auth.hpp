#pragma once

#include "json.hpp"
#include "models.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <cstdint>

namespace auth {
inline constexpr int PBKDF2_ITERATIONS = 600000;
inline constexpr std::size_t SESSION_TOKEN_BYTES = 32;
inline constexpr uint64_t FNV_OFFSET_BASIS = 14695981039346656037ULL;
inline constexpr uint64_t FNV_PRIME = 1099511628211ULL;

inline bool valid_username(std::string_view name, std::size_t field_size) {
    if (name.empty() || name.size() >= field_size) return false;
    for (unsigned char c : name) {
        if (c < 32 || c == 127) return false;
    }
    return name.find_first_not_of(' ') != std::string_view::npos;
}

inline bool derive_password(const std::string& password, uint64_t salt, uint64_t& hash) {
    return PKCS5_PBKDF2_HMAC(
        password.data(), static_cast<int>(password.size()),
        reinterpret_cast<const unsigned char*>(&salt), sizeof(salt),
        PBKDF2_ITERATIONS, EVP_sha256(), sizeof(hash),
        reinterpret_cast<unsigned char*>(&hash)) == 1;
}

inline bool create_password(const std::string& password, uint64_t& salt, uint64_t& hash) {
    return RAND_bytes(reinterpret_cast<unsigned char*>(&salt), sizeof(salt)) == 1 &&
           derive_password(password, salt, hash);
}

inline bool verify_password(const std::string& password, uint64_t salt,
                            uint64_t expected, PasswordScheme scheme) {
    uint64_t actual = 0;
    if (scheme == PasswordScheme::LegacyFnv1a) {
        // Compatibility with accounts created by the original Week 12 source.
        actual = FNV_OFFSET_BASIS ^ salt;
        for (unsigned char c : password) {
            actual ^= c;
            actual *= FNV_PRIME;
        }
    } else if (scheme != PasswordScheme::Pbkdf2Sha256 ||
               !derive_password(password, salt, actual)) {
        return false;
    }
    return CRYPTO_memcmp(&expected, &actual, sizeof(expected)) == 0;
}

inline std::string make_token() {
    unsigned char bytes[SESSION_TOKEN_BYTES];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) return {};

    std::string token;
    token.reserve(2 * sizeof(bytes));
    for (unsigned char byte : bytes) {
        token += json::HEX[byte >> 4];
        token += json::HEX[byte & 15];
    }
    return token;
}
} // namespace auth
#pragma once

#include "json.hpp"
#include "models.hpp"
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <cstdint>
#include <string>
#include <string_view>

namespace auth
{
    inline constexpr int PBKDF2_ITERATIONS = 600000;
    inline constexpr std::size_t SESSION_TOKEN_BYTES = 32;
    inline constexpr std::size_t MIN_PASSWORD_BYTES = 8;
    inline constexpr std::size_t MAX_PASSWORD_BYTES = 128;

    inline bool valid_username(std::string_view name, std::size_t field_size)
    {
        if (name.empty() || name.size() >= field_size)
            return false;
        for (unsigned char c : name)
        {
            if (c < 32 || c == 127)
                return false;
        }
        return name.find_first_not_of(' ') != std::string_view::npos;
    }

    inline bool valid_password(std::string_view password)
    {
        return password.size() >= MIN_PASSWORD_BYTES &&
               password.size() <= MAX_PASSWORD_BYTES;
    }

    inline bool derive_password(const std::string &password,
                                const uint8_t *salt, std::size_t salt_len,
                                uint8_t *hash, std::size_t hash_len)
    {
        return PKCS5_PBKDF2_HMAC(
                   password.data(), static_cast<int>(password.size()),
                   salt, static_cast<int>(salt_len),
                   PBKDF2_ITERATIONS, EVP_sha256(),
                   static_cast<int>(hash_len), hash) == 1;
    }

    inline bool create_password(const std::string &password,
                                uint8_t (&salt)[PASSWORD_SALT_BYTES],
                                uint8_t (&hash)[PASSWORD_HASH_BYTES])
    {
        return RAND_bytes(salt, sizeof(salt)) == 1 &&
               derive_password(password, salt, sizeof(salt), hash, sizeof(hash));
    }

    inline bool verify_password(const std::string &password,
                                const uint8_t (&salt)[PASSWORD_SALT_BYTES],
                                const uint8_t (&expected)[PASSWORD_HASH_BYTES])
    {
        uint8_t actual[PASSWORD_HASH_BYTES];
        if (!derive_password(password, salt, sizeof(salt), actual, sizeof(actual)))
        {
            return false;
        }
        return CRYPTO_memcmp(expected, actual, sizeof(actual)) == 0;
    }

    inline std::string make_token()
    {
        unsigned char bytes[SESSION_TOKEN_BYTES];
        if (RAND_bytes(bytes, sizeof(bytes)) != 1)
            return {};

        std::string token;
        token.reserve(2 * sizeof(bytes));
        for (unsigned char byte : bytes)
        {
            token += json::HEX[byte >> 4];
            token += json::HEX[byte & 15];
        }
        return token;
    }
} // namespace auth
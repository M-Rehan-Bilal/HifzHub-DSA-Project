#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace json
{
    inline constexpr char HEX[] = "0123456789abcdef";

    inline std::string quote(std::string_view text)
    {
        std::string result = "\"";
        for (unsigned char c : text)
        {
            if (c == '"' || c == '\\')
            {
                result += '\\';
                result += static_cast<char>(c);
            }
            else if (c < 32)
            {
                result += "\\u00";
                result += HEX[c >> 4];
                result += HEX[c & 15];
            }
            else
            {
                result += static_cast<char>(c);
            }
        }
        result += '"';
        return result;
    }

    // The account endpoints accept a flat object with two string fields.
    class CredentialsReader
    {
    public:
        explicit CredentialsReader(std::string_view body) : remaining_(body) {}

        bool read(std::string &username, std::string &password)
        {
            if (!take('{'))
                return false;

            bool found_username = false;
            bool found_password = false;
            for (int field = 0; field < 2; ++field)
            {
                if (field && !take(','))
                    return false;
                std::string key;
                if (!read_string(key) || !take(':'))
                    return false;

                if (key == "username" && !found_username)
                {
                    if (!read_string(username))
                        return false;
                    found_username = true;
                }
                else if (key == "password" && !found_password)
                {
                    if (!read_string(password))
                        return false;
                    found_password = true;
                }
                else
                {
                    return false;
                }
            }
            if (!take('}'))
                return false;
            skip_space();
            return remaining_.empty();
        }

    private:
        void skip_space()
        {
            while (!remaining_.empty() &&
                   std::string_view(" \t\r\n").find(remaining_.front()) != std::string_view::npos)
            {
                remaining_.remove_prefix(1);
            }
        }

        bool take(char expected)
        {
            skip_space();
            if (remaining_.empty() || remaining_.front() != expected)
                return false;
            remaining_.remove_prefix(1);
            return true;
        }

        char next()
        {
            const char c = remaining_.front();
            remaining_.remove_prefix(1);
            return c;
        }

        bool read_hex(uint32_t &code)
        {
            if (remaining_.size() < 4)
                return false;
            code = 0;
            for (int digit = 0; digit < 4; ++digit)
            {
                char c = next();
                if ('A' <= c && c <= 'F')
                    c += 'a' - 'A';
                const auto value = std::string_view(HEX).find(c);
                if (value == std::string_view::npos)
                    return false;
                code = code * 16 + static_cast<uint32_t>(value);
            }
            return true;
        }

        bool read_unicode(std::string &result)
        {
            uint32_t code;
            if (!read_hex(code))
                return false;
            if (0xD800 <= code && code <= 0xDBFF)
            {
                uint32_t low;
                if (remaining_.substr(0, 2) != "\\u")
                    return false;
                remaining_.remove_prefix(2);
                if (!read_hex(low) || low < 0xDC00 || low > 0xDFFF)
                    return false;
                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            }
            else if (0xDC00 <= code && code <= 0xDFFF)
            {
                return false;
            }

            if (code < 0x80)
            {
                result += static_cast<char>(code);
                return true;
            }
            const int bytes = code < 0x800 ? 2 : (code < 0x10000 ? 3 : 4);
            const unsigned prefixes[] = {0, 0, 0xC0, 0xE0, 0xF0};
            result += static_cast<char>(prefixes[bytes] | (code >> (6 * (bytes - 1))));
            for (int shift = 6 * (bytes - 2); shift >= 0; shift -= 6)
            {
                result += static_cast<char>(0x80 | ((code >> shift) & 0x3F));
            }
            return true;
        }

        bool read_string(std::string &result)
        {
            if (!take('"'))
                return false;
            while (!remaining_.empty())
            {
                const char c = next();
                if (c == '"')
                    return true;
                if (static_cast<unsigned char>(c) < 32)
                    return false;
                if (c != '\\')
                {
                    result += c;
                    continue;
                }

                if (remaining_.empty())
                    return false;
                const char escape = next();
                if (escape == 'u')
                {
                    if (!read_unicode(result))
                        return false;
                }
                else
                {
                    constexpr std::string_view escapes = "\"\\/bfnrt";
                    constexpr std::string_view decoded = "\"\\/\b\f\n\r\t";
                    const auto index = escapes.find(escape);
                    if (index == std::string_view::npos)
                        return false;
                    result += decoded[index];
                }
            }
            return false;
        }

        std::string_view remaining_;
    };
} // namespace json

#pragma once

#include <cstdint>
#include <string>
#include <vector>

class BloomFilter
{
private:
    std::vector<bool> bits; // bits[k] is true (1) or false (0)

    // First hash of the name (FNV-1a with the standard offset basis).
    static std::uint64_t first_hash(const std::string &name)
    {
        return hash_name(name, 14695981039346656037ULL);
    }

    // Second hash of the name (FNV-1a with a different seed).
    // The "| 1" makes it odd, so the step between positions is never 0.
    static std::uint64_t second_hash(const std::string &name)
    {
        return hash_name(name, 0x9E3779B97F4A7C15ULL) | 1;
    }

    // FNV-1a hash of the name, starting from a chosen offset value.
    static std::uint64_t hash_name(const std::string &name, std::uint64_t offset)
    {
        std::uint64_t hash = offset;
        for (unsigned char c : name)
        {
            hash ^= c;
            hash *= 1099511628211ULL; // FNV prime
        }
        return hash;
    }

    // The i-th bit position for a name: (h1 + i * h2) % BIT_COUNT.
    static std::size_t position(std::uint64_t h1, std::uint64_t h2, std::size_t i)
    {
        return static_cast<std::size_t>((h1 + i * h2) % BIT_COUNT);
    }

public:
    static const std::size_t BIT_COUNT = 4096; // number of bits in the filter
    static const std::size_t HASH_COUNT = 4;   // bit positions used per name

    BloomFilter() : bits(BIT_COUNT, false) {}

    // Marks the name as registered.
    void add(const std::string &name)
    {
        const std::uint64_t h1 = first_hash(name);
        const std::uint64_t h2 = second_hash(name);

        for (std::size_t i = 0; i < HASH_COUNT; ++i)
            bits[position(h1, h2, i)] = true;
    }

    // Returns false only if the name was definitely never added.
    bool maybe_contains(const std::string &name) const
    {
        const std::uint64_t h1 = first_hash(name);
        const std::uint64_t h2 = second_hash(name);

        for (std::size_t i = 0; i < HASH_COUNT; ++i)
        {
            if (!bits[position(h1, h2, i)])
                return false; // one 0 bit is enough to say "no"
        }
        return true; // all bits are 1: "maybe"
    }
};
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <queue>
#include <string>
#include <utility>
#include <vector>

// Huffman coding on bytes, used for the progress snapshots.
//
// Encode: count each byte value, build a tree where common bytes are near
//         the top and rare bytes are deep, then give each byte a bit code
//         taken from its path (left = 0, right = 1).
// Decode: rebuild the same tree from the saved frequency table, then read
//         the bits and walk down the tree until you reach a byte.
//
// Data structures:
//   - a tree, stored as a vector of nodes linked by index
//   - a min-heap (std::priority_queue with std::greater) that always gives
//     the two lightest nodes
class Huffman
{
private:
    // A leaf has a byte value in 'symbol'. An inner node has symbol == -1.
    struct Node
    {
        uint64_t weight; // how many bytes are below this node
        int symbol;
        int left; // index into the nodes vector, -1 if none
        int right;
    };

    // (weight, node index). A min-heap: the smallest weight is on top.
    // If weights are equal, the smaller index comes first, so the tree is
    // the same every time.
    using Entry = std::pair<uint64_t, int>;
    using MinHeap = std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>>;

    // Builds the tree into 'nodes' and returns the root index (-1 if empty).
    // Repeatedly takes the two lightest nodes and joins them under a new parent.
    static int build_tree(const std::array<uint32_t, 256> &freq, std::vector<Node> &nodes)
    {
        MinHeap heap;

        for (int symbol = 0; symbol < 256; symbol++)
        {
            if (freq[symbol] == 0)
                continue;
            nodes.push_back(Node{freq[symbol], symbol, -1, -1});
            heap.push(Entry{freq[symbol], static_cast<int>(nodes.size()) - 1});
        }

        if (heap.empty())
            return -1;

        while (heap.size() > 1)
        {
            Entry a = heap.top();
            heap.pop();
            Entry b = heap.top();
            heap.pop();

            uint64_t weight = a.first + b.first;
            nodes.push_back(Node{weight, -1, a.second, b.second});
            heap.push(Entry{weight, static_cast<int>(nodes.size()) - 1});
        }

        return heap.top().second;
    }

    // Walks the tree: left adds '0', right adds '1'.
    static void make_codes(const std::vector<Node> &nodes, int index,
                           const std::string &code, std::array<std::string, 256> &codes)
    {
        const Node &node = nodes[index];
        if (node.symbol >= 0)
        {
            codes[node.symbol] = code.empty() ? "0" : code; // one-byte case gets "0"
            return;
        }
        make_codes(nodes, node.left, code + '0', codes);
        make_codes(nodes, node.right, code + '1', codes);
    }

public:
    using Bytes = std::vector<uint8_t>;
    using Frequencies = std::array<uint32_t, 256>;

    // What is saved on disk for one snapshot
    struct Encoded
    {
        Frequencies frequencies{}; // how many times each byte value appears
        uint32_t bit_length = 0;   // how many bits in 'bytes' are used
        Bytes bytes;               // the codes, 8 bits per byte, first bit = highest bit
    };

    // Compresses 'input'. Empty input gives an empty result.
    static Encoded encode(const Bytes &input)
    {
        Encoded result;
        for (uint8_t byte : input)
            result.frequencies[byte]++;

        std::vector<Node> nodes;
        int root = build_tree(result.frequencies, nodes);
        if (root < 0)
            return result; // no bytes at all

        std::array<std::string, 256> codes;
        make_codes(nodes, root, "", codes);

        for (uint8_t byte : input)
        {
            for (char bit : codes[byte])
            {
                // Start a new byte every 8 bits
                if (result.bit_length % 8 == 0)
                    result.bytes.push_back(0);

                if (bit == '1')
                    result.bytes.back() |= static_cast<uint8_t>(0x80 >> (result.bit_length % 8));

                result.bit_length++;
            }
        }
        return result;
    }

    // Decompresses 'encoded' into 'output'. Returns false if the data is
    // damaged or does not match 'expected_size'.
    static bool decode(const Encoded &encoded, std::size_t expected_size, Bytes &output)
    {
        output.clear();

        // The frequency table must add up to the expected size
        uint64_t total = 0;
        for (uint32_t count : encoded.frequencies)
            total += count;
        if (total != expected_size)
            return false;

        // The packed bytes must hold exactly bit_length bits
        if (encoded.bytes.size() != (static_cast<uint64_t>(encoded.bit_length) + 7) / 8)
            return false;

        if (total == 0)
            return encoded.bit_length == 0;

        // Unused bits at the end of the last byte must be zero
        if (encoded.bit_length % 8 != 0)
        {
            uint8_t unused_mask = static_cast<uint8_t>(0xFF >> (encoded.bit_length % 8));
            if (encoded.bytes.back() & unused_mask)
                return false;
        }

        std::vector<Node> nodes;
        int root = build_tree(encoded.frequencies, nodes);

        Bytes decoded;
        decoded.reserve(expected_size);
        Frequencies seen{};

        int node = root;
        for (uint32_t i = 0; i < encoded.bit_length; i++)
        {
            int bit = (encoded.bytes[i / 8] >> (7 - i % 8)) & 1;

            if (nodes[root].symbol >= 0)
            {
                // Only one byte value exists. Its code is "0".
                if (bit != 0)
                    return false;
                node = root;
            }
            else
            {
                node = (bit == 1) ? nodes[node].right : nodes[node].left;
            }

            // Reached a byte: output it and start again from the root
            if (nodes[node].symbol >= 0)
            {
                uint8_t value = static_cast<uint8_t>(nodes[node].symbol);
                if (++seen[value] > encoded.frequencies[value])
                    return false; // more copies than the table says
                decoded.push_back(value);
                node = root;
            }
        }

        // The last code must be complete, and the length must match
        if (node != root || decoded.size() != expected_size)
            return false;

        output = std::move(decoded);
        return true;
    }
};
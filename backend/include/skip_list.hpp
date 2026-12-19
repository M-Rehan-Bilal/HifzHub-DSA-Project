#pragma once

#include <cstddef>
#include <random>
#include <vector>

// A skip list sorted by Key. Each node holds one Key and one Value.
// Key needs operator<. Equal keys keep their insertion order.
template <typename Key, typename Value>
class SkipList
{

private:
    static constexpr int MAX_LEVEL = 32;

    struct Node
    {
        Key key;
        Value value;
        std::vector<Node *> next; // next[lvl] = the following node on level lvl
    };

    Node *head;          // sentinel node, its next[] holds the first node on each level
    std::size_t count = 0; // number of real nodes (the head is not counted)
    int level = 1;       // highest level in use

    // Height 1 with probability 1/2, 2 with 1/4, and so on.
    static int random_height()
    {
        static std::mt19937 rng{std::random_device{}()};
        static std::bernoulli_distribution coin(0.5);

        int height = 1;
        while (height < MAX_LEVEL && coin(rng))
            ++height;
        return height;
    }

public:
    // The head is a real node with no meaningful key. It only holds the
    // first pointer for every level, so the loops never need special cases.
    SkipList() : head(new Node{Key{}, Value{}, std::vector<Node *>(MAX_LEVEL, nullptr)}) {}

    ~SkipList()
    {
        // Level 0 links every node, head included, so walking it frees them all.
        Node *node = head;
        while (node != nullptr)
        {
            Node *next = node->next[0];
            delete node;
            node = next;
        }
    }

    // Two lists sharing nodes would free them twice, so copying is not allowed.
    SkipList(const SkipList &) = delete;
    SkipList &operator=(const SkipList &) = delete;

    std::size_t size() const { return count; }
    bool empty() const { return count == 0; }

    // Expected O(log n).
    void insert(const Key &key, const Value &value)
    {
        // before[lvl] = last node on level lvl whose key is <= the new key.
        // Levels above the current top start at the head.
        std::vector<Node *> before(MAX_LEVEL, head);
        Node *current = head;

        for (int lvl = level - 1; lvl >= 0; --lvl)
        {
            while (current->next[lvl] != nullptr && !(key < current->next[lvl]->key))
                current = current->next[lvl];
            before[lvl] = current;
        }

        const int height = random_height();
        if (height > level)
            level = height;

        Node *node = new Node{key, value, std::vector<Node *>(height, nullptr)};

        // Splice the new node in on each of its levels.
        for (int lvl = 0; lvl < height; ++lvl)
        {
            node->next[lvl] = before[lvl]->next[lvl];
            before[lvl]->next[lvl] = node;
        }

        ++count;
    }

    // Every value with from <= key <= to, in key order. Expected O(log n + k).
    std::vector<Value> range(const Key &from, const Key &to) const
    {
        Node *current = head;
        for (int lvl = level - 1; lvl >= 0; --lvl)
        {
            // Skip ahead while the next key is still below `from`.
            while (current->next[lvl] != nullptr && current->next[lvl]->key < from)
                current = current->next[lvl];
        }

        std::vector<Value> result;
        for (Node *node = current->next[0]; node != nullptr && !(to < node->key);
             node = node->next[0])
        {
            result.push_back(node->value);
        }
        return result;
    }
};
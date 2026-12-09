#pragma once
#include <cstdint>
#include <string>
#include <vector>

class StringHashTable {
private:
    struct Node {
        std::string key;
        uint32_t value;
        Node* next;
    };

    std::vector<Node*> buckets_;
    size_t count_;

    size_t hash_key(const std::string& key, size_t cap) const {
        // Simple FNV-1a 64-bit hash
        uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : key) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h % cap;
    }

    void rehash() {
        size_t new_cap = buckets_.size() * 2;
        std::vector<Node*> new_buckets(new_cap, nullptr);

        for (Node* head : buckets_) {
            while (head != nullptr) {
                Node* next = head->next;
                size_t idx = hash_key(head->key, new_cap);
                head->next = new_buckets[idx];
                new_buckets[idx] = head;
                head = next;
            }
        }
        buckets_ = std::move(new_buckets);
    }

public:
    explicit StringHashTable(size_t initial_cap = 32)
        : buckets_(initial_cap, nullptr), count_(0) {}

    ~StringHashTable() {
        for (Node* head : buckets_) {
            while (head != nullptr) {
                Node* next = head->next;
                delete head;
                head = next;
            }
        }
    }

    void insert(const std::string& key, uint32_t value) {
        if ((double)(count_ + 1) / buckets_.size() > 0.75) {
            rehash();
        }
        size_t idx = hash_key(key, buckets_.size());
        for (Node* curr = buckets_[idx]; curr != nullptr; curr = curr->next) {
            if (curr->key == key) {
                curr->value = value;
                return;
            }
        }
        buckets_[idx] = new Node{key, value, buckets_[idx]};
        count_++;
    }

    bool find(const std::string& key, uint32_t& out_value) const {
        size_t idx = hash_key(key, buckets_.size());
        for (Node* curr = buckets_[idx]; curr != nullptr; curr = curr->next) {
            if (curr->key == key) {
                out_value = curr->value;
                return true;
            }
        }
        return false;
    }
};
#pragma once
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

enum RequestType {
    REQ_SIGNUP = 1,
    REQ_MEMORIZE = 2
};

struct MutationRequest {
    RequestType type;
    uint32_t student_id;
    uint16_t ayah_id;
    std::string username;
    uint64_t password_hash;
    uint64_t password_salt;
    std::string token;

    // Synchronization for synchronous HTTP response
    bool done = false;
    int http_status = 200;
    std::string response_json;
    std::mutex mtx;
    std::condition_variable cv;
};

class CircularRequestQueue {
private:
    std::vector<MutationRequest*> ring_;
    size_t head_ = 0;
    size_t tail_ = 0;
    size_t size_ = 0;
    size_t capacity_;
    bool stopped_ = false;

    std::mutex queue_mtx_;
    std::condition_variable not_empty_;
    std::condition_variable not_full_;

public:
    explicit CircularRequestQueue(size_t capacity = 256)
        : ring_(capacity, nullptr), capacity_(capacity) {}

    bool push(MutationRequest* req) {
        std::unique_lock<std::mutex> lock(queue_mtx_);
        not_full_.wait(lock, [&] { return size_ < capacity_ || stopped_; });
        if (stopped_) return false;

        ring_[tail_] = req;
        tail_ = (tail_ + 1) % capacity_;
        size_++;
        not_empty_.notify_one();
        return true;
    }

    MutationRequest* pop() {
        std::unique_lock<std::mutex> lock(queue_mtx_);
        not_empty_.wait(lock, [&] { return size_ > 0 || stopped_; });
        if (size_ == 0 && stopped_) return nullptr;

        MutationRequest* req = ring_[head_];
        ring_[head_] = nullptr;
        head_ = (head_ + 1) % capacity_;
        size_--;
        not_full_.notify_one();
        return req;
    }

    void stop() {
        std::lock_guard<std::mutex> lock(queue_mtx_);
        stopped_ = true;
        not_empty_.notify_all();
        not_full_.notify_all();
    }
};
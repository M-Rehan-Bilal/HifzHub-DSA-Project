#pragma once

#include "models.hpp"
#include "circular_queue.hpp"
#include "httplib.h"

#include <condition_variable>
#include <mutex>
#include <string>

enum class MutationType
{
    Signup,
    Memorize,
    Logout,
    Answer,
    Undo,
    UpdateConfig,
    ResetSurah,
    SaveSnapshot,
    RestoreSnapshot
};

struct MutationRequest
{
    explicit MutationRequest(MutationType type) : type(type) {}

    MutationType type;
    std::string username;
    uint8_t password_hash[PASSWORD_HASH_BYTES]{};
    uint8_t password_salt[PASSWORD_SALT_BYTES]{};
    std::string token;
    uint16_t ayah_id = 0;
    uint32_t snapshot_id = 0;
    uint16_t surah = 0; // ResetSurah or Undo scope (0 = global)
    uint64_t undo_version = 0;
    bool undo_target_valid = false;
    std::string answer;  // typed word, for Answer
    std::string quiz_id; // identifies the exact revision challenge
    SystemConfig config; // new settings, for UpdateConfig

    httplib::StatusCode status = httplib::StatusCode::InternalServerError_500;
    std::string response;
    bool done = false;
    std::mutex mutex;
    std::condition_variable completed;
};

class RequestQueue
{
public:
    bool push(MutationRequest &request)
    {
        std::lock_guard<std::mutex> lock(mutex_);

        if (stopped_ || !requests_.enqueue(&request))
            return false;

        ready_.notify_one();
        return true;
    }

    MutationRequest *pop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this]
                    { return stopped_ || !requests_.isEmpty(); });

        if (requests_.isEmpty())
            return nullptr;

        MutationRequest *request = requests_.peek();
        requests_.dequeue();
        return request;
    }

    void stop()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        ready_.notify_all();
    }

private:
    static constexpr int capacity_ = 256;
    CircularQueue<MutationRequest *> requests_{capacity_};
    std::mutex mutex_;
    std::condition_variable ready_;
    bool stopped_ = false;
};
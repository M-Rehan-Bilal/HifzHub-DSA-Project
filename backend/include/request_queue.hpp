#pragma once

#include "models.hpp"
#include "httplib.h"

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>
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
    uint16_t surah = 0;  // Surah number, for ResetSurah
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
        std::unique_lock<std::mutex> lock(mutex_);
        space_.wait(lock, [this]
                    { return stopped_ || requests_.size() < capacity_; });
        if (stopped_)
            return false;

        requests_.push(&request);
        ready_.notify_one();
        return true;
    }

    MutationRequest *pop()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        ready_.wait(lock, [this]
                    { return stopped_ || !requests_.empty(); });
        if (requests_.empty())
            return nullptr;

        MutationRequest *request = requests_.front();
        requests_.pop();
        space_.notify_one();
        return request;
    }

    void stop()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        ready_.notify_all();
        space_.notify_all();
    }

private:
    static constexpr std::size_t capacity_ = 256;
    std::queue<MutationRequest *> requests_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::condition_variable space_;
    bool stopped_ = false;
};
#pragma once

#include "request_queue.hpp"
#include "storage.hpp"
#include <shared_mutex>
#include <unordered_map>

struct ServerState {
    explicit ServerState(const std::filesystem::path& data_dir) : storage(data_dir) {
        usernames.max_load_factor(0.75f);
        sessions.max_load_factor(0.75f);
        usernames.reserve(MAX_USERS);
        users.reserve(MAX_USERS);
    }

    SystemConfig config;
    std::vector<AyahRecord> ayahs;
    std::vector<UserDiskRecord> users; // Matrix lookup: users[student_id].progress[ayah_id].
    std::unordered_map<std::string, uint32_t> usernames;
    std::unordered_map<std::string, uint32_t> sessions;
    std::shared_mutex mutex; // Protects both maps and the users vector.
    RequestQueue queue;
    BinaryStorage storage;
    bool storage_failed = false; // Checked by the worker before accepting another disk write.
};

void run_worker(ServerState& state);

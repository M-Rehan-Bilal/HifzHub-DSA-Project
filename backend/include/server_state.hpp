#pragma once

#include "request_queue.hpp"
#include "revision.hpp"
#include "storage.hpp"

#include <shared_mutex>
#include <unordered_map>
#include <vector>

struct ServerState {
    explicit ServerState(const std::filesystem::path& data_dir) : storage(data_dir) {
        usernames.max_load_factor(0.75f);
        sessions.max_load_factor(0.75f);
        usernames.reserve(MAX_USERS);
        users.reserve(MAX_USERS);
        runtime.reserve(MAX_USERS);
    }

    SystemConfig config;
    std::vector<AyahRecord> ayahs;
    std::vector<UserDiskRecord> users;   // Matrix lookup: users[student_id].progress[ayah_id].
    std::vector<StudentRuntime> runtime; // Parallel to users: revision heap, undo stack, open quiz.
    std::unordered_map<std::string, uint32_t> usernames;
    std::unordered_map<std::string, uint32_t> sessions;
    std::shared_mutex mutex; // Protects maps, vectors and in-memory runtime state.
    RequestQueue queue;
    BinaryStorage storage;
    bool storage_failed = false; // Checked by the worker before accepting another disk write.
};

void run_worker(ServerState& state);
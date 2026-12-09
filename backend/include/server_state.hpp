#pragma once
#include "hash_table.hpp"
#include "models.hpp"
#include "request_queue.hpp"
#include "storage.hpp"
#include <vector>

struct ServerState {
    SystemConfig config{};
    std::vector<AyahRecord> ayahs;
    std::vector<UserDiskRecord> users;
    AyahProgress progress[MAX_USERS][JUZ_AMMA_COUNT]{};

    StringHashTable user_table;    // username -> student_id
    StringHashTable session_table; // token -> student_id
    CircularRequestQueue queue;
    BinaryStorage storage;

    explicit ServerState(const std::string& data_dir)
        : user_table(64), session_table(128), queue(256), storage(data_dir) {}
};

void run_worker(ServerState& state);
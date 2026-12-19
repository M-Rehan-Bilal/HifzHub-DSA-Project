#pragma once

#include "bloom_filter.hpp"
#include "models.hpp"
#include "request_queue.hpp"
#include "revision.hpp"
#include "skip_list.hpp"
#include "storage.hpp"
#include "surah_search.hpp"
#include "syllabus.hpp"

#include <cstdint>
#include <filesystem>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

// One leaderboard row. The best student sorts first:
// more points first, and the username breaks ties alphabetically.
struct RankKey
{
    uint32_t points;
    std::string username;
};

struct RankBetter
{
    bool operator()(const RankKey &a, const RankKey &b) const
    {
        if (a.points != b.points)
            return a.points > b.points;
        return a.username < b.username;
    }
};

// std::set is a balanced binary search tree. Insert, erase and find are O(log n).
// The top K rows are the first K items, so reading them is O(K).
using Leaderboard = std::set<RankKey, RankBetter>;

struct ServerState
{
    explicit ServerState(const std::filesystem::path &data_dir) : storage(data_dir)
    {
        usernames.max_load_factor(0.75f);
        sessions.max_load_factor(0.75f);
        usernames.reserve(MAX_USERS);
        users.reserve(MAX_USERS);
        runtime.reserve(MAX_USERS);
    }

    SystemConfig config;
    std::vector<AyahRecord> ayahs;
    std::vector<UserDiskRecord> users; // users[student_id].progress[ayah_id]
    Syllabus syllabus;
    SurahSearch surah_search;
    std::vector<StudentRuntime> runtime; // Parallel to users: revision heap, undo stack, open quiz, recent events.

    std::unordered_map<std::string, uint32_t> usernames; // Username -> student id (exact answer).
    BloomFilter username_filter;                         // Fast "not taken" check in front of usernames.

    std::unordered_map<std::string, uint32_t> sessions;

    Leaderboard leaderboard;                   // Ranking by points, kept in step with users.
    SkipList<uint64_t, HistoryRecord> history; // Every event, sorted by timestamp.

    std::shared_mutex mutex; // Protects maps, vectors, filter, history and in-memory runtime state.
    RequestQueue queue;
    BinaryStorage storage;
    bool storage_failed = false; // Checked by the worker before accepting another disk write.
};

// Is this username taken?
// Step 1: ask the Bloom filter. "No" means it is definitely free, so stop here.
// Step 2: only a "maybe" searches the hash table, to confirm the answer.
inline bool is_username_taken(const ServerState &state, const std::string &name)
{
    if (!state.username_filter.maybe_contains(name))
        return false;
    return state.usernames.count(name) > 0;
}

void run_worker(ServerState &state);
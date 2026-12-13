#include "server_state.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <iostream>

namespace {
using httplib::StatusCode;

constexpr uint64_t SECONDS_PER_MINUTE = 60;
constexpr int64_t MINUTES_PER_DAY = 1440;
constexpr int64_t MIN_REVISION_DELAY_MINUTES = 60;

void error(MutationRequest& request, StatusCode status, const char* message) {
    request.status = status;
    request.response = std::string("{\"error\":\"") + message + "\"}";
}

void storage_error(ServerState& state, MutationRequest& request) {
    state.storage_failed = true;
    error(request, StatusCode::InternalServerError_500, "Could not finish saving. Restart the server to recover storage.");
}

void signup(ServerState& state, MutationRequest& request) {
    if (state.config.allow_registrations == ConfigFlag::Disabled) {
        return error(request, StatusCode::Forbidden_403, "Registrations are currently closed.");
    }
    if (state.usernames.count(request.username)) {
        return error(request, StatusCode::Conflict_409, "Username is already taken.");
    }
    if (state.users.size() >= MAX_USERS) {
        return error(request, StatusCode::InsufficientStorage_507, "Maximum student capacity reached.");
    }

    const auto id = static_cast<uint32_t>(state.users.size());
    UserDiskRecord user{};
    user.header.student_id = id;
    std::memcpy(user.header.username, request.username.data(), request.username.size());
    std::memcpy(user.header.password_hash, request.password_hash, sizeof(user.header.password_hash));
    std::memcpy(user.header.password_salt, request.password_salt, sizeof(user.header.password_salt));
    user.header.submissions_left = static_cast<uint16_t>(state.config.max_submissions_per_window);
    user.header.is_admin = state.users.empty() ? UserRole::Admin : UserRole::Student;
    user.header.window_start = static_cast<uint64_t>(std::time(nullptr));

    if (state.sessions.count(request.token)) {
        return error(request, StatusCode::ServiceUnavailable_503, "Please try signing up again.");
    }
    if (!state.storage.append_user(user)) {
        return storage_error(state, request);
    }

    state.users.push_back(user);
    state.usernames.emplace(request.username, id);
    state.sessions.emplace(request.token, id);
    request.status = StatusCode::Created_201;
    request.response = "{\"student_id\":" + std::to_string(id) +
                       ",\"token\":\"" + request.token + "\"}";
}

void memorize(ServerState& state, MutationRequest& request) {
    const auto session = state.sessions.find(request.token);
    if (session == state.sessions.end()) {
        return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");
    }

    const auto id = session->second;
    auto& user = state.users[id];
    const uint16_t ayah_id = request.ayah_id;
    auto progress = user.progress[ayah_id];
    if (progress.status == STATUS_MEMORIZED) {
        return error(request, StatusCode::BadRequest_400, "Ayah is already memorized.");
    }

    UserHeader header = user.header;
    if (progress.status == STATUS_NOT_MEMORIZED) {
        const uint64_t points = uint64_t(header.points) + state.config.points_per_new_ayah;
        header.points = static_cast<uint32_t>(std::min<uint64_t>(points, UINT32_MAX));
    }

    const auto now_seconds = static_cast<uint64_t>(std::time(nullptr));
    const uint32_t interval_days = state.config.revision_intervals_days[0];
    const int64_t base_minutes = int64_t(interval_days) * MINUTES_PER_DAY;
    const int64_t penalty = int64_t(progress.fail_count) * state.config.weak_ayah_priority_boost;
    const auto delay = static_cast<uint64_t>(
        std::max(MIN_REVISION_DELAY_MINUTES, base_minutes - penalty));

    progress.status = STATUS_MEMORIZED;
    progress.streak = 0;
    progress.due_minutes = static_cast<uint32_t>(
        std::min<uint64_t>(now_seconds / SECONDS_PER_MINUTE + delay, UINT32_MAX));
    const HistoryRecord event{now_seconds, id, ayah_id, EVENT_MEMORIZE,
                              HistoryResult::Success, interval_days, 0};

    if (!state.storage.save_memorization(header, progress, event)) {
        return storage_error(state, request);
    }

    user.header = header;
    user.progress[ayah_id] = progress;
    request.status = StatusCode::OK_200;
    request.response = "{\"status\":\"Memorized\",\"due_minutes\":" +
                       std::to_string(progress.due_minutes) +
                       ",\"points\":" + std::to_string(header.points) + "}";
}

void handle_mutation(ServerState& state, MutationRequest& request) {
    std::unique_lock<std::shared_mutex> lock(state.mutex);

    if (request.type == MutationType::Logout) {
        state.sessions.erase(request.token);
        request.status = StatusCode::OK_200;
        request.response = "{}";
    } else if (state.storage_failed) {
        error(request, StatusCode::ServiceUnavailable_503, "Restart the server to recover storage.");
    } else if (state.config.system_lock_mode == ConfigFlag::Enabled) {
        error(request, StatusCode::Locked_423, "System is in read-only maintenance mode.");
    } else if (request.type == MutationType::Signup) {
        signup(state, request);
    } else {
        memorize(state, request);
    }
}
} // namespace

void run_worker(ServerState& state) {
    while (auto* request = state.queue.pop()) {
        std::lock_guard<std::mutex> lock(request->mutex);
        try {
            handle_mutation(state, *request);
        } catch (const std::exception& failure) {
            std::cerr << "Mutation failed: " << failure.what() << '\n';
            storage_error(state, *request);
        }
        request->done = true;
        request->completed.notify_one();
    }
}
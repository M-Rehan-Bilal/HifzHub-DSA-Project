#include "server_state.hpp"
#include "json.hpp"
#include "revision.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <optional>

namespace
{
    using httplib::StatusCode;

    void error(MutationRequest &request, StatusCode status, const std::string &message)
    {
        request.status = status;
        request.response = "{\"error\":" + json::quote(message) + "}";
    }

    void ok(MutationRequest &request, const std::string &body)
    {
        request.status = StatusCode::OK_200;
        request.response = body;
    }

    void storage_error(ServerState &state, MutationRequest &request)
    {
        state.storage_failed = true;
        error(request, StatusCode::InternalServerError_500,
              "Could not finish saving. Restart the server to recover storage.");
    }

    // The student who owns this token, if signed in.
    std::optional<uint32_t> session_student(const ServerState &state, const std::string &token)
    {
        const auto it = state.sessions.find(token);
        if (it == state.sessions.end())
            return std::nullopt;
        return it->second;
    }

    // Adds points, capped at the maximum a uint32 can hold.
    uint32_t add_points(uint32_t points, uint32_t amount)
    {
        return static_cast<uint32_t>(std::min<uint64_t>(uint64_t(points) + amount, UINT32_MAX));
    }

    // Moves one student's leaderboard row from old_points to new_points.
    void update_rank(ServerState &state, const std::string &username,
                     uint32_t old_points, uint32_t new_points)
    {
        state.leaderboard.remove(RankKey{old_points, username});
        state.leaderboard.insert(RankKey{new_points, username});
    }

    // Keeps the newest RECENT_EVENT_LIMIT events for one student.
    void remember_event(StudentRuntime &runtime, const HistoryRecord &event)
    {
        runtime.recent.push_front(event);
        if (runtime.recent.size() > RECENT_EVENT_LIMIT)
            runtime.recent.pop_back();
    }

    // Writes one ayah change and its history event to disk, then updates memory.
    bool commit_progress(ServerState &state, uint32_t id, uint16_t ayah_id,
                         const UserHeader &header, const AyahProgress &progress,
                         const HistoryRecord &event)
    {
        if (!state.storage.save_progress(header, progress, event))
            return false;

        state.history.insert(event.timestamp, event); // NEW: index the event

        auto &user = state.users[id];
        update_rank(state, std::string(user.header.username),
                    user.header.points, header.points);

        user.header = header;
        user.progress[ayah_id] = progress;
        remember_event(state.runtime[id], event);
        return true;
    }

    void signup(ServerState &state, MutationRequest &request)
    {
        if (state.config.allow_registrations == ConfigFlag::Disabled)
        {
            return error(request, StatusCode::Forbidden_403, "Registrations are currently closed.");
        }
        if (is_username_taken(state, request.username))
        {
            return error(request, StatusCode::Conflict_409, "Username is already taken.");
        }
        if (state.users.size() >= MAX_USERS)
        {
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
        user.header.window_start = now_seconds();

        if (state.sessions.count(request.token))
        {
            return error(request, StatusCode::ServiceUnavailable_503, "Please try signing up again.");
        }
        if (!state.storage.append_user(user))
        {
            return storage_error(state, request);
        }

        state.users.push_back(user);
        state.runtime.emplace_back();
        state.usernames.emplace(request.username, id);
        state.username_filter.add(request.username);
        state.leaderboard.insert(RankKey{0, request.username});
        state.sessions.emplace(request.token, id);
        request.status = StatusCode::Created_201;
        request.response = "{\"student_id\":" + std::to_string(id) +
                           ",\"token\":\"" + request.token + "\"}";
    }

    void memorize(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");

        auto &user = state.users[*id];
        auto &runtime = state.runtime[*id];
        const uint16_t ayah_id = request.ayah_id;
        const AyahProgress before = user.progress[ayah_id];
        if (before.status == STATUS_MEMORIZED)
        {
            return error(request, StatusCode::BadRequest_400, "Ayah is already memorized.");
        }

        const uint64_t now = now_seconds();
        const uint32_t interval_days = state.config.revision_intervals_days[0];

        UserHeader header = user.header;
        if (before.status == STATUS_NOT_MEMORIZED)
        {
            header.points = add_points(header.points, state.config.points_per_new_ayah);
        }
        // The points this click earns. Undo takes back exactly these.
        const uint32_t awarded = header.points - user.header.points;

        AyahProgress after = before;
        after.status = STATUS_MEMORIZED;
        after.streak = 0;
        after.due_minutes = schedule_due(now, interval_days, before.fail_count,
                                         state.config.weak_ayah_priority_boost);

        const HistoryRecord event{now, *id, ayah_id, EVENT_MEMORIZE,
                                  HistoryResult::Success, interval_days, 0};

        if (!commit_progress(state, *id, ayah_id, header, after, event))
        {
            return storage_error(state, request);
        }

        runtime.revisions.push(RevisionEntry{after.due_minutes, ayah_id});
        runtime.undo.push(UndoEntry{ayah_id, before, after, awarded});

        ok(request, "{\"status\":\"Memorized\",\"due_minutes\":" +
                        std::to_string(after.due_minutes) +
                        ",\"points\":" + std::to_string(header.points) + "}");
    }

    void answer(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");

        auto &user = state.users[*id];
        auto &runtime = state.runtime[*id];
        const uint16_t ayah_id = request.ayah_id;

        if (runtime.quiz_ayah != static_cast<int>(ayah_id))
        {
            return error(request, StatusCode::Conflict_409, "Load the next revision before answering.");
        }
        const AyahProgress before = user.progress[ayah_id];
        if (before.status != STATUS_MEMORIZED)
        {
            return error(request, StatusCode::Conflict_409, "This ayah is no longer due for revision.");
        }

        const uint64_t now = now_seconds();
        UserHeader header = user.header;

        // Quiz allowance: a new window restores it.
        if (now >= header.window_start + state.config.window_duration_seconds)
        {
            header.window_start = now;
            header.submissions_left = static_cast<uint16_t>(state.config.max_submissions_per_window);
        }
        if (header.submissions_left == 0)
        {
            return error(request, StatusCode::TooManyRequests_429,
                         "No quiz answers left in this window.");
        }
        --header.submissions_left;

        // Check against the normalized copy stored in ayahs.bin.
        const auto words = split_words(state.ayahs[ayah_id].normalized_text);
        const std::size_t blank = static_cast<std::size_t>(runtime.quiz_blank);
        const bool correct = runtime.quiz_blank >= 0 && blank < words.size() &&
                             normalize_answer(request.answer) == words[blank];

        runtime.quiz_ayah = -1; // one attempt per quiz
        runtime.quiz_blank = -1;

        AyahProgress after = before;
        HistoryRecord event{now, *id, ayah_id, EVENT_QUIZ_FAIL, HistoryResult::Failure, 0, 0};
        std::string message;

        if (correct)
        {
            if (after.streak < UINT8_MAX)
                ++after.streak;
            after.last_result = RevisionResult::Pass;
            header.points = add_points(header.points, state.config.points_per_revision);

            const uint32_t interval_days = interval_days_for_streak(state.config, after.streak);
            after.due_minutes = schedule_due(now, interval_days, after.fail_count,
                                             state.config.weak_ayah_priority_boost);

            event = HistoryRecord{now, *id, ayah_id, EVENT_QUIZ_PASS,
                                  HistoryResult::Success, interval_days, 0};
            message = "Correct. Next revision in " + std::to_string(interval_days) + " days.";
        }
        else
        {
            // Wrong answer: back to the memorization stage, with the failure counted.
            after.status = STATUS_FORGOTTEN;
            after.streak = 0;
            after.last_result = RevisionResult::Fail;
            if (after.fail_count < UINT8_MAX)
                ++after.fail_count;
            after.due_minutes = 0;
            message = "Incorrect. This ayah is now Forgotten. Memorize it again.";
        }

        if (!commit_progress(state, *id, ayah_id, header, after, event))
        {
            return storage_error(state, request);
        }

        if (correct)
        {
            runtime.revisions.push(RevisionEntry{after.due_minutes, ayah_id});
        }

        ok(request, "{\"correct\":" + std::string(correct ? "true" : "false") +
                        ",\"status\":" + json::quote(correct ? "Memorized" : "Forgotten") +
                        ",\"message\":" + json::quote(message) +
                        ",\"points\":" + std::to_string(header.points) +
                        ",\"submissions_left\":" + std::to_string(header.submissions_left) + "}");
    }

    void undo(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");

        auto &user = state.users[*id];
        auto &runtime = state.runtime[*id];
        if (runtime.undo.empty())
        {
            return error(request, StatusCode::Conflict_409, "Nothing to undo.");
        }

        const UndoEntry entry = runtime.undo.top();
        runtime.undo.pop(); // Removed even if refused, so a stale entry cannot block the stack.

        // Only undo if the ayah is still in the state the memorize click left it in.
        const AyahProgress &current = user.progress[entry.ayah_id];
        if (current.status != entry.after.status ||
            current.due_minutes != entry.after.due_minutes)
        {
            return error(request, StatusCode::Conflict_409, "That change can no longer be undone.");
        }

        // Take back only the points this click gave. Points from later quiz answers stay.
        UserHeader header = user.header;
        header.points = header.points > entry.points_awarded
                            ? header.points - entry.points_awarded
                            : 0;

        const HistoryRecord event{now_seconds(), *id, entry.ayah_id, EVENT_UNDO,
                                  HistoryResult::Success, 0, 0};

        if (!commit_progress(state, *id, entry.ayah_id, header, entry.before, event))
        {
            return storage_error(state, request);
        }

        ok(request, "{\"ayah_id\":" + std::to_string(entry.ayah_id) +
                        ",\"points\":" + std::to_string(header.points) + "}");
    }

    void update_config(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");
        if (state.users[*id].header.is_admin != UserRole::Admin)
        {
            return error(request, StatusCode::Forbidden_403, "Only admins can change settings.");
        }

        if (!state.storage.save_config(request.config))
        {
            return storage_error(state, request);
        }
        state.config = request.config;
        ok(request, "{}");
    }

    // Sets every ayah of one Surah back to Not Memorized.
    void reset_surah(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");

        SyllabusNode *surah = state.syllabus.surah(request.surah);
        if (!surah)
            return error(request, StatusCode::NotFound_404, "Surah not found.");

        // Collect the ayat that are not already Not Memorized (DFS post-order).
        std::vector<uint16_t> ayah_ids;
        Syllabus::postorder(surah, [&](const SyllabusNode *node)
                            {
            if (node->kind == SyllabusNode::AYAH &&
                state.users[*id].progress[node->ayah_id].status != STATUS_NOT_MEMORIZED)
            {
                ayah_ids.push_back(node->ayah_id);
            } });

        const uint64_t now = now_seconds();
        for (uint16_t ayah_id : ayah_ids)
        {
            const UserHeader header = state.users[*id].header;
            const AyahProgress cleared{}; // all zero: Not Memorized
            const HistoryRecord event{now, *id, ayah_id, EVENT_RESET,
                                      HistoryResult::Success, 0, 0};

            if (!commit_progress(state, *id, ayah_id, header, cleared, event))
                return storage_error(state, request);
        }

        ok(request, "{\"reset\":" + std::to_string(ayah_ids.size()) + "}");
    }

    void handle_mutation(ServerState &state, MutationRequest &request)
    {
        std::unique_lock<std::shared_mutex> lock(state.mutex);

        if (request.type == MutationType::Logout)
        {
            state.sessions.erase(request.token);
            ok(request, "{}");
        }
        else if (state.storage_failed)
        {
            error(request, StatusCode::ServiceUnavailable_503,
                  "Restart the server to recover storage.");
        }
        else if (request.type == MutationType::UpdateConfig)
        {
            // Allowed even in lock mode, so an admin can switch the lock off again.
            update_config(state, request);
        }
        else if (state.config.system_lock_mode == ConfigFlag::Enabled)
        {
            error(request, StatusCode::Locked_423, "System is in read-only maintenance mode.");
        }
        else
        {
            switch (request.type)
            {
            case MutationType::Signup:
                signup(state, request);
                break;
            case MutationType::Memorize:
                memorize(state, request);
                break;
            case MutationType::Answer:
                answer(state, request);
                break;
            case MutationType::Undo:
                undo(state, request);
                break;
            case MutationType::ResetSurah:
                reset_surah(state, request);
                break;
            default:
                break;
            }
        }
    }
} // namespace

void run_worker(ServerState &state)
{
    while (auto *request = state.queue.pop())
    {
        std::lock_guard<std::mutex> lock(request->mutex);
        try
        {
            handle_mutation(state, *request);
        }
        catch (const std::exception &failure)
        {
            std::cerr << "Mutation failed: " << failure.what() << '\n';
            storage_error(state, *request);
        }
        request->done = true;
        request->completed.notify_one();
    }
}
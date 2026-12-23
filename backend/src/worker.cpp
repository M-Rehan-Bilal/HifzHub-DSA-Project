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
        if (old_points == new_points)
            return;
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

        state.history.insert(event.timestamp, event); // Insert the complete event into the in-memory Skip List.

        auto &user = state.users[id];
        update_rank(state, std::string(user.header.username),
                    user.header.points, header.points);

        user.header = header;
        user.progress[ayah_id] = progress;
        auto &runtime = state.runtime[id];
        ++runtime.progress_version[ayah_id];
        if (runtime.quiz_ayah == static_cast<int>(ayah_id))
            runtime.clear_quiz();
        remember_event(runtime, event);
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
            return error(request, StatusCode::InsufficientStorage_507, "Maximum account capacity reached.");
        }

        const auto id = static_cast<uint32_t>(state.users.size());
        UserDiskRecord user{};
        user.header.student_id = id;
        std::memcpy(user.header.username, request.username.data(), request.username.size());
        std::memcpy(user.header.password_hash, request.password_hash, sizeof(user.header.password_hash));
        std::memcpy(user.header.password_salt, request.password_salt, sizeof(user.header.password_salt));
        user.header.submissions_left = static_cast<uint16_t>(state.config.max_submissions_per_window);
        user.header.is_admin = UserRole::Student;
        user.header.window_start = now_seconds();
        save_quiz_usage(user.header, 0);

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
                           ",\"token\":\"" + request.token + "\",\"is_admin\":" +
                           std::to_string(static_cast<unsigned>(user.header.is_admin)) + "}";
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
        const uint32_t interval_minutes = state.config.revision_intervals_minutes[0];

        UserHeader header = user.header;
        // New or forgotten ayat earn the memorization reward.
        header.points = add_points(header.points, state.config.points_per_new_ayah);
        // The points this click earns. Undo takes back exactly these.
        const uint32_t awarded = header.points - user.header.points;

        AyahProgress after = before;
        after.status = STATUS_MEMORIZED;
        after.streak = 0;
        after.due_minutes = schedule_due(now, interval_minutes, before.fail_count,
                                         state.config.weak_ayah_priority_boost);

        const HistoryRecord event{now, *id, ayah_id, EVENT_MEMORIZE,
                                  HistoryResult::Success, interval_minutes / MINUTES_PER_DAY, interval_minutes};

        if (!commit_progress(state, *id, ayah_id, header, after, event))
        {
            return storage_error(state, request);
        }

        runtime.revisions.push(RevisionEntry{after.due_minutes, ayah_id});
        runtime.undo.push(UndoEntry{ayah_id, before, after, awarded, runtime.progress_version[ayah_id]});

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

        // An older browser tab must not answer a newer challenge for the same ayah.
        if (runtime.quiz_ayah != static_cast<int>(ayah_id) ||
            runtime.quiz_id.empty() || request.quiz_id != runtime.quiz_id)
        {
            return error(request, StatusCode::Conflict_409, "This quiz is outdated. Get the next revision again.");
        }
        const AyahProgress before = user.progress[ayah_id];
        const uint64_t now = now_seconds();
        discard_stale(user, runtime.revisions);
        if (before.status != STATUS_MEMORIZED ||
            before.due_minutes != runtime.quiz_due_minutes ||
            before.due_minutes > now / 60 || runtime.revisions.empty() ||
            runtime.revisions.top().ayah_id != ayah_id ||
            runtime.revisions.top().due_minutes != before.due_minutes)
        {
            runtime.clear_quiz();
            return error(request, StatusCode::Conflict_409, "This revision is no longer current. Get the next revision again.");
        }

        // Grade the exact display word that was hidden, not a potentially
        // misaligned normalized copy. Invalid input does not use an attempt.
        if (!valid_revision_answer(request.answer))
            return error(request, StatusCode::BadRequest_400, "Type one Arabic word. Harakat are optional.");
        const auto display = std::string_view(state.ayahs[ayah_id].text);
        const auto words = split_words(display);
        const auto positions = answerable_positions(display);
        const std::size_t blank = static_cast<std::size_t>(runtime.quiz_blank);
        if (runtime.quiz_blank < 0 || blank >= positions.size())
        {
            runtime.clear_quiz();
            return error(request, StatusCode::InternalServerError_500, "Invalid revision question. Get a new revision.");
        }
        const auto &expected_word = words[positions[blank]];
        const bool correct = revision_answer_matches(request.answer, expected_word);

        // Count used answers, not an allowance calculated under an old limit.
        // Current settings take effect at the next answer; the tagged header
        // persists the count. A rejected answer consumes nothing.
        UserHeader header = user.header;
        const auto allowance = quiz_allowance(header, runtime, state.config, now);
        uint64_t used = allowance.used;
        if (allowance.resets_at == 0)
            header.window_start = now;
        const uint32_t limit = state.config.max_submissions_per_window;
        if (allowance.remaining == 0)
            return error(request, StatusCode::TooManyRequests_429,
                         "No quiz answers left in this window. Try again after the window resets.");
        ++used;
        header.submissions_left = static_cast<uint16_t>(limit - used);
        save_quiz_usage(header, static_cast<uint32_t>(used));

        AyahProgress after = before;
        HistoryRecord event{now, *id, ayah_id, EVENT_QUIZ_FAIL, HistoryResult::Failure, 0, 0};
        std::string message;

        if (correct)
        {
            if (after.streak < UINT8_MAX)
                ++after.streak;
            after.last_result = RevisionResult::Pass;
            header.points = add_points(header.points, state.config.points_per_revision);

            const uint32_t interval_minutes = interval_minutes_for_streak(state.config, after.streak);
            after.due_minutes = schedule_due(now, interval_minutes, after.fail_count,
                                             state.config.weak_ayah_priority_boost);

            event = HistoryRecord{now, *id, ayah_id, EVENT_QUIZ_PASS,
                                  HistoryResult::Success, interval_minutes / MINUTES_PER_DAY, interval_minutes};
            message = "Correct. Next revision in about " + revision_delay_text(after.due_minutes, now) + ".";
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

        runtime.window_submissions_used = used;
        // Remove the answered heap entry; other obsolete entries remain lazy-deleted.
        runtime.revisions.pop();
        if (correct)
        {
            runtime.revisions.push(RevisionEntry{after.due_minutes, ayah_id});
        }

        ok(request, "{\"correct\":" + std::string(correct ? "true" : "false") +
                        ",\"status\":" + json::quote(correct ? "Memorized" : "Forgotten") +
                        ",\"message\":" + json::quote(message) +
                        ",\"expected_word\":" + json::quote(expected_word) +
                        ",\"points\":" + std::to_string(header.points) +
                        ",\"submissions_left\":" + std::to_string(header.submissions_left) +
                        ",\"due_minutes\":" + std::to_string(after.due_minutes) + "}");
    }

    void undo(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");

        auto &user = state.users[*id];
        auto &runtime = state.runtime[*id];
        const UndoEntry *candidate = latest_undo(user, runtime);
        if (!candidate)
            return error(request, StatusCode::Conflict_409, "No eligible memorization to undo.");
        if (!request.undo_target_valid)
            return error(request, StatusCode::BadRequest_400, "Load the latest memorization before undoing it.");
        if (request.surah != 0 && state.ayahs[candidate->ayah_id].surah_num != request.surah)
            return error(request, StatusCode::Conflict_409, "The latest memorization belongs to another Surah. No progress was changed.");
        if (candidate->ayah_id != request.ayah_id || candidate->progress_version != request.undo_version)
            return error(request, StatusCode::Conflict_409, "The latest memorization changed. Review the updated action and try again.");
        const UndoEntry entry = *candidate;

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

        runtime.undo.pop();
        if (entry.before.status == STATUS_MEMORIZED)
            runtime.revisions.push(RevisionEntry{entry.before.due_minutes, entry.ayah_id});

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

        // Validate every ayah before making any changes (DFS post-order).
        std::vector<uint16_t> ayah_ids;
        bool complete = true;
        Syllabus::postorder(surah, [&](const SyllabusNode *node)
                            {
            if (node->kind != SyllabusNode::AYAH)
                return;
            ayah_ids.push_back(node->ayah_id);
            if (!revision_cycle_complete(state.users[*id].progress[node->ayah_id]))
                complete = false; });
        if (ayah_ids.empty() || !complete)
            return error(request, StatusCode::Conflict_409,
                         "Complete five correct revisions for every ayah before resetting this Surah.");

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

        // Earned points survive reset; a new cycle can earn rewards again.
        // commit_progress records the reset and invalidates stale quiz/undo state.
        ok(request, "{\"reset\":" + std::to_string(ayah_ids.size()) +
                        ",\"points\":" + std::to_string(state.users[*id].header.points) + "}");
    }

    void save_snapshot(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");
        SnapshotHeader snapshot{};
        if (!state.storage.save_snapshot(state.users[*id], now_seconds(), snapshot))
            return storage_error(state, request);
        request.status = StatusCode::Created_201;
        request.response = "{\"snapshot_id\":" + std::to_string(snapshot.index.snapshot_id) + "}";
    }

    void restore_snapshot(ServerState &state, MutationRequest &request)
    {
        const auto id = session_student(state, request.token);
        if (!id)
            return error(request, StatusCode::Unauthorized_401, "Sign in to continue.");
        const auto &snapshots = state.storage.snapshots();
        if (request.snapshot_id == 0 || request.snapshot_id > snapshots.size())
            return error(request, StatusCode::NotFound_404, "Snapshot not found.");
        const uint32_t owner = snapshots[request.snapshot_id - 1].index.student_id;
        if (state.users[owner].header.is_admin == UserRole::Admin)
            return error(request, StatusCode::Forbidden_403, "Administrator accounts have no learning snapshots.");
        if (*id != owner && state.users[*id].header.is_admin != UserRole::Admin)
            return error(request, StatusCode::Forbidden_403, "You can only restore your own snapshots.");
        SnapshotPayload payload{};
        if (!state.storage.load_snapshot(request.snapshot_id, payload))
            return error(request, StatusCode::Conflict_409, "Snapshot is damaged or cannot be read. No progress was changed.");

        auto &user = state.users[owner];
        auto &runtime = state.runtime[owner];
        UserDiskRecord restored = user; // Keep credentials, identity and current quiz allowance.
        std::memcpy(restored.progress, payload.progress, sizeof(payload.progress));
        restored.header.points = payload.points;
        const HistoryRecord event{now_seconds(), owner, WHOLE_PROGRESS, EVENT_RESTORE,
                                  HistoryResult::Success, 0, 0};
        if (!state.storage.restore_snapshot(restored, event))
            return storage_error(state, request);

        update_rank(state, user.header.username, user.header.points, restored.header.points);
        user = restored;
        runtime.revisions = RevisionQueue{};
        runtime.undo = {};
        runtime.clear_quiz();
        for (std::size_t i = 0; i < JUZ_AMMA_COUNT; ++i)
        {
            ++runtime.progress_version[i];
            if (user.progress[i].status == STATUS_MEMORIZED)
                runtime.revisions.push({user.progress[i].due_minutes, static_cast<uint16_t>(i)});
        }
        state.history.insert(event.timestamp, event);
        remember_event(runtime, event);
        ok(request, "{\"student_id\":" + std::to_string(owner) +
                        ",\"points\":" + std::to_string(payload.points) + "}");
    }

    void handle_mutation(ServerState &state, MutationRequest &request)
    {
        std::unique_lock<std::shared_mutex> lock(state.mutex);
        const auto account = session_student(state, request.token);

        if (request.type == MutationType::Logout)
        {
            // Open questions belong to the account, not a browser session.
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
        else if (request.type != MutationType::Signup &&
                 request.type != MutationType::RestoreSnapshot &&
                 account && state.users[*account].header.is_admin == UserRole::Admin)
        {
            error(request, StatusCode::Forbidden_403, "Use a student account for learning features.");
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
            case MutationType::SaveSnapshot:
                save_snapshot(state, request);
                break;
            case MutationType::RestoreSnapshot:
                restore_snapshot(state, request);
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
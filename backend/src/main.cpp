#include "auth.hpp"
#include "httplib.h"
#include "json.hpp"
#include "merge_sort.hpp"
#include "revision.hpp"
#include "server_state.hpp"
#include "surah_names.hpp"
#include "surah_search.hpp"
#include "syllabus.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <termios.h>
#include <unistd.h>
#endif
#include <functional>
#include <initializer_list>
#include <iostream>
#include <list>
#include <optional>
#include <queue>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
    using httplib::Request;
    using httplib::Response;
    using httplib::StatusCode;

    constexpr int DEFAULT_PORT = 8080;
    constexpr std::size_t MAX_HTTP_BODY_BYTES = 8192;
    constexpr std::string_view BEARER_PREFIX = "Bearer ";

    void send_json(Response &response, int status, const std::string &body)
    {
        response.status = status;
        response.set_header("Cache-Control", "no-store");
        response.set_content(body, "application/json");
    }

    void error(Response &response, int status, std::string_view message)
    {
        send_json(response, status, "{\"error\":" + json::quote(message) + "}");
    }

    int parse_number(std::string_view input)
    {
        if (input.empty())
            return -1;
        int value;
        const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
        return result.ec == std::errc{} && result.ptr == input.data() + input.size() ? value : -1;
    }

    // Parses a whole non-negative number. Returns false if the text is not a valid number.
    bool parse_u64(std::string_view input, uint64_t &value)
    {
        if (input.empty())
            return false;
        const char *end = input.data() + input.size();
        const auto result = std::from_chars(input.data(), end, value);
        return result.ec == std::errc{} && result.ptr == end;
    }

    std::string bearer_token(const Request &request)
    {
        const auto header = request.get_header_value("Authorization");
        return header.compare(0, BEARER_PREFIX.size(), BEARER_PREFIX) == 0
                   ? header.substr(BEARER_PREFIX.size())
                   : "";
    }

    // Call with the state mutex held.
    std::optional<uint32_t> account_id(const ServerState &state, const Request &request)
    {
        const auto it = state.sessions.find(bearer_token(request));
        if (it == state.sessions.end())
            return std::nullopt;
        return it->second;
    }

    // Personal learning endpoints require a student account.
    std::optional<uint32_t> require_student(const ServerState &state,
                                            const Request &req, Response &res)
    {
        const auto id = account_id(state, req);
        if (!id)
            error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        else if (state.users[*id].header.is_admin == UserRole::Admin)
            error(res, StatusCode::Forbidden_403, "Use a student account for learning features.");
        else
            return id;
        return std::nullopt;
    }

    bool credentials(const Request &request, std::string &username, std::string &password)
    {
        return json::CredentialsReader(request.body).read(username, password) &&
               auth::valid_username(username, MAX_USERNAME_LEN) && !password.empty();
    }

    void dispatch(ServerState &state, MutationRequest &request, Response &response)
    {
        if (!state.queue.push(request))
            return error(response, StatusCode::ServiceUnavailable_503, "Server busy or shutting down. Please try again.");

        std::unique_lock<std::mutex> lock(request.mutex);
        request.completed.wait(lock, [&request]
                               { return request.done; });
        send_json(response, request.status, request.response);
    }

    const char *status_name(AyahStatus status)
    {
        switch (status)
        {
        case STATUS_MEMORIZED:
            return "Memorized";
        case STATUS_FORGOTTEN:
            return "Forgotten";
        default:
            return "Not Memorized";
        }
    }

    std::string ayah_json(const AyahRecord &ayah, const AyahProgress *progress)
    {
        std::string body = "{\"id\":" + std::to_string(ayah.global_id) +
                           ",\"surah\":" + std::to_string(ayah.surah_num) +
                           ",\"ayah\":" + std::to_string(ayah.ayah_num) +
                           ",\"ayah_number\":" + std::to_string(ayah.ayah_num) +
                           ",\"text\":" + json::quote(ayah.text);
        if (progress)
        {
            body += ",\"status\":" + json::quote(status_name(progress->status)) +
                    ",\"due_minutes\":" + std::to_string(progress->due_minutes);
        }
        return body + "}";
    }

    // Builds a flat JSON object from key/value pairs.
    std::string json_object(std::initializer_list<std::pair<const char *, uint64_t>> fields)
    {
        std::string out = "{";
        for (const auto &[key, value] : fields)
        {
            if (out.size() > 1)
                out += ',';
            out += json::quote(key) + ":" + std::to_string(value);
        }
        return out + "}";
    }

    // Reads the admin form. Every field must be present and in range.
    bool read_settings(const Request &req, SystemConfig &c)
    {
        bool valid = true;
        auto number = [&](const std::string &name, int low, int high) -> uint32_t
        {
            const int value = parse_number(req.get_param_value(name));
            if (value < low || value > high)
            {
                valid = false;
                return 0;
            }
            return static_cast<uint32_t>(value);
        };

        c.max_submissions_per_window = number("max_submissions_per_window", 1, 10000);
        c.window_duration_seconds = number("window_duration_seconds", 1, 86400);
        c.points_per_new_ayah = number("points_per_new_ayah", 0, 10000);
        c.points_per_revision = number("points_per_revision", 0, 10000);
        c.weak_ayah_priority_boost = number("weak_ayah_priority_boost", 0, 1440);
        for (std::size_t i = 0; i < REVISION_STEP_COUNT; ++i)
        {
            c.revision_intervals_minutes[i] = number("interval_" + std::to_string(i + 1) + "_minutes",
                                                     MIN_REVISION_DELAY_MINUTES, MAX_REVISION_INTERVAL_MINUTES);
        }
        c.allow_registrations = static_cast<ConfigFlag>(number("allow_registrations", 0, 1));
        c.system_lock_mode = static_cast<ConfigFlag>(number("system_lock_mode", 0, 1));
        return valid;
    }

    // Registered before memorization_routes, so "/ayahs/nearest" matches
    // here before the "/ayahs/:id" pattern can treat "nearest" as an id.
    void navigation_routes(httplib::Server &server, ServerState &state)
    {
        // Public: Surah names are not personal data.
        server.Get("/surahs/search", [&](const Request &req, Response &res)
                   {
            const std::string text = req.get_param_value("name");
            if (text.size() > 64)
                return error(res, StatusCode::BadRequest_400, "Search text is too long.");

            std::string body = "{\"surahs\":[";
            bool first = true;
            for (int number : state.surah_search.prefix_search(text))
            {
                if (!first)
                    body += ',';
                first = false;
                body += "{\"number\":" + std::to_string(number) +
                        ",\"name\":" + json::quote(SURAH_NAMES[number]) + "}";
            }
            send_json(res, StatusCode::OK_200, body + "]}"); });

        // BFS from the given ayah. Neighbours of a node are its parent and its children.
        server.Get("/ayahs/nearest", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto user = require_student(state, req, res);
            if (!user) return;

            const int from = req.has_param("from") ? parse_number(req.get_param_value("from")) : 0;
            if (from < 0 || from >= static_cast<int>(state.ayahs.size()))
                return error(res, StatusCode::NotFound_404, "Ayah not found.");

            const auto &progress = state.users[*user].progress;
            // Remember the nearest unlearned ayah, but prefer forgotten ayat.
            const SyllabusNode *fallback = nullptr;
            int fallback_distance = 0;
            auto send_gap = [&](const SyllabusNode *node, int distance) {
                send_json(res, StatusCode::OK_200,
                          "{\"id\":" + std::to_string(node->ayah_id) +
                              ",\"surah\":" + std::to_string(node->parent->number) +
                              ",\"ayah\":" + std::to_string(node->number) +
                              ",\"status\":" + json::quote(status_name(progress[node->ayah_id].status)) +
                              ",\"distance\":" + std::to_string(distance) + "}");
            };

            const SyllabusNode *start = state.syllabus.ayah(static_cast<uint16_t>(from));
            std::queue<std::pair<const SyllabusNode *, int>> queue;
            std::unordered_set<const SyllabusNode *> seen;
            queue.push({start, 0});
            seen.insert(start);

            while (!queue.empty())
            {
                const SyllabusNode *node = queue.front().first;
                const int distance = queue.front().second;
                queue.pop();

                if (node->kind == SyllabusNode::AYAH)
                {
                    const auto status = progress[node->ayah_id].status;
                    if (status == STATUS_FORGOTTEN)
                        return send_gap(node, distance);
                    if (status == STATUS_NOT_MEMORIZED && !fallback)
                    {
                        fallback = node;
                        fallback_distance = distance;
                    }
                }

                auto visit = [&](const SyllabusNode *next) {
                    if (seen.insert(next).second)
                        queue.push({next, distance + 1});
                };
                if (node->parent)
                    visit(node->parent);
                for (const SyllabusNode *child = node->first_child; child; child = child->next_sibling)
                    visit(child);
            }

            if (fallback)
                return send_gap(fallback, fallback_distance);
            return error(res, StatusCode::NotFound_404, "Every ayah is memorized."); });

        // Post-order DFS over one Surah's ayat, counting the memorized ones.
        server.Get("/surahs/:number/mastery", [&](const Request &req, Response &res)
                   {
            const int surah = parse_number(req.path_params.at("number"));
            if (surah < JUZ_AMMA_FIRST_SURAH || surah > JUZ_AMMA_LAST_SURAH)
                return error(res, StatusCode::NotFound_404, "Surah not found.");

            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto user = require_student(state, req, res);
            if (!user) return;

            const auto &progress = state.users[*user].progress;
            int total = 0;
            int memorized = 0;
            int completed = 0;
            Syllabus::postorder(state.syllabus.surah(static_cast<uint16_t>(surah)),
                                [&](const SyllabusNode *node) {
                                    if (node->kind != SyllabusNode::AYAH)
                                        return;
                                    ++total;
                                    if (progress[node->ayah_id].status == STATUS_MEMORIZED)
                                        ++memorized;
                                    if (revision_cycle_complete(progress[node->ayah_id]))
                                        ++completed;
                                });

            const int percent = total == 0 ? 0 : memorized * 100 / total;
            send_json(res, StatusCode::OK_200,
                      "{\"surah\":" + std::to_string(surah) +
                          ",\"memorized\":" + std::to_string(memorized) +
                          ",\"total\":" + std::to_string(total) +
                          ",\"percent\":" + std::to_string(percent) +
                          ",\"cycle_completed\":" + std::to_string(completed) +
                          ",\"cycle_required\":" + std::to_string(REVISION_STEP_COUNT) +
                          ",\"reset_allowed\":" + (total > 0 && completed == total ? "true" : "false") + "}"); });
    }

    const char *event_name(EventType type)
    {
        switch (type)
        {
        case EVENT_MEMORIZE:
            return "memorize";
        case EVENT_QUIZ_PASS:
            return "quiz_pass";
        case EVENT_QUIZ_FAIL:
            return "quiz_fail";
        case EVENT_UNDO:
            return "undo";
        case EVENT_RESET:
            return "reset";
        default:
            return "restore";
        }
    }

    std::string recent_events_json(const std::list<HistoryRecord> &events)
    {
        std::string out = "[";
        bool first = true;
        for (const HistoryRecord &event : events)
        {
            if (!first)
                out += ',';
            first = false;
            out += "{\"time\":" + std::to_string(event.timestamp) +
                   ",\"ayah_id\":" + std::to_string(event.ayah_id) +
                   ",\"event\":\"" + event_name(event.event_type) + "\"" +
                   ",\"success\":" + (event.result == HistoryResult::Success ? "true" : "false") + "}";
        }
        return out + "]";
    }

    // One ayah row for sorting. Its progress is copied in.
    struct AyahRow
    {
        uint16_t id;
        uint8_t number;
        AyahProgress progress;
    };

    // Ayat with no due time (not memorized or forgotten) sort last.
    uint32_t due_key(const AyahRow &row)
    {
        return row.progress.due_minutes == 0 ? UINT32_MAX : row.progress.due_minutes;
    }

    // Memorized first, then Forgotten, then Not Memorized.
    int status_rank(AyahStatus status)
    {
        switch (status)
        {
        case STATUS_MEMORIZED:
            return 0;
        case STATUS_FORGOTTEN:
            return 1;
        default:
            return 2;
        }
    }

    void account_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/users/check", [&](const Request &req, Response &res)
                   {
            const auto name = req.get_param_value("name");
            if (!auth::valid_username(name, MAX_USERNAME_LEN))
            {
                return error(res, StatusCode::BadRequest_400,
                             "Use a username between 1 and " + std::to_string(MAX_USERNAME_LEN - 1) +
                                 " bytes.");
            }

            std::shared_lock<std::shared_mutex> lock(state.mutex);
            send_json(res, StatusCode::OK_200,
                      is_username_taken(state, name) ? "{\"available\":false}" : "{\"available\":true}"); });

        server.Post("/signup", [&](const Request &req, Response &res)
                    {
            MutationRequest mutation(MutationType::Signup);
            std::string password;
            if (!credentials(req, mutation.username, password) || !auth::valid_password(password))
            {
                return error(res, StatusCode::BadRequest_400,
                             "Username must be 1 to 23 bytes and password 8 to 128 bytes.");
            }

            // Check the registration flag before the slow PBKDF2 hash.
            {
                std::shared_lock<std::shared_mutex> lock(state.mutex);
                if (state.config.allow_registrations == ConfigFlag::Disabled)
                {
                    return error(res, StatusCode::Forbidden_403, "Registrations are currently closed.");
                }
            }

            mutation.token = auth::make_token();
            if (mutation.token.empty() ||
                !auth::create_password(password, mutation.password_salt, mutation.password_hash))
            {
                return error(res, StatusCode::InternalServerError_500, "Could not create account credentials.");
            }
            dispatch(state, mutation, res); });

        auto login = [&state](const Request &req, Response &res, UserRole role)
        {
            std::string username, password;
            if (!credentials(req, username, password) || !auth::valid_password(password))
            {
                return error(res, StatusCode::BadRequest_400, "Enter a valid username and password.");
            }

            UserHeader account;
            uint32_t id;
            {
                std::shared_lock<std::shared_mutex> lock(state.mutex);
                const auto found = state.usernames.find(username);
                if (found == state.usernames.end())
                {
                    return error(res, StatusCode::Unauthorized_401, "Invalid username or password.");
                }
                id = found->second;
                account = state.users[id].header;
            }
            if (!auth::verify_password(password, account.password_salt, account.password_hash))
            {
                return error(res, StatusCode::Unauthorized_401, "Invalid username or password.");
            }

            if (account.is_admin != role)
                return error(res, StatusCode::Unauthorized_401, "Invalid username or password.");

            const auto token = auth::make_token();
            if (token.empty())
                return error(res, StatusCode::InternalServerError_500, "Could not create a session.");
            {
                std::unique_lock<std::shared_mutex> lock(state.mutex);
                if (!state.sessions.emplace(token, id).second)
                {
                    return error(res, StatusCode::ServiceUnavailable_503, "Please try logging in again.");
                }
            }
            send_json(res, StatusCode::OK_200,
                      "{\"student_id\":" + std::to_string(id) +
                          ",\"token\":" + json::quote(token) +
                          ",\"is_admin\":" + std::to_string(static_cast<unsigned>(account.is_admin)) + "}");
        };
        server.Post("/login", [login](const Request &req, Response &res)
                    { login(req, res, UserRole::Student); });
        server.Post("/admin/login", [login](const Request &req, Response &res)
                    { login(req, res, UserRole::Admin); });

        server.Post("/logout", [&](const Request &req, Response &res)
                    {
            MutationRequest mutation(MutationType::Logout);
            mutation.token = bearer_token(req);
            dispatch(state, mutation, res); });
    }

    void memorization_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/ayahs/:id", [&](const Request &req, Response &res)
                   {
            const int id = parse_number(req.path_params.at("id"));
            if (id < 0 || id >= static_cast<int>(state.ayahs.size()))
                return error(res, StatusCode::NotFound_404, "Ayah not found.");

            const auto &ayah = state.ayahs[id];
            if (!req.has_header("Authorization"))
                return send_json(res, StatusCode::OK_200, ayah_json(ayah, nullptr));

            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto user = require_student(state, req, res);
            if (!user) return;
            send_json(res, StatusCode::OK_200, ayah_json(ayah, &state.users[*user].progress[id])); });

        // Ayat of one Surah, sorted by number, due, accuracy or progress (merge sort).
        server.Get("/surahs/:number/ayahs", [&](const Request &req, Response &res)
                   {
            const int surah = parse_number(req.path_params.at("number"));
            if (surah < JUZ_AMMA_FIRST_SURAH || surah > JUZ_AMMA_LAST_SURAH)
                return error(res, StatusCode::NotFound_404, "Surah not found.");

            const std::string sort = req.has_param("sort") ? req.get_param_value("sort") : "number";
            if (sort != "number" && sort != "due" && sort != "accuracy" && sort != "progress")
                return error(res, StatusCode::BadRequest_400,
                             "Use sort=number, due, accuracy or progress.");

            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto user = require_student(state, req, res);
            if (!user) return;

            const auto &progress = state.users[*user].progress;
            const auto first = std::lower_bound(
                state.ayahs.begin(), state.ayahs.end(), surah,
                [](const AyahRecord &ayah, int number) { return ayah.surah_num < number; });

            std::vector<AyahRow> rows;
            for (auto it = first; it != state.ayahs.end() && it->surah_num == surah; ++it)
                rows.push_back(AyahRow{it->global_id, it->ayah_num, progress[it->global_id]});

            if (sort == "number")
            {
                merge_sort(rows, [](const AyahRow &a, const AyahRow &b) { return a.number < b.number; });
            }
            else if (sort == "due")
            {
                merge_sort(rows, [](const AyahRow &a, const AyahRow &b) { return due_key(a) < due_key(b); });
            }
            else if (sort == "accuracy")
            {
                merge_sort(rows, [](const AyahRow &a, const AyahRow &b) {
                    return a.progress.fail_count < b.progress.fail_count;
                });
            }
            else
            {
                merge_sort(rows, [](const AyahRow &a, const AyahRow &b) {
                    return status_rank(a.progress.status) < status_rank(b.progress.status);
                });
            }

            std::string body = "{\"ayahs\":[";
            bool first_row = true;
            for (const AyahRow &row : rows)
            {
                if (!first_row)
                    body += ',';
                first_row = false;
                body += ayah_json(state.ayahs[row.id], &row.progress);
            }
            send_json(res, StatusCode::OK_200, body + "]}"); });

        server.Post("/ayahs/:id/memorize", [&](const Request &req, Response &res)
                    {
            const int id = parse_number(req.path_params.at("id"));
            if (id < 0 || id >= static_cast<int>(state.ayahs.size()))
                return error(res, StatusCode::NotFound_404, "Ayah not found.");

            MutationRequest mutation(MutationType::Memorize);
            mutation.token = bearer_token(req);
            if (mutation.token.empty())
                return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
            mutation.ayah_id = static_cast<uint16_t>(id);
            dispatch(state, mutation, res); });

        // Bulk reset of one Surah to Not Memorized (DFS in the worker).
        server.Post("/surahs/:number/reset", [&](const Request &req, Response &res)
                    {
            const int surah = parse_number(req.path_params.at("number"));
            if (surah < JUZ_AMMA_FIRST_SURAH || surah > JUZ_AMMA_LAST_SURAH)
                return error(res, StatusCode::NotFound_404, "Surah not found.");

            MutationRequest mutation(MutationType::ResetSurah);
            mutation.token = bearer_token(req);
            if (mutation.token.empty())
                return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
            mutation.surah = static_cast<uint16_t>(surah);
            dispatch(state, mutation, res); });

        server.Get("/progress", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto id = require_student(state, req, res);
            if (!id) return;

            const auto &user = state.users[*id];
            unsigned counts[AYAH_STATUS_COUNT]{};
            unsigned due_now = 0;
            uint32_t next_due = 0;
            const auto now = now_seconds();
            for (const auto &ayah : user.progress)
            {
                ++counts[ayah.status];
                if (ayah.status != STATUS_MEMORIZED) continue;
                if (ayah.due_minutes <= now / 60) ++due_now;
                if (next_due == 0 || ayah.due_minutes < next_due) next_due = ayah.due_minutes;
            }
            const auto allowance = quiz_allowance(user.header, state.runtime[*id], state.config, now);
            send_json(res, StatusCode::OK_200,
                      "{\"memorized\":" + std::to_string(counts[STATUS_MEMORIZED]) +
                          ",\"forgotten\":" + std::to_string(counts[STATUS_FORGOTTEN]) +
                          ",\"not_memorized\":" + std::to_string(counts[STATUS_NOT_MEMORIZED]) +
                          ",\"points\":" + std::to_string(user.header.points) +
                          ",\"due_now\":" + std::to_string(due_now) +
                          ",\"next_due_minutes\":" + std::to_string(next_due) +
                          ",\"submissions_left\":" + std::to_string(allowance.remaining) +
                          ",\"submission_limit\":" + std::to_string(state.config.max_submissions_per_window) +
                          ",\"window_reset_at\":" + std::to_string(allowance.resets_at) +
                          ",\"maintenance_mode\":" + std::to_string(static_cast<unsigned>(state.config.system_lock_mode)) +
                          ",\"recent_events\":" + recent_events_json(state.runtime[*id].recent) + "}"); });
    }

    void revision_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/revisions/next", [&](const Request &req, Response &res)
                   {
            // Only in-memory state changes here (stale-entry cleanup and the open quiz),
            // so this is answered directly and nothing is queued for disk.
            std::unique_lock<std::shared_mutex> lock(state.mutex);
            const auto id = require_student(state, req, res);
            if (!id) return;

            auto &user = state.users[*id];
            auto &runtime = state.runtime[*id];
            discard_stale(user, runtime.revisions);
            if (state.config.system_lock_mode == ConfigFlag::Enabled)
                return error(res, StatusCode::Locked_423, "Revision is paused during maintenance.");
            const auto allowance = quiz_allowance(user.header, runtime, state.config, now_seconds());
            if (allowance.remaining == 0)
                return error(res, StatusCode::TooManyRequests_429, "No quiz answers left. Check the reset time on your dashboard.");

            if (runtime.revisions.empty() || runtime.revisions.top().due_minutes > now_minutes())
            {
                runtime.clear_quiz();
                return send_json(res, StatusCode::OK_200,
                                 "{\"revision\":null,\"message\":\"No revisions due right now.\"}");
            }

            const uint16_t ayah_id = runtime.revisions.top().ayah_id;
            const AyahRecord &ayah = state.ayahs[ayah_id];
            const std::string_view display(ayah.text);

            const std::size_t choices = answerable_positions(display).size();
            if (choices == 0)
                return error(res, StatusCode::InternalServerError_500, "Ayah has no words.");

            // Reuse a valid question for the authenticated student across tabs.
            const auto due = runtime.revisions.top().due_minutes;
            if (runtime.quiz_ayah != static_cast<int>(ayah_id) ||
                runtime.quiz_due_minutes != due || runtime.quiz_id.empty() ||
                runtime.quiz_blank < 0 || static_cast<std::size_t>(runtime.quiz_blank) >= choices)
            {
                const std::string challenge = auth::make_token();
                if (challenge.empty())
                    return error(res, StatusCode::InternalServerError_500, "Could not create a revision challenge.");
                runtime.quiz_ayah = ayah_id;
                runtime.quiz_blank = static_cast<int>(random_index(choices));
                runtime.quiz_due_minutes = due;
                runtime.quiz_id = challenge;
            }
            const auto blank = static_cast<std::size_t>(runtime.quiz_blank);

            send_json(res, StatusCode::OK_200,
                      "{\"revision\":{\"id\":" + std::to_string(ayah_id) +
                          ",\"surah\":" + std::to_string(ayah.surah_num) +
                          ",\"ayah_number\":" + std::to_string(ayah.ayah_num) +
                          ",\"quiz_id\":" + json::quote(runtime.quiz_id) +
                          ",\"masked_text\":" + json::quote(masked_text(display, blank)) + "}}"); });

        server.Post("/revisions/:id/answer", [&](const Request &req, Response &res)
                    {
            const int id = parse_number(req.path_params.at("id"));
            if (id < 0 || id >= static_cast<int>(state.ayahs.size()))
                return error(res, StatusCode::NotFound_404, "Ayah not found.");

            MutationRequest mutation(MutationType::Answer);
            mutation.token = bearer_token(req);
            mutation.ayah_id = static_cast<uint16_t>(id);
            mutation.answer = req.get_param_value("answer"); // form-encoded body
            mutation.quiz_id = req.get_param_value("quiz_id");
            if (mutation.quiz_id.size() != 2 * auth::SESSION_TOKEN_BYTES)
                return error(res, StatusCode::Conflict_409, "Get a new revision before answering.");
            if (mutation.answer.empty() || mutation.answer.size() > 128)
                return error(res, StatusCode::BadRequest_400, "Type the missing word first.");
            dispatch(state, mutation, res); });

        // Preview the same valid stack top used by the mutation worker.
        server.Get("/undo", [&](const Request &req, Response &res)
                   {
            std::unique_lock<std::shared_mutex> lock(state.mutex);
            const auto id = require_student(state, req, res);
            if (!id) return;
            const auto *entry = latest_undo(state.users[*id], state.runtime[*id]);
            std::string body = "{\"entry\":";
            if (!entry) body += "null";
            else
            {
                const auto &ayah = state.ayahs[entry->ayah_id];
                body += "{\"ayah_id\":" + std::to_string(entry->ayah_id) +
                        ",\"surah\":" + std::to_string(ayah.surah_num) +
                        ",\"ayah_number\":" + std::to_string(ayah.ayah_num) +
                        ",\"version\":" + json::quote(std::to_string(entry->progress_version)) +
                        ",\"previous_status\":" + json::quote(status_name(entry->before.status)) +
                        ",\"points_awarded\":" + std::to_string(entry->points_awarded) + "}";
            }
            body += ",\"maintenance\":" + std::string(state.config.system_lock_mode == ConfigFlag::Enabled ? "true" : "false") +
                    ",\"storage_unavailable\":" + std::string(state.storage_failed ? "true" : "false") + "}";
            res.set_header("Cache-Control", "no-store");
            send_json(res, StatusCode::OK_200, body); });

        server.Post("/undo", [&](const Request &req, Response &res)
                    {
            MutationRequest mutation(MutationType::Undo);
            mutation.token = bearer_token(req);
            const int ayah = parse_number(req.get_param_value("ayah_id"));
            const int surah = req.has_param("surah") ? parse_number(req.get_param_value("surah")) : 0;
            mutation.undo_target_valid = ayah >= 0 && ayah < static_cast<int>(state.ayahs.size()) &&
                (surah == 0 || (surah >= JUZ_AMMA_FIRST_SURAH && surah <= JUZ_AMMA_LAST_SURAH)) &&
                parse_u64(req.get_param_value("version"), mutation.undo_version);
            if (mutation.undo_target_valid)
            {
                mutation.ayah_id = static_cast<uint16_t>(ayah);
                mutation.surah = static_cast<uint16_t>(surah);
            }
            dispatch(state, mutation, res); });
    }

    void snapshot_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/snapshots", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto id = account_id(state, req);
            if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
            const bool admin = state.users[*id].header.is_admin == UserRole::Admin;
            // Admins list student snapshots; students only see their own.
            const bool own = req.has_param("own") && req.get_param_value("own") == "1";
            std::string body = "{\"snapshots\":[";
            bool first = true;
            const auto &snapshots = state.storage.snapshots();
            for (auto it = snapshots.rbegin(); it != snapshots.rend(); ++it)
            {
                const auto &s = *it;
                const auto &entry = s.index;
                if (state.users[entry.student_id].header.is_admin == UserRole::Admin) continue;
                if (entry.student_id != *id && (!admin || own)) continue;
                if (!first) body += ',';
                first = false;
                const uint64_t encoded = (uint64_t(entry.bit_length) + 7) / 8;
                body += "{\"snapshot_id\":" + std::to_string(entry.snapshot_id) +
                        ",\"student_id\":" + std::to_string(entry.student_id) +
                        ",\"username\":" + json::quote(state.users[entry.student_id].header.username) +
                        ",\"timestamp\":" + std::to_string(entry.timestamp) +
                        ",\"memorized\":" + std::to_string(s.memorized) +
                        ",\"forgotten\":" + std::to_string(s.forgotten) +
                        ",\"points\":" + std::to_string(s.points) +
                        ",\"original_bytes\":" + std::to_string(s.original_size) +
                        ",\"encoded_bytes\":" + std::to_string(encoded) +
                        ",\"stored_bytes\":" + std::to_string(encoded + sizeof(SnapshotHeader) +
                                      256 * sizeof(uint32_t) + sizeof(SnapshotIndexRecord)) + "}";
            }
            send_json(res, StatusCode::OK_200, body + "]}"); });

        server.Post("/snapshots", [&](const Request &req, Response &res)
                    {
            MutationRequest mutation(MutationType::SaveSnapshot);
            mutation.token = bearer_token(req);
            dispatch(state, mutation, res); });

        server.Post("/snapshots/:id/restore", [&](const Request &req, Response &res)
                    {
            uint64_t id = 0;
            if (!parse_u64(req.path_params.at("id"), id) || id == 0 || id > UINT32_MAX)
                return error(res, StatusCode::BadRequest_400, "Invalid snapshot ID.");
            MutationRequest mutation(MutationType::RestoreSnapshot);
            mutation.token = bearer_token(req);
            mutation.snapshot_id = static_cast<uint32_t>(id);
            dispatch(state, mutation, res); });
    }

    void admin_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/admin/config", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto id = account_id(state, req);
            if (!id)
                return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
            if (state.users[*id].header.is_admin != UserRole::Admin)
            {
                return error(res, StatusCode::Forbidden_403, "Only admins can view settings.");
            }

            uint64_t students = 0, memorized = 0, due_now = 0, snapshots = 0;
            const auto now = now_minutes();
            for (const auto &user : state.users)
            {
                if (user.header.is_admin == UserRole::Admin) continue;
                ++students;
                for (const auto &progress : user.progress)
                {
                    if (progress.status == STATUS_MEMORIZED)
                    {
                        ++memorized;
                        if (progress.due_minutes <= now) ++due_now;
                    }
                }
            }

            for (const auto &snapshot : state.storage.snapshots())
                if (state.users[snapshot.index.student_id].header.is_admin == UserRole::Student)
                    ++snapshots;

            const auto &c = state.config;
            const std::string config = json_object({
                {"max_submissions_per_window", c.max_submissions_per_window},
                {"window_duration_seconds", c.window_duration_seconds},
                {"points_per_new_ayah", c.points_per_new_ayah},
                {"points_per_revision", c.points_per_revision},
                {"weak_ayah_priority_boost", c.weak_ayah_priority_boost},
                {"interval_1_minutes", c.revision_intervals_minutes[0]},
                {"interval_2_minutes", c.revision_intervals_minutes[1]},
                {"interval_3_minutes", c.revision_intervals_minutes[2]},
                {"interval_4_minutes", c.revision_intervals_minutes[3]},
                {"interval_5_minutes", c.revision_intervals_minutes[4]},
                {"allow_registrations", static_cast<uint64_t>(c.allow_registrations)},
                {"system_lock_mode", static_cast<uint64_t>(c.system_lock_mode)},
            });

            const std::string stats = json_object({
                {"students", students},
                {"memorized", memorized},
                {"revision_queue", memorized},
                {"due_now", due_now},
                {"snapshots", snapshots},
            });

            send_json(res, StatusCode::OK_200, "{\"config\":" + config + ",\"stats\":" + stats + "}"); });

        server.Put("/admin/config", [&](const Request &req, Response &res)
                   {
            SystemConfig next{};
            if (!read_settings(req, next))
            {
                return error(res, StatusCode::BadRequest_400,
                             "Every setting must be a whole number in its allowed range.");
            }

            if (!revision_ladder_ordered(next))
            {
                return error(res, StatusCode::BadRequest_400,
                             "Each revision step must be at least as long as the previous step.");
            }

            MutationRequest mutation(MutationType::UpdateConfig);
            mutation.token = bearer_token(req);
            mutation.config = next;
            dispatch(state, mutation, res); });
    }

    void leaderboard_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/leaderboard", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            if (!require_student(state, req, res)) return;

            // Reverse in-order walk of the AVL tree: best students first.
            std::string body = "{\"leaders\":[";
            std::size_t rank = 0;
            for (const RankKey &row : state.leaderboard.topK(LEADERBOARD_SIZE))
            {
                if (rank > 0)
                    body += ',';
                ++rank;
                body += "{\"rank\":" + std::to_string(rank) +
                        ",\"username\":" + json::quote(row.username) +
                        ",\"points\":" + std::to_string(row.points) + "}";
            }
            send_json(res, StatusCode::OK_200, body + "]}"); });
    }

    // Skip list range query over history, filtered to the signed-in student.
    void history_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/history", [&](const Request &req, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto id = require_student(state, req, res);
            if (!id) return;

            uint64_t from = 0;
            uint64_t to = UINT64_MAX;
            if (req.has_param("from") && !parse_u64(req.get_param_value("from"), from))
                return error(res, StatusCode::BadRequest_400, "from must be a whole number of seconds.");
            if (req.has_param("to") && !parse_u64(req.get_param_value("to"), to))
                return error(res, StatusCode::BadRequest_400, "to must be a whole number of seconds.");
            if (from > to)
                return error(res, StatusCode::BadRequest_400, "History start must not be after the end.");

            std::string body = "{\"history\":[";
            bool first = true;
            for (const HistoryRecord &record : state.history.range(from, to))
            {
                if (record.student_id != *id)
                    continue;
                if (!first)
                    body += ',';
                first = false;
                body += "{\"timestamp\":" + std::to_string(record.timestamp) +
                        ",\"ayah_id\":" + std::to_string(record.ayah_id) +
                        ",\"event_type\":" + std::to_string(static_cast<unsigned>(record.event_type)) +
                        ",\"result\":" + std::to_string(static_cast<unsigned>(record.result)) +
                        ",\"interval_days\":" + std::to_string(record.interval_days) +
                        ",\"interval_minutes\":" + std::to_string(record.interval_minutes != 0
                            ? uint64_t(record.interval_minutes)
                            : (record.event_type == EVENT_MEMORIZE || record.event_type == EVENT_QUIZ_PASS)
                                ? std::max<uint64_t>(60, uint64_t(record.interval_days) * MINUTES_PER_DAY) : 0) + "}";
            }
            send_json(res, StatusCode::OK_200, body + "]}"); });
    }

    void write_syllabus_node(const SyllabusNode *node, std::string &out)
    {
        out += "{\"name\":" + json::quote(node->name);
        out += ",\"kind\":\"";
        if (node->kind == SyllabusNode::ROOT)
            out += "root";
        else if (node->kind == SyllabusNode::SURAH)
            out += "surah";
        else
            out += "ayah";
        out += "\",\"number\":" + std::to_string(node->number);

        if (node->kind == SyllabusNode::AYAH)
            out += ",\"id\":" + std::to_string(node->ayah_id);

        out += ",\"children\":[";
        bool first = true;
        for (const SyllabusNode *child = node->first_child; child; child = child->next_sibling)
        {
            if (!first)
                out += ',';
            first = false;
            write_syllabus_node(child, out);
        }
        out += "]}";
    }

    void syllabus_routes(httplib::Server &server, ServerState &state)
    {
        // The syllabus is the same for every student and holds no personal
        // data, so no sign-in is required.
        server.Get("/syllabus", [&](const Request &, Response &res)
                   {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            std::string body;
            write_syllabus_node(state.syllabus.root(), body);
            send_json(res, StatusCode::OK_200, body); });
    }

    // Rebuilds in-memory structures from the binary files at start-up.
    bool load_state(ServerState &state)
    {
        if (!state.storage.init(state.config, state.ayahs, state.users))
            return false;

        // Accounts: username lookup, Bloom filter, and leaderboard.
        for (const auto &user : state.users)
        {
            const uint32_t id = user.header.student_id;
            const std::string name(user.header.username);
            if (!state.usernames.emplace(name, id).second)
                return false;
            state.username_filter.add(name);
            if (user.header.is_admin == UserRole::Student)
                state.leaderboard.insert(RankKey{user.header.points, name});
        }

        // Each student's revision heap, rebuilt from the saved progress.
        state.runtime.resize(state.users.size());
        for (std::size_t id = 0; id < state.users.size(); ++id)
        {
            if (state.users[id].header.is_admin == UserRole::Admin)
                continue;
            if (has_saved_quiz_usage(state.users[id].header))
                state.runtime[id].window_submissions_used = saved_quiz_usage(state.users[id].header);
            for (std::size_t ayah = 0; ayah < JUZ_AMMA_COUNT; ++ayah)
            {
                const AyahProgress &progress = state.users[id].progress[ayah];
                if (progress.status == STATUS_MEMORIZED)
                {
                    state.runtime[id].revisions.push(
                        RevisionEntry{progress.due_minutes, static_cast<uint16_t>(ayah)});
                }
            }
        }

        // History: rebuild the skip list, and each student's recent-events list.
        // Records are read in the order they were written, so push_front leaves
        // the newest events first. The limit is shared with the worker.
        std::vector<HistoryRecord> history;
        if (!state.storage.load_history(history))
            return false;

        for (const HistoryRecord &record : history)
        {
            state.history.insert(record.timestamp, record);

            if (record.student_id < state.runtime.size() &&
                state.users[record.student_id].header.is_admin == UserRole::Student)
            {
                auto &runtime = state.runtime[record.student_id];
                const auto &header = state.users[record.student_id].header;
                if (!has_saved_quiz_usage(header) &&
                    (record.event_type == EVENT_QUIZ_PASS || record.event_type == EVENT_QUIZ_FAIL) &&
                    record.timestamp >= header.window_start)
                    ++runtime.window_submissions_used;
                auto &recent = runtime.recent;
                recent.push_front(record);
                if (recent.size() > RECENT_EVENT_LIMIT)
                    recent.pop_back();
            }
        }
        return true;
    }
    // Prevent two updated processes from writing the same data directory.
    // The operating system releases the lock when the process exits.
    class DataDirectoryLock
    {
#ifdef _WIN32
        HANDLE handle = INVALID_HANDLE_VALUE;
#else
        int fd = -1;
#endif
    public:
        explicit DataDirectoryLock(const std::filesystem::path &dir)
        {
            const auto path = dir / "hifzhub.lock";
#ifdef _WIN32
            handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                throw std::runtime_error("Data directory is busy or inaccessible. Stop the server first.");
#else
            fd = open(path.c_str(), O_CREAT | O_RDWR, 0600);
            if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) != 0)
            {
                if (fd >= 0)
                    close(fd);
                throw std::runtime_error("Data directory is busy or inaccessible. Stop the server first.");
            }
#endif
        }
        ~DataDirectoryLock()
        {
#ifdef _WIN32
            CloseHandle(handle);
#else
            close(fd);
#endif
        }
        DataDirectoryLock(const DataDirectoryLock &) = delete;
        DataDirectoryLock &operator=(const DataDirectoryLock &) = delete;
    };

    // Read the password without echo on an interactive terminal.
    bool read_password(const char *prompt, std::string &password)
    {
        std::cout << prompt << std::flush;
#ifdef _WIN32
        HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        const bool console = GetConsoleMode(input, &mode) != 0;
        if (console && !SetConsoleMode(input, mode & ~ENABLE_ECHO_INPUT))
            return false;
        const bool ok = bool(std::getline(std::cin, password));
        if (console)
            SetConsoleMode(input, mode);
#else
        termios mode{};
        const bool console = isatty(STDIN_FILENO);
        if (console)
        {
            if (tcgetattr(STDIN_FILENO, &mode) != 0)
                return false;
            termios hidden = mode;
            hidden.c_lflag &= ~ECHO;
            if (tcsetattr(STDIN_FILENO, TCSANOW, &hidden) != 0)
                return false;
        }
        const bool ok = bool(std::getline(std::cin, password));
        if (console)
            tcsetattr(STDIN_FILENO, TCSANOW, &mode);
#endif
        std::cout << '\n';
        return ok;
    }

    int create_admin(const char *data_dir)
    {
        DataDirectoryLock lock(data_dir);
        ServerState state(data_dir);
        if (!load_state(state))
        {
            std::cerr << "Could not load the binary files in " << data_dir << ".\n";
            return 1;
        }
        if (state.users.size() >= MAX_USERS)
        {
            std::cerr << "Maximum account capacity reached.\n";
            return 1;
        }

        std::string username, password, confirmation;
        std::cout << "Admin username: " << std::flush;
        if (!std::getline(std::cin, username) ||
            !auth::valid_username(username, MAX_USERNAME_LEN) ||
            username.front() == ' ' || username.back() == ' ' ||
            is_username_taken(state, username))
        {
            std::cerr << "Invalid or already registered username.\n";
            return 1;
        }
        if (!read_password("Admin password (8-128 bytes): ", password) ||
            !auth::valid_password(password) ||
            !read_password("Confirm password: ", confirmation) || password != confirmation)
        {
            std::cerr << "Invalid password or passwords do not match.\n";
            return 1;
        }

        UserDiskRecord admin{};
        admin.header.student_id = static_cast<uint32_t>(state.users.size());
        std::memcpy(admin.header.username, username.data(), username.size());
        admin.header.is_admin = UserRole::Admin;
        if (!auth::create_password(password, admin.header.password_salt, admin.header.password_hash))
        {
            std::cerr << "Could not create account credentials.\n";
            return 1;
        }
        OPENSSL_cleanse(password.data(), password.size());
        OPENSSL_cleanse(confirmation.data(), confirmation.size());
        if (!state.storage.append_user(admin))
        {
            std::cerr << "Could not save administrator.\n";
            return 1;
        }
        std::cout << "Administrator created successfully.\n";
        return 0;
    }
} // namespace

int main(int argc, char *argv[])
{
    try
    {
        if (argc > 1 && std::string_view(argv[1]) == "--create-admin")
        {
            if (argc > 3)
            {
                std::cerr << "Usage: hifzhub --create-admin [data-directory]\n";
                return 1;
            }
            return create_admin(argc == 3 ? argv[2] : "data");
        }
        const int port = argc > 1 ? parse_number(argv[1]) : DEFAULT_PORT;
        if (argc > 4 || port < 1 || port > UINT16_MAX)
        {
            std::cerr << "Usage: hifzhub [port] [data-directory] [frontend-directory]\n";
            return 1;
        }

        const auto *data_dir = argc > 2 ? argv[2] : "data";
        const auto *frontend_dir = argc > 3 ? argv[3] : "frontend";
        DataDirectoryLock lock(data_dir);
        ServerState state(data_dir);
        if (!load_state(state))
        {
            std::cerr << "Could not load the binary files in " << data_dir << ".\n";
            return 1;
        }

        state.syllabus.build(state.ayahs, SURAH_NAMES);
        state.surah_search.build(SURAH_NAMES);

        httplib::Server server;
        server.set_payload_max_length(MAX_HTTP_BODY_BYTES);
        server.set_error_handler([](const Request &, Response &response)
                                 {
            if (response.body.empty())
                error(response, response.status, "Request could not be completed."); });
        if (!server.set_mount_point("/", frontend_dir))
        {
            std::cerr << "Could not open the frontend directory " << frontend_dir << ".\n";
            return 1;
        }

        const char *origin = std::getenv("HIFZHUB_FRONTEND_ORIGIN");
        if (origin && *origin)
        {
            server.set_default_headers({{"Access-Control-Allow-Origin", origin},
                                        {"Access-Control-Allow-Methods", "GET, POST, PUT, OPTIONS"},
                                        {"Access-Control-Allow-Headers", "Content-Type, Authorization"}});
            server.Options(".*", [](const Request &, Response &res)
                           { res.status = StatusCode::NoContent_204; });
        }

        // Order matters: httplib uses the first matching route, so
        // navigation_routes (which has "/ayahs/nearest") must come before
        // memorization_routes (which has "/ayahs/:id").
        account_routes(server, state);
        navigation_routes(server, state);
        memorization_routes(server, state);
        revision_routes(server, state);
        snapshot_routes(server, state);
        admin_routes(server, state);
        leaderboard_routes(server, state);
        history_routes(server, state);
        syllabus_routes(server, state);

        const char *host = std::getenv("HIFZHUB_BIND_HOST");
        if (!host || !*host)
            host = "127.0.0.1";
        if (!server.bind_to_port(host, port))
        {
            std::cerr << "Could not listen on " << host << ':' << port << ".\n";
            return 1;
        }

        std::thread worker(run_worker, std::ref(state));
        std::cout << "HifzHub is running at http://" << host << ':' << port << std::endl;

        // The HTTP listener drains its handlers before the queue is stopped.
        bool served = false;
        try
        {
            served = server.listen_after_bind();
        }
        catch (const std::exception &failure)
        {
            std::cerr << failure.what() << '\n';
        }
        state.queue.stop();
        worker.join();
        return served ? 0 : 1;
    }
    catch (const std::exception &failure)
    {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
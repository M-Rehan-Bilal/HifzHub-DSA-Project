#include "auth.hpp"
#include "json.hpp"
#include "revision.hpp"
#include "server_state.hpp"
#include "httplib.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <system_error>
#include <thread>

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
    std::optional<uint32_t> student_id(const ServerState &state, const Request &request)
    {
        const auto it = state.sessions.find(bearer_token(request));
        if (it == state.sessions.end())
            return std::nullopt;
        return it->second;
    }

    bool credentials(const Request &request, std::string &username, std::string &password)
    {
        return json::CredentialsReader(request.body).read(username, password) &&
               auth::valid_username(username, MAX_USERNAME_LEN) && !password.empty();
    }

    void dispatch(ServerState &state, MutationRequest &request, Response &response)
    {
        if (!state.queue.push(request))
            return error(response, StatusCode::ServiceUnavailable_503, "Server is shutting down.");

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
            c.revision_intervals_days[i] = number("interval_" + std::to_string(i + 1), 0, 3650);
        }
        c.allow_registrations = static_cast<ConfigFlag>(number("allow_registrations", 0, 1));
        c.system_lock_mode = static_cast<ConfigFlag>(number("system_lock_mode", 0, 1));
        return valid;
    }

    void account_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/users/check", [&](const Request &req, Response &res)
                   {
        const auto name = req.get_param_value("name");
        if (!auth::valid_username(name, MAX_USERNAME_LEN)) {
            return error(res, StatusCode::BadRequest_400, "Use a username between 1 and " +
                         std::to_string(MAX_USERNAME_LEN - 1) + " bytes.");
        }

        std::shared_lock<std::shared_mutex> lock(state.mutex);
        send_json(res, StatusCode::OK_200, is_username_taken(state, name) ?
                            "{\"available\":false}" : "{\"available\":true}"); });

        server.Post("/signup", [&](const Request &req, Response &res)
                    {
        MutationRequest mutation(MutationType::Signup);
        std::string password;
        if (!credentials(req, mutation.username, password) || !auth::valid_password(password)) {
            return error(res, StatusCode::BadRequest_400,
                         "Username must be 1 to 23 bytes and password 8 to 128 bytes.");
        }

        // Check the registration flag before the slow PBKDF2 hash.
        {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            if (state.config.allow_registrations == ConfigFlag::Disabled) {
                return error(res, StatusCode::Forbidden_403, "Registrations are currently closed.");
            }
        }

        mutation.token = auth::make_token();
        if (mutation.token.empty() ||
            !auth::create_password(password, mutation.password_salt, mutation.password_hash)) {
            return error(res, StatusCode::InternalServerError_500, "Could not create account credentials.");
        }
        dispatch(state, mutation, res); });

        server.Post("/login", [&](const Request &req, Response &res)
                    {
        std::string username, password;
        if (!credentials(req, username, password)) {
            return error(res, StatusCode::BadRequest_400, "Enter a valid username and password.");
        }

        UserHeader account;
        uint32_t id;
        {
            std::shared_lock<std::shared_mutex> lock(state.mutex);
            const auto found = state.usernames.find(username);
            if (found == state.usernames.end()) {
                return error(res, StatusCode::Unauthorized_401, "Invalid username or password.");
            }
            id = found->second;
            account = state.users[id].header;
        }
        if (!auth::verify_password(password, account.password_salt, account.password_hash)) {
            return error(res, StatusCode::Unauthorized_401, "Invalid username or password.");
        }

        const auto token = auth::make_token();
        if (token.empty()) return error(res, StatusCode::InternalServerError_500, "Could not create a session.");
        {
            std::unique_lock<std::shared_mutex> lock(state.mutex);
            if (!state.sessions.emplace(token, id).second) {
                return error(res, StatusCode::ServiceUnavailable_503, "Please try logging in again.");
            }
        }
        send_json(res, StatusCode::OK_200, "{\"student_id\":" + std::to_string(id) +
                            ",\"token\":" + json::quote(token) +
                            ",\"is_admin\":" + std::to_string(static_cast<unsigned>(account.is_admin)) + "}"); });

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
        if (id < 0 || id >= static_cast<int>(state.ayahs.size())) {
            return error(res, StatusCode::NotFound_404, "Ayah not found.");
        }

        const auto& ayah = state.ayahs[id];
        if (!req.has_header("Authorization")) {
            return send_json(res, StatusCode::OK_200, ayah_json(ayah, nullptr));
        }

        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto user = student_id(state, req);
        if (!user) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        send_json(res, StatusCode::OK_200, ayah_json(ayah, &state.users[*user].progress[id])); });

        server.Get("/surahs/:number/ayahs", [&](const Request &req, Response &res)
                   {
        const int surah = parse_number(req.path_params.at("number"));
        if (surah < JUZ_AMMA_FIRST_SURAH || surah > JUZ_AMMA_LAST_SURAH) return error(res, StatusCode::NotFound_404, "Surah not found.");
        if (req.has_param("sort") && req.get_param_value("sort") != "number") {
            return error(res, StatusCode::BadRequest_400, "Use sort=number to list ayat in order.");
        }

        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto user = student_id(state, req);
        if (!user) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");

        const auto& progress = state.users[*user].progress;
        const auto first = std::lower_bound(
            state.ayahs.begin(), state.ayahs.end(), surah,
            [](const AyahRecord& ayah, int number) { return ayah.surah_num < number; });

        std::string body = "{\"ayahs\":[";
        for (auto it = first; it != state.ayahs.end() && it->surah_num == surah; ++it) {
            if (it != first) body += ',';
            body += ayah_json(*it, &progress[it->global_id]);
        }
        send_json(res, StatusCode::OK_200, body + "]}"); });

        server.Post("/ayahs/:id/memorize", [&](const Request &req, Response &res)
                    {
        const int id = parse_number(req.path_params.at("id"));
        if (id < 0 || id >= static_cast<int>(state.ayahs.size())) {
            return error(res, StatusCode::NotFound_404, "Ayah not found.");
        }

        MutationRequest mutation(MutationType::Memorize);
        mutation.token = bearer_token(req);
        if (mutation.token.empty()) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        mutation.ayah_id = static_cast<uint16_t>(id);
        dispatch(state, mutation, res); });

        server.Get("/progress", [&](const Request &req, Response &res)
                   {
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto id = student_id(state, req);
        if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");

        const auto& user = state.users[*id];
        unsigned counts[AYAH_STATUS_COUNT]{};
        for (const auto& ayah : user.progress) ++counts[ayah.status];
        send_json(res, StatusCode::OK_200, "{\"memorized\":" + std::to_string(counts[STATUS_MEMORIZED]) +
                            ",\"forgotten\":" + std::to_string(counts[STATUS_FORGOTTEN]) +
                            ",\"not_memorized\":" + std::to_string(counts[STATUS_NOT_MEMORIZED]) +
                            ",\"points\":" + std::to_string(user.header.points) + "}"); });
    }

    void revision_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/revisions/next", [&](const Request &req, Response &res)
                   {
        // Only in-memory state changes here (stale-entry cleanup and the open quiz),
        // so this is answered directly and nothing is queued for disk.
        std::unique_lock<std::shared_mutex> lock(state.mutex);
        const auto id = student_id(state, req);
        if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");

        auto& user = state.users[*id];
        auto& runtime = state.runtime[*id];
        discard_stale(user, runtime.revisions);

        if (runtime.revisions.empty() || runtime.revisions.top().due_minutes > now_minutes()) {
            runtime.quiz_ayah = -1;
            runtime.quiz_blank = -1;
            return send_json(res, StatusCode::OK_200,
                             "{\"revision\":null,\"message\":\"No revisions due right now.\"}");
        }

        const uint16_t ayah_id = runtime.revisions.top().ayah_id;
        const AyahRecord& ayah = state.ayahs[ayah_id];
        const std::string_view display(ayah.text);

        const std::size_t choices = answerable_positions(display).size();
        if (choices == 0) return error(res, StatusCode::InternalServerError_500, "Ayah has no words.");

        // The hidden word is chosen here and never sent to the browser.
        const std::size_t blank = random_index(choices);
        runtime.quiz_ayah = ayah_id;
        runtime.quiz_blank = static_cast<int>(blank);

        send_json(res, StatusCode::OK_200,
                  "{\"revision\":{\"id\":" + std::to_string(ayah_id) +
                  ",\"surah\":" + std::to_string(ayah.surah_num) +
                  ",\"ayah_number\":" + std::to_string(ayah.ayah_num) +
                  ",\"masked_text\":" + json::quote(masked_text(display, blank)) + "}}"); });

        server.Post("/revisions/:id/answer", [&](const Request &req, Response &res)
                    {
        const int id = parse_number(req.path_params.at("id"));
        if (id < 0 || id >= static_cast<int>(state.ayahs.size())) {
            return error(res, StatusCode::NotFound_404, "Ayah not found.");
        }

        MutationRequest mutation(MutationType::Answer);
        mutation.token = bearer_token(req);
        mutation.ayah_id = static_cast<uint16_t>(id);
        mutation.answer = req.get_param_value("answer");   // form-encoded body
        if (mutation.answer.empty() || mutation.answer.size() > 128) {
            return error(res, StatusCode::BadRequest_400, "Type the missing word first.");
        }
        dispatch(state, mutation, res); });

        server.Post("/undo", [&](const Request &req, Response &res)
                    {
        MutationRequest mutation(MutationType::Undo);
        mutation.token = bearer_token(req);
        dispatch(state, mutation, res); });
    }

    void admin_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/admin/config", [&](const Request &req, Response &res)
                   {
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto id = student_id(state, req);
        if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        if (state.users[*id].header.is_admin != UserRole::Admin) {
            return error(res, StatusCode::Forbidden_403, "Only admins can view settings.");
        }

        uint64_t memorized = 0;
        for (const auto& user : state.users) {
            for (const auto& progress : user.progress) {
                if (progress.status == STATUS_MEMORIZED) ++memorized;
            }
        }

        const auto& c = state.config;
        const std::string config = json_object({
            {"max_submissions_per_window", c.max_submissions_per_window},
            {"window_duration_seconds", c.window_duration_seconds},
            {"points_per_new_ayah", c.points_per_new_ayah},
            {"points_per_revision", c.points_per_revision},
            {"weak_ayah_priority_boost", c.weak_ayah_priority_boost},
            {"interval_1", c.revision_intervals_days[0]},
            {"interval_2", c.revision_intervals_days[1]},
            {"interval_3", c.revision_intervals_days[2]},
            {"interval_4", c.revision_intervals_days[3]},
            {"interval_5", c.revision_intervals_days[4]},
            {"allow_registrations", static_cast<uint64_t>(c.allow_registrations)},
            {"system_lock_mode", static_cast<uint64_t>(c.system_lock_mode)}
        });

        // Snapshot count is added in week 15.
        const std::string stats = json_object({
            {"students", state.users.size()},
            {"memorized", memorized},
            {"revision_queue", memorized},
            {"snapshots", 0}
        });

        send_json(res, StatusCode::OK_200, "{\"config\":" + config + ",\"stats\":" + stats + "}"); });

        server.Put("/admin/config", [&](const Request &req, Response &res)
                   {
        SystemConfig next{};
        if (!read_settings(req, next)) {
            return error(res, StatusCode::BadRequest_400,
                         "Every setting must be a whole number in its allowed range.");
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
        if (!student_id(state, req)) {
            return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        }

        std::string body = "{\"leaders\":[";
        std::size_t rank = 0;
        for (const auto& row : state.leaderboard) {
            if (rank == LEADERBOARD_SIZE) break;
            ++rank;
            if (rank > 1) body += ',';
            body += "{\"rank\":" + std::to_string(rank) +
                    ",\"username\":" + json::quote(row.username) +
                    ",\"points\":" + std::to_string(row.points) + "}";
        }
        send_json(res, StatusCode::OK_200, body + "]}"); });
    }

    void history_routes(httplib::Server &server, ServerState &state)
    {
        server.Get("/history", [&](const Request &req, Response &res)
                   {
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto id = student_id(state, req);
        if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");

        uint64_t from = 0;
        uint64_t to = UINT64_MAX;
        if (req.has_param("from") && !parse_u64(req.get_param_value("from"), from))
            return error(res, StatusCode::BadRequest_400, "from must be a whole number of seconds.");
        if (req.has_param("to") && !parse_u64(req.get_param_value("to"), to))
            return error(res, StatusCode::BadRequest_400, "to must be a whole number of seconds.");

        std::string body = "{\"history\":[";
        bool first = true;
        for (const auto &record : state.history.range(from, to)) {
            if (record.student_id != *id) continue; // only this student's attempts
            if (!first) body += ',';
            first = false;
            body += "{\"timestamp\":" + std::to_string(record.timestamp) +
                    ",\"ayah_id\":" + std::to_string(record.ayah_id) +
                    ",\"event_type\":" + std::to_string(static_cast<unsigned>(record.event_type)) +
                    ",\"result\":" + std::to_string(static_cast<unsigned>(record.result)) +
                    ",\"interval_days\":" + std::to_string(record.interval_days) + "}";
        }
        send_json(res, StatusCode::OK_200, body + "]}"); });
    }

    // Rebuilds in-memory structures from the binary files at start-up.
    bool load_state(ServerState &state)
    {
        if (!state.storage.init(state.config, state.ayahs, state.users))
            return false;

        // Rebuild the history skip list from history.log.
        std::vector<HistoryRecord> history;
        if (!state.storage.load_history(history))
            return false;
        for (const auto &record : history)
            state.history.insert(record.timestamp, record);

        for (const auto &user : state.users)
        {
            const uint32_t id = user.header.student_id;
            const std::string name(user.header.username);

            if (!state.usernames.emplace(name, id).second)
                return false;

            state.username_filter.add(name); // Rebuild the Bloom filter from users.bin.
            state.leaderboard.insert(RankKey{user.header.points, name});
        }

        // Rebuild each student's revision heap from the saved progress.
        state.runtime.resize(state.users.size());
        for (std::size_t id = 0; id < state.users.size(); ++id)
        {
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
        return true;
    }
} // namespace

int main(int argc, char *argv[])
{
    try
    {
        const int port = argc > 1 ? parse_number(argv[1]) : DEFAULT_PORT;
        if (argc > 4 || port < 1 || port > UINT16_MAX)
        {
            std::cerr << "Usage: hifzhub [port] [data-directory] [frontend-directory]\n";
            return 1;
        }

        const auto *data_dir = argc > 2 ? argv[2] : "data";
        const auto *frontend_dir = argc > 3 ? argv[3] : "frontend";
        ServerState state(data_dir);
        if (!load_state(state))
        {
            std::cerr << "Could not load the binary files in " << data_dir << ".\n";
            return 1;
        }

        httplib::Server server;
        server.set_payload_max_length(MAX_HTTP_BODY_BYTES);
        server.set_error_handler([](const Request &, Response &response)
                                 {
            if (response.body.empty()) error(response, response.status, "Request could not be completed."); });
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
        account_routes(server, state);
        memorization_routes(server, state);
        revision_routes(server, state);
        admin_routes(server, state);
        leaderboard_routes(server, state);
        history_routes(server, state);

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
#include "auth.hpp"
#include "server_state.hpp"
#include "httplib.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <thread>

namespace {
using httplib::Request;
using httplib::Response;
using httplib::StatusCode;

constexpr int DEFAULT_PORT = 8080;
constexpr std::size_t MAX_HTTP_BODY_BYTES = 8192;
constexpr std::string_view BEARER_PREFIX = "Bearer ";

void send_json(Response& response, int status, const std::string& body) {
    response.status = status;
    response.set_header("Cache-Control", "no-store");
    response.set_content(body, "application/json");
}

void error(Response& response, int status, std::string_view message) {
    send_json(response, status, "{\"error\":" + json::quote(message) + "}");
}

int parse_number(std::string_view input) {
    if (input.empty()) return -1;
    int value;
    const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
    return result.ec == std::errc{} && result.ptr == input.data() + input.size() ? value : -1;
}

std::string bearer_token(const Request& request) {
    const auto header = request.get_header_value("Authorization");
    return header.compare(0, BEARER_PREFIX.size(), BEARER_PREFIX) == 0
        ? header.substr(BEARER_PREFIX.size())
        : "";
}

// Call with the state mutex held.
std::optional<uint32_t> student_id(const ServerState& state, const Request& request) {
    const auto it = state.sessions.find(bearer_token(request));
    if (it == state.sessions.end()) return std::nullopt;
    return it->second;
}

bool credentials(const Request& request, std::string& username, std::string& password) {
    return json::CredentialsReader(request.body).read(username, password) &&
           auth::valid_username(username, MAX_USERNAME_LEN) && !password.empty();
}

void dispatch(ServerState& state, MutationRequest& request, Response& response) {
    if (!state.queue.push(request)) return error(response, StatusCode::ServiceUnavailable_503, "Server is shutting down.");

    std::unique_lock<std::mutex> lock(request.mutex);
    request.completed.wait(lock, [&request] { return request.done; });
    send_json(response, request.status, request.response);
}

const char* status_name(AyahStatus status) {
    switch (status) {
        case STATUS_MEMORIZED: return "Memorized";
        case STATUS_FORGOTTEN: return "Forgotten";
        default: return "Not Memorized";
    }
}

std::string ayah_json(const AyahRecord& ayah, const AyahProgress* progress) {
    std::string body = "{\"id\":" + std::to_string(ayah.global_id) +
                       ",\"surah\":" + std::to_string(ayah.surah_num) +
                       ",\"ayah\":" + std::to_string(ayah.ayah_num) +
                       ",\"ayah_number\":" + std::to_string(ayah.ayah_num) +
                       ",\"text\":" + json::quote(ayah.text);
    if (progress) {
        body += ",\"status\":" + json::quote(status_name(progress->status)) +
                ",\"due_minutes\":" + std::to_string(progress->due_minutes);
    }
    return body + "}";
}

void account_routes(httplib::Server& server, ServerState& state) {
    server.Get("/users/check", [&](const Request& req, Response& res) {
        const auto name = req.get_param_value("name");
        if (!auth::valid_username(name, MAX_USERNAME_LEN)) {
            return error(res, StatusCode::BadRequest_400, "Use a username between 1 and " +
                         std::to_string(MAX_USERNAME_LEN - 1) + " bytes.");
        }

        std::shared_lock<std::shared_mutex> lock(state.mutex);
        send_json(res, StatusCode::OK_200, state.usernames.count(name) ?
                            "{\"available\":false}" : "{\"available\":true}");
    });

    server.Post("/signup", [&](const Request& req, Response& res) {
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
        dispatch(state, mutation, res);
    });

    server.Post("/login", [&](const Request& req, Response& res) {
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
                            ",\"is_admin\":" + std::to_string(static_cast<unsigned>(account.is_admin)) + "}");
    });

    server.Post("/logout", [&](const Request& req, Response& res) {
        MutationRequest mutation(MutationType::Logout);
        mutation.token = bearer_token(req);
        dispatch(state, mutation, res);
    });
}

void memorization_routes(httplib::Server& server, ServerState& state) {
    server.Get("/ayahs/:id", [&](const Request& req, Response& res) {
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
        send_json(res, StatusCode::OK_200, ayah_json(ayah, &state.users[*user].progress[id]));
    });

    server.Get("/surahs/:number/ayahs", [&](const Request& req, Response& res) {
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
        send_json(res, StatusCode::OK_200, body + "]}");
    });

    server.Post("/ayahs/:id/memorize", [&](const Request& req, Response& res) {
        const int id = parse_number(req.path_params.at("id"));
        if (id < 0 || id >= static_cast<int>(state.ayahs.size())) {
            return error(res, StatusCode::NotFound_404, "Ayah not found.");
        }

        MutationRequest mutation(MutationType::Memorize);
        mutation.token = bearer_token(req);
        if (mutation.token.empty()) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");
        mutation.ayah_id = static_cast<uint16_t>(id);
        dispatch(state, mutation, res);
    });

    server.Get("/progress", [&](const Request& req, Response& res) {
        std::shared_lock<std::shared_mutex> lock(state.mutex);
        const auto id = student_id(state, req);
        if (!id) return error(res, StatusCode::Unauthorized_401, "Sign in to continue.");

        const auto& user = state.users[*id];
        unsigned counts[AYAH_STATUS_COUNT]{};
        for (const auto& ayah : user.progress) ++counts[ayah.status];
        send_json(res, StatusCode::OK_200, "{\"memorized\":" + std::to_string(counts[STATUS_MEMORIZED]) +
                            ",\"forgotten\":" + std::to_string(counts[STATUS_FORGOTTEN]) +
                            ",\"not_memorized\":" + std::to_string(counts[STATUS_NOT_MEMORIZED]) +
                            ",\"points\":" + std::to_string(user.header.points) + "}");
    });
}

bool load_state(ServerState& state) {
    if (!state.storage.init(state.config, state.ayahs, state.users)) return false;
    for (const auto& user : state.users) {
        const uint32_t id = user.header.student_id;
        if (!state.usernames.emplace(user.header.username, id).second) return false;
    }
    return true;
}
} // namespace

int main(int argc, char* argv[]) {
    try {
        const int port = argc > 1 ? parse_number(argv[1]) : DEFAULT_PORT;
        if (argc > 4 || port < 1 || port > UINT16_MAX) {
            std::cerr << "Usage: hifzhub [port] [data-directory] [frontend-directory]\n";
            return 1;
        }

        const auto* data_dir = argc > 2 ? argv[2] : "data";
        const auto* frontend_dir = argc > 3 ? argv[3] : "frontend";
        ServerState state(data_dir);
        if (!load_state(state)) {
            std::cerr << "Could not load the binary files in " << data_dir << ".\n";
            return 1;
        }

        httplib::Server server;
        server.set_payload_max_length(MAX_HTTP_BODY_BYTES);
        server.set_error_handler([](const Request&, Response& response) {
            if (response.body.empty()) error(response, response.status, "Request could not be completed.");
        });
        if (!server.set_mount_point("/", frontend_dir)) {
            std::cerr << "Could not open the frontend directory " << frontend_dir << ".\n";
            return 1;
        }

        const char* origin = std::getenv("HIFZHUB_FRONTEND_ORIGIN");
        if (origin && *origin) {
            server.set_default_headers({
                {"Access-Control-Allow-Origin", origin},
                {"Access-Control-Allow-Methods", "GET, POST, OPTIONS"},
                {"Access-Control-Allow-Headers", "Content-Type, Authorization"}
            });
            server.Options(".*", [](const Request&, Response& res) { res.status = StatusCode::NoContent_204; });
        }
        account_routes(server, state);
        memorization_routes(server, state);

        const char* host = std::getenv("HIFZHUB_BIND_HOST");
        if (!host || !*host) host = "127.0.0.1";
        if (!server.bind_to_port(host, port)) {
            std::cerr << "Could not listen on " << host << ':' << port << ".\n";
            return 1;
        }

        std::thread worker(run_worker, std::ref(state));
        std::cout << "HifzHub is running at http://" << host << ':' << port << std::endl;
        // The HTTP listener drains its handlers before the queue is stopped.
        bool served = false;
        try {
            served = server.listen_after_bind();
        } catch (const std::exception& failure) {
            std::cerr << failure.what() << '\n';
        }
        state.queue.stop();
        worker.join();
        return served ? 0 : 1;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
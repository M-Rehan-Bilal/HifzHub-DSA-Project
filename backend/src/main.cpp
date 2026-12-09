#include "../include/server_state.hpp"
#include "../third_party/httplib.h"
#include <iostream>
#include <random>
#include <thread>

// Simple string extractor for flat JSON like {"username":"ali","password":"123"}
std::string get_json_str(const std::string& body, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = body.find(pattern);
    if (pos == std::string::npos) return "";
    pos = body.find(':', pos + pattern.size());
    if (pos == std::string::npos) return "";
    size_t q1 = body.find('"', pos + 1);
    if (q1 == std::string::npos) return "";
    size_t q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return body.substr(q1 + 1, q2 - q1 - 1);
}

uint64_t hash_password(const std::string& password, uint64_t salt) {
    uint64_t h = 14695981039346656037ULL ^ salt;
    for (unsigned char c : password) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t random_u64() {
    static std::random_device rd;
    static std::mt19937_64 gen(rd());
    return gen();
}

std::string make_token() {
    return std::to_string(random_u64()) + "_" + std::to_string(random_u64());
}

// Helper to submit a mutation to the circular queue and wait for the single worker
void dispatch_mutation(ServerState& state, MutationRequest& req, httplib::Response& res) {
    state.queue.push(&req);
    std::unique_lock<std::mutex> lock(req.mtx);
    req.cv.wait(lock, [&] { return req.done; });
    res.status = req.http_status;
    res.set_content(req.response_json, "application/json");
}

int main() {
    ServerState state("data");
    if (!state.storage.init_all(state.config, state.ayahs, state.users)) {
        std::cerr << "Failed to load binary files!\n";
        return 1;
    }

    // Rebuild 2D progress matrix and username hash table from disk
    for (size_t u = 0; u < state.users.size(); ++u) {
        state.user_table.insert(state.users[u].header.username, state.users[u].header.student_id);
        for (uint32_t a = 0; a < JUZ_AMMA_COUNT; ++a) {
            state.progress[u][a] = state.users[u].progress[a];
        }
    }

    std::thread worker(run_worker, std::ref(state));

    httplib::Server svr;
    svr.set_default_headers({
        {"Access-Control-Allow-Origin", "*"},
        {"Access-Control-Allow-Methods", "GET, POST, PUT, OPTIONS"},
        {"Access-Control-Allow-Headers", "Content-Type, Authorization"}
    });

    svr.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.status = 204;
    });

    // GET /users/check?name=...
    svr.Get("/users/check", [&](const httplib::Request& req, httplib::Response& res) {
        std::string name = req.get_param_value("name");
        uint32_t id = 0;
        bool taken = state.user_table.find(name, id);
        res.set_content(taken ? "{\"available\":false}" : "{\"available\":true}", "application/json");
    });

    // POST /signup
    svr.Post("/signup", [&](const httplib::Request& req, httplib::Response& res) {
        std::string user = get_json_str(req.body, "username");
        std::string pass = get_json_str(req.body, "password");
        if (user.empty() || user.size() >= MAX_USERNAME_LEN || pass.empty()) {
            res.status = 400;
            res.set_content("{\"error\":\"Invalid username or password.\"}", "application/json");
            return;
        }
        MutationRequest mreq{};
        mreq.type = REQ_SIGNUP;
        mreq.username = user;
        mreq.password_salt = random_u64();
        mreq.password_hash = hash_password(pass, mreq.password_salt);
        mreq.token = make_token();
        dispatch_mutation(state, mreq, res);
    });

    // POST /login
    svr.Post("/login", [&](const httplib::Request& req, httplib::Response& res) {
        std::string user = get_json_str(req.body, "username");
        std::string pass = get_json_str(req.body, "password");
        uint32_t uid = 0;
        if (!state.user_table.find(user, uid)) {
            res.status = 401;
            res.set_content("{\"error\":\"Invalid username or password.\"}", "application/json");
            return;
        }
        const UserHeader& hdr = state.users[uid].header;
        if (hash_password(pass, hdr.password_salt) != hdr.password_hash) {
            res.status = 401;
            res.set_content("{\"error\":\"Invalid username or password.\"}", "application/json");
            return;
        }
        std::string token = make_token();
        state.session_table.insert(token, uid);
        res.set_content("{\"student_id\":" + std::to_string(uid) +
                        ",\"token\":\"" + token + "\"" +
                        ",\"is_admin\":" + std::to_string(hdr.is_admin) + "}", "application/json");
    });

    // GET /ayahs/:id
    svr.Get("/ayahs/:id", [&](const httplib::Request& req, httplib::Response& res) {
        int id = std::stoi(req.path_params.at("id"));
        if (id < 0 || id >= (int)JUZ_AMMA_COUNT) {
            res.status = 404;
            res.set_content("{\"error\":\"Ayah not found.\"}", "application/json");
            return;
        }
        const AyahRecord& a = state.ayahs[id];
        res.set_content("{\"id\":" + std::to_string(a.global_id) +
                        ",\"surah\":" + std::to_string(a.surah_num) +
                        ",\"ayah\":" + std::to_string(a.ayah_num) +
                        ",\"text\":\"" + std::string(a.text) + "\"}", "application/json");
    });

    // POST /ayahs/:id/memorize (requires Authorization: Bearer <token>)
    svr.Post("/ayahs/:id/memorize", [&](const httplib::Request& req, httplib::Response& res) {
        std::string auth = req.get_header_value("Authorization");
        std::string token = (auth.rfind("Bearer ", 0) == 0) ? auth.substr(7) : "";
        uint32_t uid = 0;
        if (token.empty() || !state.session_table.find(token, uid)) {
            res.status = 401;
            res.set_content("{\"error\":\"Unauthorized.\"}", "application/json");
            return;
        }
        int aid = std::stoi(req.path_params.at("id"));
        if (aid < 0 || aid >= (int)JUZ_AMMA_COUNT) {
            res.status = 404;
            res.set_content("{\"error\":\"Ayah not found.\"}", "application/json");
            return;
        }
        MutationRequest mreq{};
        mreq.type = REQ_MEMORIZE;
        mreq.student_id = uid;
        mreq.ayah_id = (uint16_t)aid;
        dispatch_mutation(state, mreq, res);
    });

    std::cout << "HifzHub Week 12 server running on http://0.0.0.0:8080\n";
    svr.listen("0.0.0.0", 8080);

    state.queue.stop();
    worker.join();
    return 0;
}
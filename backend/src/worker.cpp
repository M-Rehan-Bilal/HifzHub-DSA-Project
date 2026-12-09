#include "../include/server_state.hpp"
#include <algorithm>
#include <ctime>

void run_worker(ServerState& state) {
    while (true) {
        MutationRequest* req = state.queue.pop();
        if (req == nullptr) break; // Server shutting down

        std::lock_guard<std::mutex> req_lock(req->mtx);

        if (state.config.system_lock_mode == 1) {
            req->http_status = 423;
            req->response_json = "{\"error\":\"System is in read-only maintenance mode.\"}";
        } else if (req->type == REQ_SIGNUP) {
            uint32_t existing_id = 0;
            if (state.config.allow_registrations == 0) {
                req->http_status = 403;
                req->response_json = "{\"error\":\"Registrations are currently closed.\"}";
            } else if (state.user_table.find(req->username, existing_id)) {
                req->http_status = 409;
                req->response_json = "{\"error\":\"Username is already taken.\"}";
            } else if (state.users.size() >= MAX_USERS) {
                req->http_status = 507;
                req->response_json = "{\"error\":\"Maximum student capacity reached.\"}";
            } else {
                uint32_t new_id = (uint32_t)state.users.size();
                UserDiskRecord rec{};
                rec.header.student_id = new_id;
                std::strncpy(rec.header.username, req->username.c_str(), MAX_USERNAME_LEN - 1);
                rec.header.password_hash = req->password_hash;
                rec.header.password_salt = req->password_salt;
                rec.header.points = 0;
                rec.header.submissions_left = state.config.max_submissions_per_window;
                rec.header.is_admin = (new_id == 0) ? 1 : 0; // First account is admin
                rec.header.window_start = (uint64_t)std::time(nullptr);

                if (state.storage.append_user(rec)) {
                    state.users.push_back(rec);
                    state.user_table.insert(req->username, new_id);
                    state.session_table.insert(req->token, new_id);
                    req->http_status = 201;
                    req->response_json = "{\"student_id\":" + std::to_string(new_id) +
                                         ",\"token\":\"" + req->token + "\"}";
                } else {
                    req->http_status = 500;
                    req->response_json = "{\"error\":\"Failed to write user to disk.\"}";
                }
            }
        } else if (req->type == REQ_MEMORIZE) {
            uint32_t uid = req->student_id;
            uint16_t aid = req->ayah_id;
            AyahProgress& p = state.progress[uid][aid];
            UserHeader& hdr = state.users[uid].header;

            if (p.status == STATUS_MEMORIZED) {
                req->http_status = 400;
                req->response_json = "{\"error\":\"Ayah is already memorized.\"}";
            } else {
                uint64_t now_sec = (uint64_t)std::time(nullptr);
                uint32_t now_min = (uint32_t)(now_sec / 60);

                // Award points only the first time it is memorized
                if (p.status == STATUS_NOT_MEMORIZED) {
                    hdr.points += state.config.points_per_new_ayah;
                }

                uint32_t base_mins = state.config.revision_intervals_days[0] * 1440;
                uint32_t penalty = (uint32_t)p.fail_count * state.config.weak_ayah_priority_boost;
                uint32_t delay = (base_mins > penalty + 60) ? (base_mins - penalty) : 60;

                p.status = STATUS_MEMORIZED;
                p.streak = 0;
                p.due_minutes = now_min + delay;
                state.users[uid].progress[aid] = p;

                HistoryRecord hrec{now_sec, uid, aid, EVENT_MEMORIZE, 1,
                                   state.config.revision_intervals_days[0], 0};

                state.storage.update_user_progress(uid, aid, hdr, p);
                state.storage.append_history(hrec);

                req->http_status = 200;
                req->response_json = "{\"status\":\"Memorized\",\"due_minutes\":" +
                                     std::to_string(p.due_minutes) +
                                     ",\"points\":" + std::to_string(hdr.points) + "}";
            }
        }

        req->done = true;
        req->cv.notify_one();
    }
}
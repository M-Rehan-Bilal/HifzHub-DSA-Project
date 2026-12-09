#pragma once
#include "models.hpp"
#include <string>
#include <vector>

class BinaryStorage {
public:
    explicit BinaryStorage(const std::string& data_dir);

    bool init_all(SystemConfig& cfg,
                  std::vector<AyahRecord>& ayahs,
                  std::vector<UserDiskRecord>& users);

    bool save_config(const SystemConfig& cfg);
    bool append_user(const UserDiskRecord& user);
    bool update_user_progress(uint32_t student_id, uint16_t ayah_id,
                              const UserHeader& header, const AyahProgress& prog);
    bool append_history(const HistoryRecord& rec);

private:
    std::string dir_;
    bool ensure_file_with_header(const std::string& path);
    bool load_or_create_config(SystemConfig& cfg);
    bool load_ayahs(std::vector<AyahRecord>& ayahs);
    bool load_users(std::vector<UserDiskRecord>& users);
};
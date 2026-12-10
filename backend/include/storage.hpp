#pragma once

#include "models.hpp"
#include <filesystem>
#include <vector>

class BinaryStorage {
public:
    explicit BinaryStorage(std::filesystem::path data_dir);

    bool init(SystemConfig& config, std::vector<AyahRecord>& ayahs,
              std::vector<UserDiskRecord>& users);
    bool append_user(const UserDiskRecord& user);
    bool save_memorization(const UserHeader& header, const AyahProgress& progress,
                           const HistoryRecord& history);

private:
    struct PendingMemorization;

    bool load_config(SystemConfig& config);
    bool load_ayahs(std::vector<AyahRecord>& ayahs);
    bool load_users(std::vector<UserDiskRecord>& users);
    bool recover_memorization();
    bool apply_memorization(const PendingMemorization& pending);

    std::filesystem::path dir_;
};

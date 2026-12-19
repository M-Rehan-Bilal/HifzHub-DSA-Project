#pragma once

#include "models.hpp"

#include <filesystem>
#include <vector>

class BinaryStorage
{
public:
    explicit BinaryStorage(std::filesystem::path data_dir);

    bool init(SystemConfig &config, std::vector<AyahRecord> &ayahs,
              std::vector<UserDiskRecord> &users);
    bool append_user(const UserDiskRecord &user);

    // Saves one student's header and one ayah entry, plus the history event, in one step.
    bool save_progress(const UserHeader &header, const AyahProgress &progress,
                       const HistoryRecord &event);

    // Replaces config.bin atomically (write a temp file, then rename).
    bool save_config(const SystemConfig &config);

    // Reads every record from history.log, in the order they were written.
    bool load_history(std::vector<HistoryRecord> &records);

private:
    struct PendingProgress;

    bool load_config(SystemConfig &config);
    bool load_ayahs(std::vector<AyahRecord> &ayahs);
    bool load_users(std::vector<UserDiskRecord> &users);
    bool recover_progress();
    bool apply_progress(const PendingProgress &pending);

    std::filesystem::path dir_;
};
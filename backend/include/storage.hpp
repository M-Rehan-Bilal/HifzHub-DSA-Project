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

    // Snapshot metadata is rebuilt from the index on startup.
    const std::vector<SnapshotHeader> &snapshots() const { return snapshots_; }
    bool save_snapshot(const UserDiskRecord &user, uint64_t timestamp, SnapshotHeader &result);
    bool load_snapshot(uint32_t snapshot_id, SnapshotPayload &payload) const;
    bool restore_snapshot(const UserDiskRecord &user, const HistoryRecord &event);

private:
    struct PendingRestore;
    bool load_snapshots(std::size_t user_count);
    bool recover_restore();
    bool apply_restore(const PendingRestore &pending);
    std::vector<SnapshotHeader> snapshots_;
    struct PendingProgress;

    bool load_config(SystemConfig &config);
    bool load_ayahs(std::vector<AyahRecord> &ayahs);
    bool load_users(std::vector<UserDiskRecord> &users);
    bool recover_progress();
    bool apply_progress(const PendingProgress &pending);

    std::filesystem::path dir_;
};
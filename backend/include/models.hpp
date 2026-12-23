#pragma once

#include <cstddef>
#include <cstdint>

// Revision intervals are whole minutes.
constexpr uint32_t MINUTES_PER_DAY = 1440;
constexpr uint32_t MIN_REVISION_DELAY_MINUTES = 1;
constexpr uint32_t MAX_REVISION_INTERVAL_MINUTES = 3650 * MINUTES_PER_DAY;
constexpr std::size_t REVISION_STEP_COUNT = 5;
constexpr std::size_t JUZ_AMMA_COUNT = 564;
constexpr uint8_t JUZ_AMMA_FIRST_SURAH = 78;
constexpr uint8_t JUZ_AMMA_LAST_SURAH = 114;
constexpr uint8_t LAST_SURAH_AYAH_COUNT = 6;
constexpr std::size_t DISPLAY_TEXT_BYTES = 384;
constexpr std::size_t NORMALIZED_TEXT_BYTES = 256;
constexpr std::size_t MAX_USERNAME_LEN = 24;
constexpr std::size_t MAX_USERS = 256;
constexpr std::size_t LEADERBOARD_SIZE = 10;
constexpr std::size_t PASSWORD_HASH_BYTES = 32;
constexpr std::size_t PASSWORD_SALT_BYTES = 16;

enum AyahStatus : uint8_t
{
    STATUS_NOT_MEMORIZED = 0,
    STATUS_MEMORIZED = 1,
    STATUS_FORGOTTEN = 2
};

constexpr std::size_t AYAH_STATUS_COUNT = STATUS_FORGOTTEN + 1;

enum EventType : uint8_t
{
    EVENT_MEMORIZE = 1,
    EVENT_QUIZ_PASS = 2,
    EVENT_QUIZ_FAIL = 3,
    EVENT_UNDO = 4,
    EVENT_RESET = 5,
    EVENT_RESTORE = 6
};

enum class RevisionResult : uint8_t
{
    None = 0,
    Pass = 1,
    Fail = 2
};
enum class HistoryResult : uint8_t
{
    Failure = 0,
    Success = 1
};
enum class UserRole : uint8_t
{
    Student = 0,
    Admin = 1
};
enum class ConfigFlag : uint8_t
{
    Disabled = 0,
    Enabled = 1
};
enum class FileVersion : uint32_t
{
    Initial = 1,
    AyahWithDisplayText = 2,
    ConfigMinutes = 3
};

#pragma pack(push, 1)
struct FileHeader
{
    char magic[4];
    FileVersion version;
    uint64_t record_count;
};

struct AyahRecord
{
    uint16_t global_id;
    uint8_t surah_num;
    uint8_t ayah_num;
    char text[DISPLAY_TEXT_BYTES];
    char normalized_text[NORMALIZED_TEXT_BYTES];
};

struct AyahProgress
{
    AyahStatus status;
    uint8_t streak;
    RevisionResult last_result;
    uint8_t fail_count;
    uint32_t due_minutes;
};

struct UserHeader
{
    uint32_t student_id;
    char username[MAX_USERNAME_LEN];
    uint8_t password_hash[PASSWORD_HASH_BYTES];
    uint8_t password_salt[PASSWORD_SALT_BYTES];
    uint32_t points;
    uint16_t submissions_left;
    UserRole is_admin;
    uint8_t reserved[5];
    uint64_t window_start;
};

struct UserDiskRecord
{
    UserHeader header;
    AyahProgress progress[JUZ_AMMA_COUNT];
};

struct HistoryRecord
{
    uint64_t timestamp;
    uint32_t student_id;
    uint16_t ayah_id;
    EventType event_type;
    HistoryResult result;
    uint32_t interval_days;    // Legacy history field.
    uint32_t interval_minutes; // Previously reserved, zero in legacy records.
};

struct HistoryIndexRecord
{
    uint32_t student_id;
    uint64_t first_offset;
    uint32_t record_count;
};

struct SnapshotIndexRecord
{
    uint32_t snapshot_id;
    uint32_t student_id;
    uint64_t timestamp;
    uint64_t offset;
    uint32_t bit_length;
};

// Snapshot contains only learning state, never credentials or quota.
struct SnapshotPayload
{
    AyahProgress progress[JUZ_AMMA_COUNT];
    uint32_t points;
};

struct SnapshotHeader
{
    SnapshotIndexRecord index;
    uint32_t original_size;
    uint32_t points;
    uint16_t memorized;
    uint16_t forgotten;
    uint8_t checksum[32]; // SHA-256 of the uncompressed payload
};

constexpr uint16_t WHOLE_PROGRESS = UINT16_MAX; // history event, not an ayah ID

struct SystemConfig
{
    uint32_t max_submissions_per_window = 15;
    uint32_t window_duration_seconds = 3600;
    uint32_t points_per_new_ayah = 10;
    uint32_t points_per_revision = 5;
    uint32_t weak_ayah_priority_boost = 50;
    uint32_t revision_intervals_minutes[REVISION_STEP_COUNT] = {1440, 4320, 10080, 20160, 43200};
    ConfigFlag allow_registrations = ConfigFlag::Enabled;
    ConfigFlag system_lock_mode = ConfigFlag::Disabled;
    uint8_t reserved[6]{};
};
#pragma pack(pop)

// Every revision interval must be at least as long as the previous one.
inline bool revision_ladder_ordered(const SystemConfig &config)
{
    for (std::size_t i = 1; i < REVISION_STEP_COUNT; ++i)
        if (config.revision_intervals_minutes[i] < config.revision_intervals_minutes[i - 1])
            return false;
    return true;
}

static_assert(sizeof(FileHeader) == 16);
static_assert(sizeof(AyahRecord) == 644);
static_assert(sizeof(AyahProgress) == 8);
static_assert(sizeof(UserHeader) == 96);
static_assert(sizeof(UserDiskRecord) == 96 + JUZ_AMMA_COUNT * 8);
static_assert(sizeof(HistoryRecord) == 24);
static_assert(sizeof(HistoryIndexRecord) == 16);
static_assert(sizeof(SnapshotIndexRecord) == 28);
static_assert(sizeof(SystemConfig) == 48);
static_assert(sizeof(SnapshotPayload) == 4516);
static_assert(sizeof(SnapshotHeader) == 72);
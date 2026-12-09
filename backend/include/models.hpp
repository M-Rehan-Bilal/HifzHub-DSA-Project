#pragma once
#include <cstdint>
#include <cstring>

// Core Constants
constexpr uint32_t JUZ_AMMA_COUNT = 564;
constexpr size_t AYAH_TEXT_BUF = 256;
constexpr size_t MAX_USERNAME_LEN = 24;
constexpr size_t MAX_USERS = 256;

// Ayah Statuses
enum AyahStatus : uint8_t {
    STATUS_NOT_MEMORIZED = 0,
    STATUS_MEMORIZED = 1,
    STATUS_FORGOTTEN = 2
};

// History Event Types
enum EventType : uint8_t {
    EVENT_MEMORIZE = 1,
    EVENT_QUIZ_PASS = 2,
    EVENT_QUIZ_FAIL = 3,
    EVENT_UNDO = 4,
    EVENT_RESET = 5,
    EVENT_RESTORE = 6
};

#pragma pack(push, 1)

// 16-byte header at the start of every .bin and .log file
struct FileHeader {
    char magic[4];          // "HFZH"
    uint32_t version;       // 1
    uint64_t record_count;  // Number of fixed-size records
};

// ayahs.bin record (644 bytes)
// Replace AyahRecord inside #pragma pack(push, 1):
struct AyahRecord {
    uint16_t global_id;             // 0..563
    uint8_t surah_num;              // 78..114
    uint8_t ayah_num;               // 1..46
    char text[AYAH_TEXT_BUF];       // 256 bytes (normalized Arabic text)
};

// 8-byte per-ayah progress entry inside users.bin
struct AyahProgress {
    uint8_t status;         // AyahStatus (0, 1, 2)
    uint8_t streak;         // Consecutive correct revisions (0..5+)
    uint8_t last_result;    // 0 = none, 1 = pass, 2 = fail
    uint8_t fail_count;     // Cumulative wrong answers (capped at 255)
    uint32_t due_minutes;   // Epoch minutes when next revision is due
};

// users.bin header per student (64 bytes)
struct UserHeader {
    uint32_t student_id;
    char username[MAX_USERNAME_LEN];
    uint64_t password_hash;
    uint64_t password_salt;
    uint32_t points;
    uint16_t submissions_left;
    uint8_t is_admin;       // 1 = admin, 0 = student
    uint8_t reserved[5];    // Pads struct to exact 64 bytes
    uint64_t window_start;  // Unix timestamp (seconds) of rate-limit window
};

// Full fixed-size record in users.bin: 64 + (564 * 8) = 4,576 bytes
struct UserDiskRecord {
    UserHeader header;
    AyahProgress progress[JUZ_AMMA_COUNT];
};

// history.log record (24 bytes, append-only)
struct HistoryRecord {
    uint64_t timestamp;     // Unix timestamp (seconds)
    uint32_t student_id;
    uint16_t ayah_id;
    uint8_t event_type;     // EventType
    uint8_t result;         // 1 = success/pass, 0 = fail
    uint32_t interval_days; // Scheduled interval in days
    uint32_t reserved;      // Pads struct to exact 24 bytes
};

// history.idx record (16 bytes)
struct HistoryIndexRecord {
    uint32_t student_id;
    uint64_t first_offset;
    uint32_t record_count;
};

// snapshots.idx record (28 bytes)
struct SnapshotIndexRecord {
    uint32_t snapshot_id;
    uint32_t student_id;
    uint64_t timestamp;
    uint64_t offset;
    uint32_t bit_length;
};

// config.bin record (48 bytes)
struct SystemConfig {
    uint32_t max_submissions_per_window; // Default: 15
    uint32_t window_duration_seconds;    // Default: 3600
    uint32_t points_per_new_ayah;        // Default: 10
    uint32_t points_per_revision;        // Default: 5
    uint32_t weak_ayah_priority_boost;   // Default: 50 (minutes)
    uint32_t revision_intervals_days[5]; // Default: {1, 3, 7, 14, 30}
    uint8_t allow_registrations;         // Default: 1
    uint8_t system_lock_mode;            // Default: 0
    uint8_t padding[6];                  // Pads struct to exact 48 bytes
};

#pragma pack(pop)

static_assert(sizeof(FileHeader) == 16, "FileHeader must be 16 bytes");
static_assert(sizeof(AyahRecord) == 260, "AyahRecord must be 260 bytes");
static_assert(sizeof(AyahProgress) == 8, "AyahProgress must be 8 bytes");
static_assert(sizeof(UserHeader) == 64, "UserHeader must be 64 bytes");
static_assert(sizeof(UserDiskRecord) == 4576, "UserDiskRecord must be 4576 bytes");
static_assert(sizeof(HistoryRecord) == 24, "HistoryRecord must be 24 bytes");
static_assert(sizeof(SystemConfig) == 48, "SystemConfig must be 48 bytes");
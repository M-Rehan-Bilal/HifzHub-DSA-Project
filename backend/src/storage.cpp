#include "storage.hpp"

#include <cstring>
#include <fstream>
#include <utility>

namespace
{

    namespace fs = std::filesystem;

    constexpr FileHeader EMPTY_DATA_HEADER{
        {'H', 'F', 'Z', 'H'}, FileVersion::Initial, 0};

    constexpr uint64_t SINGLE_RECORD = 1;

    constexpr auto READ_WRITE =
        std::ios::binary | std::ios::in | std::ios::out;

#pragma pack(push, 1)

    struct LegacyAyahRecord
    {
        uint16_t global_id;
        uint8_t surah_num;
        uint8_t ayah_num;
        char text[NORMALIZED_TEXT_BYTES];
    };

#pragma pack(pop)

    // Read a fixed-size binary record
    template <typename T>
    bool read_record(std::istream &in, T &record)
    {
        return bool(in.read(
            reinterpret_cast<char *>(&record),
            sizeof(record)));
    }

    // Write a fixed-size binary record
    template <typename T>
    bool write_record(std::ostream &out, const T &record)
    {
        return bool(out.write(
            reinterpret_cast<const char *>(&record),
            sizeof(record)));
    }

    // Create a file header
    FileHeader make_data_header(uint64_t count)
    {
        FileHeader header = EMPTY_DATA_HEADER;
        header.record_count = count;
        return header;
    }

    // Read and validate a file header
    bool read_header(std::istream &in, FileHeader &header)
    {
        return read_record(in, header) &&
               std::memcmp(
                   header.magic,
                   EMPTY_DATA_HEADER.magic,
                   sizeof(header.magic)) == 0;
    }

    // Calculate the byte offset of a fixed-size record
    template <typename T>
    std::streamoff record_offset(uint64_t index)
    {
        return sizeof(FileHeader) + index * sizeof(T);
    }

    // Check whether the file contains enough bytes
    bool has_records(std::istream &in,
                     std::streamoff minimum_size)
    {
        in.seekg(0, std::ios::end);

        const auto size = in.tellg();

        in.seekg(sizeof(FileHeader));

        return in && size >= minimum_size;
    }

    // Create a binary file if it does not already exist
    bool create_file(const fs::path &path,
                     uint64_t count = 0)
    {
        if (fs::exists(path))
            return true;

        std::ofstream out(path, std::ios::binary);

        const FileHeader header = make_data_header(count);

        if (!write_record(out, header))
            return false;

        out.close();

        return bool(out);
    }

    // Update the record count inside the file header
    bool write_count(std::ostream &out, uint64_t count)
    {
        out.seekp(offsetof(FileHeader, record_count));

        return write_record(out, count) &&
               bool(out.flush());
    }

} // namespace

// Temporary record used for interrupted-write recovery

#pragma pack(push, 1)

struct BinaryStorage::PendingProgress
{
    UserHeader header;
    AyahProgress progress;
    HistoryRecord history;
    uint64_t history_index;
};

#pragma pack(pop)

// Constructor

BinaryStorage::BinaryStorage(fs::path data_dir)
    : dir_(std::move(data_dir)) {}

// Initialize binary storage

bool BinaryStorage::init(
    SystemConfig &config,
    std::vector<AyahRecord> &ayahs,
    std::vector<UserDiskRecord> &users)
{
    if (!load_ayahs(ayahs) ||
        !load_config(config) ||
        !create_file(dir_ / "users.bin") ||
        !create_file(dir_ / "history.log"))
    {
        return false;
    }

    std::ifstream history(
        dir_ / "history.log",
        std::ios::binary);

    FileHeader header{};

    if (!read_header(history, header) ||
        header.version != FileVersion::Initial ||
        header.record_count >
            (fs::file_size(dir_ / "history.log") -
             sizeof(FileHeader)) /
                sizeof(HistoryRecord))
    {
        return false;
    }

    history.close();

    return recover_progress() &&
           load_users(users);
}

// Load system configuration

bool BinaryStorage::load_config(SystemConfig &config)
{
    const auto path = dir_ / "config.bin";

    if (!fs::exists(path))
        return save_config(config);

    std::ifstream in(path, std::ios::binary);
    FileHeader header{};
    if (!read_header(in, header) || header.record_count != SINGLE_RECORD ||
        (header.version != FileVersion::Initial && header.version != FileVersion::ConfigMinutes) ||
        !read_record(in, config) ||
        config.max_submissions_per_window < 1 || config.max_submissions_per_window > 10000 ||
        config.window_duration_seconds < 1 || config.window_duration_seconds > 86400 ||
        config.points_per_new_ayah > 10000 || config.points_per_revision > 10000 ||
        config.weak_ayah_priority_boost > 1440 ||
        config.allow_registrations > ConfigFlag::Enabled ||
        config.system_lock_mode > ConfigFlag::Enabled)
        return false;
    in.close();

    // Version 1 stored whole days. A legacy zero meant a 60-minute delay.
    // Convert once and persist version 3 before accepting any requests.
    const bool legacy = header.version == FileVersion::Initial;
    for (auto &interval : config.revision_intervals_minutes)
    {
        if (legacy)
        {
            const uint64_t minutes = interval == 0 ? 60 : uint64_t(interval) * MINUTES_PER_DAY;
            if (minutes > MAX_REVISION_INTERVAL_MINUTES)
                return false;
            interval = static_cast<uint32_t>(minutes);
        }
        if (interval < MIN_REVISION_DELAY_MINUTES || interval > MAX_REVISION_INTERVAL_MINUTES)
            return false;
    }
    return !legacy || save_config(config);
}

// Save system configuration (atomic: temp file, then rename).
bool BinaryStorage::save_config(const SystemConfig &config)
{
    for (const auto interval : config.revision_intervals_minutes)
        if (interval < MIN_REVISION_DELAY_MINUTES || interval > MAX_REVISION_INTERVAL_MINUTES)
            return false;

    const auto temp = dir_ / "config.tmp";
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    FileHeader header = make_data_header(SINGLE_RECORD);
    header.version = FileVersion::ConfigMinutes;
    if (!write_record(out, header) || !write_record(out, config))
        return false;
    out.close();
    if (!out)
        return false;
    std::error_code ec;
    fs::rename(temp, dir_ / "config.bin", ec);
    return !ec;
}

bool BinaryStorage::load_history(std::vector<HistoryRecord> &records)
{
    std::ifstream in(dir_ / "history.log", std::ios::binary);

    FileHeader header{};
    if (!read_header(in, header) || header.version != FileVersion::Initial)
        return false;

    records.resize(header.record_count);
    for (auto &record : records)
    {
        if (!read_record(in, record))
            return false;
    }
    return true;
}

// Load all ayat from ayahs.bin

bool BinaryStorage::load_ayahs(
    std::vector<AyahRecord> &ayahs)
{
    std::ifstream in(
        dir_ / "ayahs.bin",
        std::ios::binary);

    FileHeader header{};

    if (!read_header(in, header) ||
        header.record_count != JUZ_AMMA_COUNT ||
        (header.version != FileVersion::Initial &&
         header.version != FileVersion::AyahWithDisplayText))
    {
        return false;
    }

    ayahs.resize(JUZ_AMMA_COUNT);

    unsigned previous_surah = JUZ_AMMA_FIRST_SURAH - 1;
    unsigned previous_ayah = 0;

    for (std::size_t id = 0; id < ayahs.size(); ++id)
    {

        auto &ayah = ayahs[id];

        // Read the updated 644-byte record
        if (header.version ==
            FileVersion::AyahWithDisplayText)
        {

            if (!read_record(in, ayah))
                return false;
        }
        else
        {

            // Support the original 260-byte record
            LegacyAyahRecord old{};

            if (!read_record(in, old))
                return false;

            ayah.global_id = old.global_id;
            ayah.surah_num = old.surah_num;
            ayah.ayah_num = old.ayah_num;

            std::memcpy(
                ayah.text,
                old.text,
                sizeof(old.text));

            std::memcpy(
                ayah.normalized_text,
                old.text,
                sizeof(old.text));
        }

        // Verify correct ayah ordering
        const bool next_ayah =
            ayah.surah_num == previous_surah &&
            ayah.ayah_num == previous_ayah + 1;

        const bool next_surah =
            ayah.surah_num == previous_surah + 1 &&
            ayah.ayah_num == 1;

        // Validate the ayah record
        if (ayah.global_id != id ||
            ayah.surah_num < JUZ_AMMA_FIRST_SURAH ||
            ayah.surah_num > JUZ_AMMA_LAST_SURAH ||
            (!next_ayah && !next_surah) ||
            ayah.text[0] == '\0' ||
            ayah.normalized_text[0] == '\0' ||
            !std::memchr(
                ayah.text,
                '\0',
                sizeof(ayah.text)) ||
            !std::memchr(
                ayah.normalized_text,
                '\0',
                sizeof(ayah.normalized_text)))
        {
            return false;
        }

        previous_surah = ayah.surah_num;
        previous_ayah = ayah.ayah_num;
    }

    return previous_surah == JUZ_AMMA_LAST_SURAH &&
           previous_ayah == LAST_SURAH_AYAH_COUNT &&
           in.peek() == std::char_traits<char>::eof();
}

// Load existing students from users.bin

bool BinaryStorage::load_users(
    std::vector<UserDiskRecord> &users)
{
    std::ifstream in(
        dir_ / "users.bin",
        std::ios::binary);

    FileHeader header{};

    if (!read_header(in, header) ||
        header.version != FileVersion::Initial ||
        header.record_count > MAX_USERS)
    {
        return false;
    }

    users.resize(header.record_count);

    for (std::size_t id = 0; id < users.size(); ++id)
    {

        auto &user = users[id];

        // Validate student information
        if (!read_record(in, user) ||
            user.header.student_id != id ||
            user.header.username[0] == '\0' ||
            !std::memchr(
                user.header.username,
                '\0',
                sizeof(user.header.username)) ||
            user.header.is_admin > UserRole::Admin)
        {
            return false;
        }

        // Validate all 564 progress entries
        for (const auto &progress : user.progress)
        {

            if (progress.status > STATUS_FORGOTTEN)
                return false;
        }
    }

    return true;
}

// Append a newly registered student

bool BinaryStorage::append_user(
    const UserDiskRecord &user)
{
    std::fstream out(
        dir_ / "users.bin",
        READ_WRITE);

    FileHeader header{};

    if (!read_header(out, header) ||
        header.version != FileVersion::Initial ||
        header.record_count != user.header.student_id ||
        header.record_count >= MAX_USERS)
    {
        return false;
    }

    // Move directly to the new student's record position
    out.seekp(
        record_offset<UserDiskRecord>(header.record_count));

    // Write the student before increasing the record count
    return write_record(out, user) &&
           bool(out.flush()) &&
           write_count(out, header.record_count + 1);
}

// Save a progress change (memorize, quiz answer, or undo)

bool BinaryStorage::save_progress(
    const UserHeader &header,
    const AyahProgress &progress,
    const HistoryRecord &history)
{
    const auto path = dir_ / "memorization.pending";

    if (fs::exists(path))
        return false;

    std::ifstream log(
        dir_ / "history.log",
        std::ios::binary);

    FileHeader log_header{};

    if (!read_header(log, log_header) ||
        log_header.version != FileVersion::Initial)
    {
        return false;
    }

    log.close();

    const auto temp = dir_ / "memorization.tmp";

    const PendingProgress pending{
        header,
        progress,
        history,
        log_header.record_count};

    std::ofstream out(temp, std::ios::binary);

    const FileHeader pending_header =
        make_data_header(SINGLE_RECORD);

    if (!write_record(out, pending_header) ||
        !write_record(out, pending))
    {
        return false;
    }

    out.close();

    if (!out)
        return false;

    fs::rename(temp, path);

    // Apply the changes and remove the recovery file
    return apply_progress(pending) &&
           fs::remove(path);
}

// Recover an interrupted progress change

bool BinaryStorage::recover_progress()
{
    const auto path = dir_ / "memorization.pending";

    if (!fs::exists(path))
        return true;

    std::ifstream in(path, std::ios::binary);

    FileHeader header{};
    PendingProgress pending{};

    if (!read_header(in, header) ||
        header.version != FileVersion::Initial ||
        header.record_count != SINGLE_RECORD ||
        !read_record(in, pending))
    {
        return false;
    }

    in.close();

    return apply_progress(pending) &&
           fs::remove(path);
}

// Apply progress changes to users.bin and history.log

bool BinaryStorage::apply_progress(
    const PendingProgress &pending)
{
    const auto &event = pending.history;

    const bool known_event =
        event.event_type == EVENT_MEMORIZE ||
        event.event_type == EVENT_QUIZ_PASS ||
        event.event_type == EVENT_QUIZ_FAIL ||
        event.event_type == EVENT_UNDO ||
        event.event_type == EVENT_RESET;

    // Validate the pending operation
    if (event.student_id != pending.header.student_id ||
        event.ayah_id >= JUZ_AMMA_COUNT ||
        !known_event ||
        pending.progress.status > STATUS_FORGOTTEN)
    {
        return false;
    }

    std::fstream users(
        dir_ / "users.bin",
        READ_WRITE);

    std::fstream history(
        dir_ / "history.log",
        READ_WRITE);

    FileHeader users_header{};
    FileHeader history_header{};

    // Validate both binary files
    if (!read_header(users, users_header) ||
        !read_header(history, history_header) ||
        users_header.version != FileVersion::Initial ||
        history_header.version != FileVersion::Initial ||
        users_header.record_count > MAX_USERS ||
        event.student_id >= users_header.record_count ||
        !has_records(
            users,
            record_offset<UserDiskRecord>(
                users_header.record_count)) ||
        history_header.record_count < pending.history_index ||
        history_header.record_count - pending.history_index > 1)
    {
        return false;
    }

    // Calculate the student's record offset
    const auto user_offset =
        record_offset<UserDiskRecord>(event.student_id);

    // Update the student header (including points and quiz allowance)
    users.seekp(user_offset);

    if (!write_record(users, pending.header))
        return false;

    // Move directly to the required ayah progress entry
    users.seekp(
        user_offset +
        sizeof(UserHeader) +
        event.ayah_id * sizeof(AyahProgress));

    // Update only the required 8-byte progress entry
    if (!write_record(users, pending.progress) ||
        !users.flush())
    {
        return false;
    }

    // Prevent duplicate history events during recovery
    if (history_header.record_count > pending.history_index)
        return true;

    // Append the history event
    history.seekp(
        record_offset<HistoryRecord>(pending.history_index));

    return write_record(history, event) &&
           bool(history.flush()) &&
           write_count(
               history,
               history_header.record_count + 1);
}
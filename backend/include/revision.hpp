#pragma once

#include "models.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <queue>
#include <random>
#include <stack>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <list>

// ---- Constants --------------------------------------------------------------

constexpr std::size_t RECENT_EVENT_LIMIT = 20;

// ---- Revision heap entry ----------------------------------------------------

struct RevisionEntry
{
    uint32_t due_minutes;
    uint16_t ayah_id;

    // Ordered by due time, then ayah id, so the earliest entry is on top.
    bool operator>(const RevisionEntry &other) const
    {
        if (due_minutes != other.due_minutes)
            return due_minutes > other.due_minutes;
        return ayah_id > other.ayah_id;
    }
};

// A binary min-heap: top() is the revision due soonest.
using RevisionQueue = std::priority_queue<RevisionEntry, std::vector<RevisionEntry>,
                                          std::greater<RevisionEntry>>;

// ---- Undo entry -------------------------------------------------------------

struct UndoEntry
{
    uint16_t ayah_id;
    AyahProgress before;       // state to restore
    AyahProgress after;        // state the memorize click produced
    uint32_t points_awarded;   // points this click added, taken back on undo
    uint64_t progress_version; // invalidates old undo entries even if due times match
};

// ---- In-memory state per student (never written to disk) --------------------
// Stored in ServerState::runtime, at the same index as the student in users.

struct StudentRuntime
{
    RevisionQueue revisions;
    std::stack<UndoEntry> undo;
    std::list<HistoryRecord> recent; // newest first, at most RECENT_EVENT_LIMIT
    int quiz_ayah = -1;              // ayah in the open quiz, -1 if none
    int quiz_blank = -1;             // hidden word, as an index into the normalized words
    uint32_t quiz_due_minutes = 0;
    std::string quiz_id; // unique challenge ID, not the answer
    std::array<uint64_t, JUZ_AMMA_COUNT> progress_version{};
    uint64_t window_submissions_used = 0;

    void clear_quiz()
    {
        quiz_ayah = -1;
        quiz_blank = -1;
        quiz_due_minutes = 0;
        quiz_id.clear();
    }
};

// Caller holds the state mutex exclusively. Only obsolete entries are discarded.
inline const UndoEntry *latest_undo(const UserDiskRecord &user, StudentRuntime &runtime)
{
    while (!runtime.undo.empty())
    {
        const auto &entry = runtime.undo.top();
        const auto &current = user.progress[entry.ayah_id];
        if (runtime.progress_version[entry.ayah_id] == entry.progress_version &&
            current.status == entry.after.status && current.due_minutes == entry.after.due_minutes)
            return &entry;
        runtime.undo.pop();
    }
    return nullptr;
}

// Five successful revisions complete the initial cycle.
inline bool revision_cycle_complete(const AyahProgress &progress)
{
    return progress.status == STATUS_MEMORIZED && progress.streak >= REVISION_STEP_COUNT;
}

// ---- Time -------------------------------------------------------------------

inline uint64_t now_seconds() { return static_cast<uint64_t>(std::time(nullptr)); }
inline uint32_t now_minutes() { return static_cast<uint32_t>(now_seconds() / 60); }

// Compute the effective quota from current configuration and consumed answers.
struct QuizAllowance
{
    uint64_t used;
    uint32_t remaining;
    uint64_t resets_at; // 0 means next accepted answer starts a new window
};
inline QuizAllowance quiz_allowance(const UserHeader &header, const StudentRuntime &runtime,
                                    const SystemConfig &config, uint64_t now)
{
    const bool expired = now >= header.window_start &&
                         now - header.window_start >= config.window_duration_seconds;
    const uint64_t used = expired ? 0 : runtime.window_submissions_used;
    const uint32_t remaining = used >= config.max_submissions_per_window ? 0 : config.max_submissions_per_window - static_cast<uint32_t>(used);
    return {used, remaining, expired ? 0 : header.window_start + config.window_duration_seconds};
}

// Store a tagged little-endian consumed count in the existing five reserved
// UserHeader bytes; no offset or record size changes. Legacy records have no tag.
inline bool has_saved_quiz_usage(const UserHeader &header)
{
    return header.reserved[4] == 0xA7;
}
inline uint32_t saved_quiz_usage(const UserHeader &header)
{
    uint32_t count = 0;
    for (unsigned i = 0; i < 4; ++i)
        count |= uint32_t(header.reserved[i]) << (8 * i);
    return count;
}
inline void save_quiz_usage(UserHeader &header, uint32_t count)
{
    for (unsigned i = 0; i < 4; ++i)
        header.reserved[i] = uint8_t(count >> (8 * i));
    header.reserved[4] = 0xA7;
}

// ---- Scheduling -------------------------------------------------------------

// Ladder step after `streak` correct answers, capped at the last step.
inline uint32_t interval_minutes_for_streak(const SystemConfig &config, uint8_t streak)
{
    const std::size_t step = std::min<std::size_t>(streak, REVISION_STEP_COUNT - 1);
    return config.revision_intervals_minutes[step];
}

// due = now + max(1, interval - fail_count * boost), all in minutes.
inline uint32_t schedule_due(uint64_t now_sec, uint32_t interval_minutes,
                             uint8_t fail_count, uint32_t boost)
{
    const int64_t interval = int64_t(interval_minutes);
    const int64_t penalty = int64_t(fail_count) * boost;
    const int64_t delay = std::max<int64_t>(MIN_REVISION_DELAY_MINUTES, interval - penalty);
    // Round up to a minute boundary; never schedule early.
    const int64_t due = int64_t(now_sec / 60 + (now_sec % 60 != 0)) + delay;
    return static_cast<uint32_t>(std::min<int64_t>(due, UINT32_MAX));
}

// Format the actual minute-based scheduled delay, including priority boosts.
inline std::string revision_delay_text(uint32_t due_minutes, uint64_t now_sec)
{
    const uint64_t now_min = now_sec / 60 + (now_sec % 60 != 0);
    uint64_t minutes = due_minutes > now_min ? due_minutes - now_min : 0;
    const uint64_t days = minutes / 1440;
    const uint64_t hours = (minutes % 1440) / 60;
    minutes %= 60;
    std::string text;
    auto append = [&](uint64_t n, const char *unit)
    {
        if (!n)
            return;
        if (!text.empty())
            text += " ";
        text += std::to_string(n) + " " + unit + (n == 1 ? "" : "s");
    };
    append(days, "day");
    append(hours, "hour");
    append(minutes, "minute");
    return text.empty() ? "0 minutes" : text;
}

// ---- Lazy deletion ----------------------------------------------------------

// An entry is current only while its ayah is still Memorized and due at the stored time.
inline bool is_current(const AyahProgress &progress, const RevisionEntry &entry)
{
    return progress.status == STATUS_MEMORIZED && progress.due_minutes == entry.due_minutes;
}

// Pops stale entries from the top until a current one (or nothing) is left.
inline void discard_stale(const UserDiskRecord &user, RevisionQueue &queue)
{
    while (!queue.empty() && !is_current(user.progress[queue.top().ayah_id], queue.top()))
    {
        queue.pop();
    }
}

// ---- UTF-8 ------------------------------------------------------------------

inline std::u32string decode_utf8(std::string_view text)
{
    std::u32string out;
    std::size_t i = 0;
    while (i < text.size())
    {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::size_t len = 1;
        char32_t cp = lead;
        if (lead >= 0xC2 && lead <= 0xDF)
        {
            len = 2;
            cp = lead & 0x1F;
        }
        else if (lead >= 0xE0 && lead <= 0xEF)
        {
            len = 3;
            cp = lead & 0x0F;
        }
        else if (lead >= 0xF0 && lead <= 0xF4)
        {
            len = 4;
            cp = lead & 0x07;
        }
        else if (lead >= 0x80)
        {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        bool valid = i + len <= text.size();
        for (std::size_t k = 1; valid && k < len; ++k)
        {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80)
            {
                valid = false;
                break;
            }
            cp = (cp << 6) | (next & 0x3F);
        }
        if (!valid || (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
            (len == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

inline std::string encode_utf8(const std::u32string &text)
{
    std::string out;
    for (char32_t cp : text)
    {
        if (cp < 0x80)
        {
            out += static_cast<char>(cp);
        }
        else if (cp < 0x800)
        {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000)
        {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
        else
        {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

// ---- Answer normalization (display text remains unchanged) ----------------

// Harakat, tatweel, pause marks and invisible join controls are ignored for grading.
inline bool is_ignored_mark(char32_t c)
{
    return (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) ||
           c == 0x0670 || c == 0x0640 || (c >= 0x06D6 && c <= 0x06ED) ||
           c == 0x200C || c == 0x200D || c == 0xFEFF;
}

// Alef variants count as one letter, and alef maksura counts as ya.
inline char32_t normalize_letter(char32_t c)
{
    switch (c)
    {
    case 0x0622:
    case 0x0623:
    case 0x0625:
    case 0x0671:
        return 0x0627; // alef forms
    case 0x0649:
        return 0x064A; // alef maksura
    default:
        return c;
    }
}

// Splits on ASCII whitespace and drops empty pieces.
inline std::vector<std::string> split_words(std::string_view text)
{
    std::vector<std::string> words;
    std::string current;
    for (char c : text)
    {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        {
            if (!current.empty())
            {
                words.push_back(current);
                current.clear();
            }
        }
        else
        {
            current += c;
        }
    }
    if (!current.empty())
        words.push_back(current);
    return words;
}

// Normalizes one word. Returns "" when nothing is left (for example, a lone mark).
inline std::string normalize_word(std::string_view word)
{
    std::u32string out;
    for (char32_t c : decode_utf8(word))
    {
        // A decomposed hamza on ya/waw represents the same letter as ئ/ؤ.
        if (c == 0x0654 && !out.empty())
        {
            if (out.back() == 0x064A)
                out.back() = 0x0626;
            else if (out.back() == 0x0648)
                out.back() = 0x0624;
        }
        if (is_ignored_mark(c))
            continue;
        out.push_back(normalize_letter(c));
    }
    return encode_utf8(out);
}

// Normalize input for server-side grading; the display copy is authoritative.
inline std::string normalize_answer(std::string_view input)
{
    std::string result;
    for (const auto &word : split_words(input))
    {
        const std::string normalized = normalize_word(word);
        if (normalized.empty())
            continue;
        if (!result.empty())
            result += ' ';
        result += normalized;
    }
    return result;
}

// Reject invalid input without consuming a graded revision attempt.
inline bool valid_revision_answer(std::string_view input)
{
    const auto normalized = decode_utf8(normalize_answer(input));
    if (normalized.empty())
        return false;
    for (char32_t c : normalized)
        if (!((c >= 0x0621 && c <= 0x063A) || (c >= 0x0641 && c <= 0x064A)))
            return false;
    return true;
}

// Accept the original Uthmani form plus selected whole-word standard forms.
// Never remove arbitrary alefs from an answer: that would equate different words.
inline bool revision_answer_matches(std::string_view typed, std::string_view display_word)
{
    const auto answer = normalize_answer(typed);
    const auto expected = normalize_word(display_word);
    if (answer == expected)
        return true;
    static constexpr std::pair<std::string_view, std::string_view> variants[] = {
        {u8"الملئكة", u8"الملائكة"},
        {u8"ملئكة", u8"ملائكة"},
        {u8"السموت", u8"السماوات"},
        {u8"السماوت", u8"السماوات"},
        {u8"الصلوة", u8"الصلاة"},
        {u8"صلوة", u8"صلاة"},
        {u8"الزكوة", u8"الزكاة"},
        {u8"الحيوة", u8"الحياة"},
        {u8"حيوة", u8"حياة"},
        {u8"ابرهم", u8"ابراهيم"},
        {u8"ابرهم", u8"ابرهيم"},
        {u8"ابرهيم", u8"ابراهيم"},
    };
    for (const auto &pair : variants)
        if ((expected == pair.first && answer == pair.second) ||
            (expected == pair.second && answer == pair.first))
            return true;

    // A marked superscript alef directly before hamza (e.g. لَٰٓئِ) may
    // be written as a full alef in ordinary spelling. Expand only that position.
    const auto raw = decode_utf8(display_word);
    std::u32string expanded;
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        const auto c = raw[i];
        if (c == 0x0670)
        {
            std::size_t j = i + 1;
            while (j < raw.size() && is_ignored_mark(raw[j]))
                ++j;
            if (j < raw.size() && (raw[j] == 0x0626 || raw[j] == 0x0621) &&
                !expanded.empty() && expanded.back() != 0x0627)
                expanded.push_back(0x0627);
            continue;
        }
        if (!is_ignored_mark(c))
            expanded.push_back(normalize_letter(c));
    }
    return answer == normalize_word(encode_utf8(expanded));
}

// ---- Fill-in-the-blank helpers ----------------------------------------------

// Positions (in display words) of the words that have a normalized form.
// The same positions are used to generate the question and grade it.
inline std::vector<std::size_t> answerable_positions(std::string_view display_text)
{
    std::vector<std::size_t> positions;
    const auto words = split_words(display_text);
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        if (valid_revision_answer(words[i]))
            positions.push_back(i);
    }
    return positions;
}

// The display text with the blank-th answerable word replaced by a gap.
inline std::string masked_text(std::string_view display_text, std::size_t blank)
{
    const auto words = split_words(display_text);
    const std::size_t hidden = answerable_positions(display_text)[blank];
    std::string out;
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        if (i > 0)
            out += ' ';
        out += (i == hidden) ? std::string("____") : words[i];
    }
    return out;
}

// A uniform random number in [0, count). count must be > 0.
inline std::size_t random_index(std::size_t count)
{
    static std::mt19937 engine{std::random_device{}()};
    return std::uniform_int_distribution<std::size_t>(0, count - 1)(engine);
}
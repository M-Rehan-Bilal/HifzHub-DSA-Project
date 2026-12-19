#pragma once

#include "models.hpp"

#include <algorithm>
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
#include <list>

// ---- Constants --------------------------------------------------------------

constexpr uint32_t MINUTES_PER_DAY = 1440;
constexpr uint32_t MIN_REVISION_DELAY_MINUTES = 60;
constexpr std::size_t REVISION_STEP_COUNT = 5; // the ladder has five steps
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
    AyahProgress before;     // state to restore
    AyahProgress after;      // state the memorize click produced
    uint32_t points_awarded; // points this click added, taken back on undo
};

// ---- In-memory state per student (never written to disk) --------------------
// Stored in ServerState::runtime, at the same index as the student in users.

struct StudentRuntime
{
    RevisionQueue revisions;
    std::stack<UndoEntry> undo;
    std::list<HistoryRecord> recent; // newest first, at most RECENT_EVENT_LIMIT
    int quiz_ayah = -1;  // ayah in the open quiz, -1 if none
    int quiz_blank = -1; // hidden word, as an index into the normalized words
};

// ---- Time -------------------------------------------------------------------

inline uint64_t now_seconds() { return static_cast<uint64_t>(std::time(nullptr)); }
inline uint32_t now_minutes() { return static_cast<uint32_t>(now_seconds() / 60); }

// ---- Scheduling -------------------------------------------------------------

// Ladder step after `streak` correct answers, capped at the last step.
inline uint32_t interval_days_for_streak(const SystemConfig &config, uint8_t streak)
{
    const std::size_t step = std::min<std::size_t>(streak, REVISION_STEP_COUNT - 1);
    return config.revision_intervals_days[step];
}

// due = now + max(60, interval - fail_count * boost), all in minutes.
inline uint32_t schedule_due(uint64_t now_sec, uint32_t interval_days,
                             uint8_t fail_count, uint32_t boost)
{
    const int64_t interval = int64_t(interval_days) * MINUTES_PER_DAY;
    const int64_t penalty = int64_t(fail_count) * boost;
    const int64_t delay = std::max<int64_t>(MIN_REVISION_DELAY_MINUTES, interval - penalty);
    const int64_t due = int64_t(now_sec / 60) + delay;
    return static_cast<uint32_t>(std::min<int64_t>(due, UINT32_MAX));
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
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t len = 1;
        char32_t cp = lead;
        if (lead >= 0xF0)
        {
            len = 4;
            cp = lead & 0x07;
        }
        else if (lead >= 0xE0)
        {
            len = 3;
            cp = lead & 0x0F;
        }
        else if (lead >= 0xC0)
        {
            len = 2;
            cp = lead & 0x1F;
        }
        for (std::size_t k = 1; k < len && i + k < text.size(); ++k)
        {
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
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

// ---- Normalization (must match build_ayahs_bin.py) --------------------------

// Harakat, tatweel and the other marks the normalized copy leaves out.
inline bool is_ignored_mark(char32_t c)
{
    return (c >= 0x064B && c <= 0x0655) || c == 0x0670 || c == 0x0640 ||
           (c >= 0x06D6 && c <= 0x06DC) || (c >= 0x06DF && c <= 0x06E8) ||
           (c >= 0x06EA && c <= 0x06ED);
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
        if (is_ignored_mark(c))
            continue;
        out.push_back(normalize_letter(c));
    }
    return encode_utf8(out);
}

// Normalizes a typed answer the same way the stored text was normalized.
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

// ---- Fill-in-the-blank helpers ----------------------------------------------

// Positions (in display words) of the words that have a normalized form.
// The k-th position is the k-th word of the normalized text in ayahs.bin.
inline std::vector<std::size_t> answerable_positions(std::string_view display_text)
{
    std::vector<std::size_t> positions;
    const auto words = split_words(display_text);
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        if (!normalize_word(words[i]).empty())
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
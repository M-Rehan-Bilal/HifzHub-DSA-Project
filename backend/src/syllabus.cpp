#include "syllabus.hpp"

static void append_child(SyllabusNode *parent, SyllabusNode *child)
{
    child->parent = parent;
    if (!parent->first_child)
    {
        parent->first_child = child;
        return;
    }
    SyllabusNode *tail = parent->first_child;
    while (tail->next_sibling)
        tail = tail->next_sibling;
    tail->next_sibling = child;
}

void Syllabus::build(const std::vector<AyahRecord> &ayahs,
                     const std::array<const char *, 115> &surah_names)
{
    // One root, one node per Surah, one node per ayah.
    // Reserving the full size means the vector never reallocates,
    // so the pointers taken below stay valid.
    const std::size_t surah_count = JUZ_AMMA_LAST_SURAH - JUZ_AMMA_FIRST_SURAH + 1;
    nodes_.clear();
    nodes_.reserve(1 + surah_count + ayahs.size());
    surahs_.assign(JUZ_AMMA_LAST_SURAH + 1, nullptr);
    ayahs_.assign(ayahs.size(), nullptr);

    nodes_.emplace_back();
    root_ = &nodes_.back();
    root_->kind = SyllabusNode::ROOT;
    root_->name = "Juz Amma";

    SyllabusNode *current_surah = nullptr;

    for (const AyahRecord &record : ayahs)
    {
        // First ayah of a new Surah: create its node under the root.
        if (!current_surah || current_surah->number != record.surah_num)
        {
            nodes_.emplace_back();
            current_surah = &nodes_.back();
            current_surah->kind = SyllabusNode::SURAH;
            current_surah->number = record.surah_num;
            current_surah->name = surah_names[record.surah_num];
            append_child(root_, current_surah);
            surahs_[record.surah_num] = current_surah;
        }

        // Every ayah is a child of its Surah.
        nodes_.emplace_back();
        SyllabusNode *ayah_node = &nodes_.back();
        ayah_node->kind = SyllabusNode::AYAH;
        ayah_node->number = record.ayah_num;
        ayah_node->ayah_id = record.global_id;
        append_child(current_surah, ayah_node);
        ayahs_[record.global_id] = ayah_node;
    }
}

SyllabusNode *Syllabus::surah(uint16_t number) const
{
    if (number > JUZ_AMMA_LAST_SURAH)
        return nullptr;
    return surahs_[number];
}

SyllabusNode *Syllabus::ayah(uint16_t ayah_id) const
{
    if (ayah_id >= ayahs_.size())
        return nullptr;
    return ayahs_[ayah_id];
}
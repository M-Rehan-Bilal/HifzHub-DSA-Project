#pragma once

#include "models.hpp"

#include <cstdint>
#include <string>
#include <vector>
#include <array>

struct SyllabusNode
{
    enum Kind : uint8_t
    {
        ROOT,
        SURAH,
        AYAH
    };

    Kind kind = ROOT;
    uint16_t number = 0;   // Surah number (SURAH) or ayah number in its Surah (AYAH)
    uint16_t ayah_id = 0;  // Global ayah id (AYAH only)
    std::string name;      // Surah name (SURAH only)

    SyllabusNode *first_child = nullptr;
    SyllabusNode *next_sibling = nullptr;
    SyllabusNode *parent = nullptr;
};

class Syllabus
{
public:
    void build(const std::vector<AyahRecord> &ayahs,
            const std::array<const char *, 115> &surah_names);

    const SyllabusNode *root() const { return root_; }

    SyllabusNode *surah(uint16_t number) const;

    SyllabusNode *ayah(uint16_t ayah_id) const;

    template <typename Visit>
    static void preorder(const SyllabusNode *node, Visit visit)
    {
        if (!node)
            return;
        visit(node);
        for (const SyllabusNode *child = node->first_child; child; child = child->next_sibling)
            preorder(child, visit);
    }

    template <typename Visit>
    static void postorder(const SyllabusNode *node, Visit visit)
    {
        if (!node)
            return;
        for (const SyllabusNode *child = node->first_child; child; child = child->next_sibling)
            postorder(child, visit);
        visit(node);
    }

private:
    std::vector<SyllabusNode> nodes_;
    SyllabusNode *root_ = nullptr;
    std::vector<SyllabusNode *> surahs_;  // indexed by Surah number
    std::vector<SyllabusNode *> ayahs_;   // indexed by global ayah id
};
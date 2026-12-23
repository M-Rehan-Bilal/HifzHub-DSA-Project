#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

// A binary search tree of Surah names. Keys are lowercase, so searching
// ignores case. Nodes live in a vector and link to each other by index;
// -1 means "no child".
class SurahSearch
{
public:
    // Builds a balanced tree. names[n] is the name of Surah n.
    void build(const std::array<const char *, 115> &names)
    {
        std::vector<Entry> sorted;
        for (std::size_t n = 0; n < names.size(); ++n)
        {
            if (names[n])
                sorted.push_back(Entry{lower(names[n]), static_cast<int>(n)});
        }
        std::sort(sorted.begin(), sorted.end(),
                  [](const Entry &a, const Entry &b)
                  { return a.key < b.key; });

        nodes_.clear();
        root_ = build_balanced(sorted, 0, sorted.size());
    }

    // Surah numbers whose name starts with the text, in name order.
    // Empty text returns every Surah (the in-order listing).
    std::vector<int> prefix_search(const std::string &text) const
    {
        std::vector<int> found;
        collect(root_, lower(text), found);
        return found;
    }

private:
    struct Entry
    {
        std::string key;
        int surah;
    };

    struct Node
    {
        std::string key;
        int surah;
        int left;
        int right;
    };

    static std::string lower(std::string text)
    {
        for (char &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }

    static bool starts_with(const std::string &text, const std::string &prefix)
    {
        return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
    }

    // The middle entry becomes this node. Each half is built the same way.
    int build_balanced(const std::vector<Entry> &sorted, std::size_t low, std::size_t high)
    {
        if (low >= high)
            return -1;
        const std::size_t mid = (low + high) / 2;
        const int index = static_cast<int>(nodes_.size());
        nodes_.push_back(Node{sorted[mid].key, sorted[mid].surah, -1, -1});

        const int left = build_balanced(sorted, low, mid);
        const int right = build_balanced(sorted, mid + 1, high);
        nodes_[index].left = left;
        nodes_[index].right = right;
        return index;
    }

    // Names that start with the prefix form one run in sorted order, so
    // the walk only visits subtrees that can contain that run.
    void collect(int index, const std::string &prefix, std::vector<int> &out) const
    {
        if (index < 0)
            return;
        const Node &node = nodes_[index];
        const bool matches = starts_with(node.key, prefix);

        if (node.key >= prefix)
            collect(node.left, prefix, out); // matches may be on the left
        if (matches)
            out.push_back(node.surah);
        if (matches || node.key < prefix)
            collect(node.right, prefix, out); // matches may be on the right
    }

    std::vector<Node> nodes_;
    int root_ = -1;
};
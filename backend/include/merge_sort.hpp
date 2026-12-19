#pragma once

#include <cstddef>
#include <vector>

// Merge sort: sort each half, then merge the two halves.
// Equal items keep their original order (stable).

template <typename T, typename Less>
void merge_range(std::vector<T> &items, std::vector<T> &buffer,
                 std::size_t begin, std::size_t end, Less less)
{
    if (end - begin < 2)
        return;

    const std::size_t mid = begin + (end - begin) / 2;
    merge_range(items, buffer, begin, mid, less);
    merge_range(items, buffer, mid, end, less);

    std::size_t left = begin;
    std::size_t right = mid;
    std::size_t out = begin;
    while (left < mid && right < end)
    {
        // Take from the right only when it is strictly smaller.
        // This keeps equal items in their original order.
        if (less(items[right], items[left]))
            buffer[out++] = items[right++];
        else
            buffer[out++] = items[left++];
    }
    while (left < mid)
        buffer[out++] = items[left++];
    while (right < end)
        buffer[out++] = items[right++];

    for (std::size_t i = begin; i < end; ++i)
        items[i] = buffer[i];
}

template <typename T, typename Less>
void merge_sort(std::vector<T> &items, Less less)
{
    std::vector<T> buffer(items.size());
    merge_range(items, buffer, 0, items.size(), less);
}
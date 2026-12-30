// Ordering rules of the transparent-material sort, without the renderer.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mikudancestudio::draw_order {

struct Item {
    float depth;           // distance from the camera
    std::uint32_t natural; // place in the unsorted order
};

// Items this close to each other (1 unit = 8 cm) keep their unsorted order.
constexpr float kSameDepth = 0.1f;
// An order in use stays until a pair in it is wrong by more than this, so that
// materials at about the same depth do not swap back and forth.
constexpr float kKeepOrder = 0.15f;

// The order to draw in: far to near.  `items[i].natural` must be i.
inline std::vector<std::uint32_t> BackToFront(const std::vector<Item>& items) {
    std::vector<Item> sorted = items;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const Item& a, const Item& b) { return a.depth > b.depth; });
    for (std::size_t begin = 0; begin < sorted.size();) {
        std::size_t end = begin + 1;
        while (end < sorted.size() && sorted[begin].depth - sorted[end].depth <= kSameDepth)
            ++end;
        std::sort(sorted.begin() + static_cast<std::ptrdiff_t>(begin), sorted.begin() + static_cast<std::ptrdiff_t>(end),
                  [](const Item& a, const Item& b) { return a.natural < b.natural; });
        begin = end;
    }
    std::vector<std::uint32_t> order;
    for (const Item& item : sorted)
        order.push_back(item.natural);
    return order;
}

inline bool StillGood(const std::vector<Item>& items, const std::vector<std::uint32_t>& order) {
    if (order.size() != items.size())
        return false;
    float nearest = INFINITY; // of everything drawn so far
    for (const std::uint32_t index : order) {
        if (items[index].depth > nearest + kKeepOrder)
            return false;
        nearest = (std::min)(nearest, items[index].depth);
    }
    return true;
}

// One depth for a material: the mean of its nearest quarter.  A skirt around the
// legs has the same centre as the stockings, but its front is nearer.
inline float RepresentativeDepth(std::vector<float>& depths) {
    if (depths.empty())
        return 0.0f;
    const std::size_t count = (std::max)(depths.size() / 4, std::size_t(1));
    std::partial_sort(depths.begin(), depths.begin() + static_cast<std::ptrdiff_t>(count), depths.end());
    float sum = 0.0f;
    for (std::size_t i = 0; i < count; ++i)
        sum += depths[i];
    return sum / static_cast<float>(count);
}

// Texture alpha seen on a material, weighted by surface.
struct AlphaCoverage {
    double partial = 0, solid = 0;
    void Add(unsigned alpha, double weight) {
        if (alpha > 247)
            solid += weight;
        else if (alpha > 7) // below that it is a hole
            partial += weight;
    }
    // Cut-outs (lace, eyelashes) have soft edges too; they still hide what is
    // behind them and may stay with the opaque materials.
    bool Translucent() const { return partial > 0 && partial > 0.2 * (partial + solid); }
};

} // namespace mikudancestudio::draw_order

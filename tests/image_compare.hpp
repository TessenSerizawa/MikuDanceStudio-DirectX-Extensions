// Compares images of two renderers whose rasterizers may differ by a pixel at
// triangle edges, but not in colour or position.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

struct ImageStats {
    std::size_t drawn = 0;      // pixels that show something in either image
    std::size_t different = 0;  // not identical
    std::size_t visible = 0;    // some channel is off by more than the tolerance
    std::size_t unmatched = 0;  // visible, and the colour is not next to it in the other image either
    unsigned maximum = 0;       // largest channel difference (colour images)
    double mean = 0;            // average channel difference over the drawn pixels

    // Edge pixels may land on the neighbour; colours, missing parts and shifts
    // of the whole picture may not differ.
    // Multisampled edges blend a different set of samples: more pixels may be
    // off, but compared with a tolerance of two of eight samples (64 steps).
    bool Passed(bool multisampled = false) const {
        if (multisampled)
            return visible <= std::max<std::size_t>(8, drawn / 200) && mean <= 1.5;
        return unmatched <= std::max<std::size_t>(8, drawn / 500) &&
               visible <= std::max<std::size_t>(64, drawn * 3 / 100) && mean <= 1.0;
    }
};

// `distance(a, b)` returns the largest and `sum(a, b)` the average difference of two pixels.
template <class Pixel, class Distance, class Average, class Empty>
ImageStats CompareImages(const std::vector<Pixel>& a, const std::vector<Pixel>& b, int width, int height,
                         double tolerance, Distance distance, Average average, Empty empty) {
    ImageStats stats;
    const auto isBeside = [&](const std::vector<Pixel>& image, int x, int y, Pixel value) {
        for (int j = std::max(0, y - 1); j <= std::min(height - 1, y + 1); ++j)
            for (int i = std::max(0, x - 1); i <= std::min(width - 1, x + 1); ++i)
                if (distance(image[static_cast<std::size_t>(j) * width + i], value) <= tolerance)
                    return true;
        return false;
    };
    double total = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const std::size_t at = static_cast<std::size_t>(y) * width + x;
            if (empty(a[at]) && empty(b[at]))
                continue;
            ++stats.drawn;
            if (a[at] == b[at])
                continue;
            ++stats.different;
            total += average(a[at], b[at]);
            const double off = distance(a[at], b[at]);
            stats.maximum = std::max(stats.maximum, static_cast<unsigned>(off));
            if (off <= tolerance)
                continue;
            ++stats.visible;
            if (!isBeside(b, x, y, a[at]) || !isBeside(a, x, y, b[at]))
                ++stats.unmatched;
        }
    stats.mean = stats.drawn != 0 ? total / static_cast<double>(stats.drawn) : 0;
    return stats;
}

inline int ChannelDifference(std::uint32_t a, std::uint32_t b, int shift) {
    return std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
}

// 8-bit ARGB; alpha is not shown and not compared.
inline ImageStats CompareColor(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b,
                               int width, int height, std::uint32_t background, double tolerance = 8) {
    return CompareImages(
        a, b, width, height, tolerance,
        [](std::uint32_t p, std::uint32_t q) {
            return static_cast<double>(std::max({ChannelDifference(p, q, 0), ChannelDifference(p, q, 8),
                                                 ChannelDifference(p, q, 16)}));
        },
        [](std::uint32_t p, std::uint32_t q) {
            return (ChannelDifference(p, q, 0) + ChannelDifference(p, q, 8) + ChannelDifference(p, q, 16)) / 3.0;
        },
        [background](std::uint32_t p) { return ((p ^ background) & 0xFFFFFF) == 0; });
}

// Shadow map depth, 1 = nothing drawn.
inline ImageStats CompareDepth(const std::vector<float>& a, const std::vector<float>& b, int width, int height) {
    const auto off = [](float p, float q) { return static_cast<double>(p > q ? p - q : q - p); };
    return CompareImages(a, b, width, height, 0.001, off, off, [](float p) { return p == 1.0f; });
}

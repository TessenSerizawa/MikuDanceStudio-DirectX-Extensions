// The comparison rules of backend_compare_gpu.
#include "image_compare.hpp"

#include <cstdio>

namespace {

int g_failures = 0;
constexpr int kSize = 128;
constexpr std::uint32_t kBack = 0xFFB0B8C0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

// A square with vertical stripes, moved by `shift` pixels.
std::vector<std::uint32_t> Picture(int shift, std::uint32_t colour = 0xFF804020) {
    std::vector<std::uint32_t> image(kSize * kSize, kBack);
    for (int y = 20; y < 100; ++y)
        for (int x = 20; x < 100; ++x)
            image[static_cast<std::size_t>(y) * kSize + x + shift] = (x / 4) % 2 ? colour : 0xFF2040E0;
    return image;
}

ImageStats Compare(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
    return CompareColor(a, b, kSize, kSize, kBack);
}

} // namespace

int main() {
    const auto base = Picture(0);
    const ImageStats same = Compare(base, base);
    Check(same.Passed() && same.different == 0 && same.drawn == 6400, "identical images");
    Check(Compare(base, Picture(0, 0xFF814121)).Passed(), "one step of rounding is accepted");
    Check(Compare(base, Picture(0, 0x00804020)).visible == 0, "alpha is ignored");
    Check(!Compare(base, Picture(0, 0xFF864626)).Passed(), "a slight tint of the whole picture is found");
    Check(!Compare(base, Picture(0, 0xFF20A020)).Passed(), "a wrong colour is found");
    Check(!Compare(base, Picture(1)).Passed(), "a shift of the whole picture is found");
    Check(!Compare(base, std::vector<std::uint32_t>(kSize * kSize, kBack)).Passed(), "a missing model is found");

    auto edges = base; // some edge pixels covered by the neighbour's triangle
    for (int y = 20; y < 100; y += 2)
        edges[static_cast<std::size_t>(y) * kSize + 100] = edges[static_cast<std::size_t>(y) * kSize + 99];
    const ImageStats edge = Compare(base, edges);
    Check(edge.Passed() && edge.visible == 40 && edge.unmatched == 0, "edge pixels are accepted");
    auto blended = base; // edge pixels that got one sample of eight more or less
    for (int y = 20; y < 100; ++y)
        blended[static_cast<std::size_t>(y) * kSize + 20] = 0xFF906030;
    Check(CompareColor(base, blended, kSize, kSize, kBack, 64).Passed(true), "different edge samples are accepted");
    Check(!CompareColor(base, Picture(1), kSize, kSize, kBack, 64).Passed(true), "a shift is found with multisampling");
    auto hole = base;
    for (int y = 40; y < 46; ++y)
        for (int x = 40; x < 46; ++x)
            hole[static_cast<std::size_t>(y) * kSize + x] = 0xFF00FF00;
    Check(!Compare(base, hole).Passed(), "a small wrong area is found");

    std::vector<float> depth(kSize * kSize, 1.0f);
    for (int i = 0; i < 2000; ++i)
        depth[static_cast<std::size_t>(i)] = 0.5f;
    auto other = depth;
    other[5] = 0.5002f;
    Check(CompareDepth(depth, other, kSize, kSize).Passed(), "depth rounding is accepted");
    for (int i = 0; i < 2000; ++i)
        other[static_cast<std::size_t>(i)] = 0.51f;
    Check(!CompareDepth(depth, other, kSize, kSize).Passed(), "wrong depth is found");
    if (g_failures == 0)
        std::printf("PASS\n");
    return g_failures == 0 ? 0 : 1;
}

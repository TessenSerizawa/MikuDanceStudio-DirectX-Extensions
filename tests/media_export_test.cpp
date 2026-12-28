// Pure helpers of the MP4 / image-sequence output.
#include "mikudancestudio/media_export.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace mikudancestudio;

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

std::vector<std::uint8_t> Wave(std::uint16_t format, std::uint16_t channels, std::uint32_t rate,
                               std::uint16_t bits, const std::vector<std::uint8_t>& data) {
    std::vector<std::uint8_t> out;
    const auto put = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i)
            out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    const auto text = [&](const char* t) { out.insert(out.end(), t, t + 4); };
    text("RIFF");
    put(static_cast<std::uint32_t>(36 + data.size()), 4);
    text("WAVE");
    text("fmt ");
    put(16, 4);
    put(format, 2);
    put(channels, 2);
    put(rate, 4);
    put(rate * channels * bits / 8, 4);
    put(channels * bits / 8u, 2);
    put(bits, 2);
    text("data");
    put(static_cast<std::uint32_t>(data.size()), 4);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

void TestNames() {
    Check(ExportKindFor(1, L"C:\\a\\b.avi") == ExportKind::Avi, "avi");
    Check(ExportKindFor(3, L"b.MP4") == ExportKind::Mp4Hevc, "the chosen mp4 filter is kept");
    Check(ExportKindFor(1, L"b.mp4") == ExportKind::Mp4H264, "a typed extension wins");
    Check(ExportKindFor(5, L"b.png") == ExportKind::Png && ExportKindFor(4, L"b.png") == ExportKind::PngAlpha,
          "png filters");
    Check(ExportKindFor(7, L"b.exr") == ExportKind::ExrAlpha, "all files: by extension");
    Check(ExportPathFor(ExportKind::Mp4H264, L"C:\\v1.2\\name") == L"C:\\v1.2\\name.mp4", "extension added");
    Check(ExportPathFor(ExportKind::Png, L"x.png") == L"x.png", "extension kept");
    Check(SequenceFileName(L"C:\\out.dir\\shot.png", 12) == L"C:\\out.dir\\shot_00012.png", "sequence name");
    Check(SequenceFileName(L"a.exr", 123456) == L"a_123456.exr", "long sequence number");
}

void TestColour() {
    Check(std::fabs(media::RemoveBackground(0.75f, 0.5f, 1.0f) - 0.5f) < 1e-6f, "white background removed");
    Check(std::fabs(media::RemoveBackground(0.25f, 0.5f, 0.0f) - 0.5f) < 1e-6f, "black background removed");
    Check(media::RemoveBackground(1.0f, 0.0f, 1.0f) == 0.0f, "nothing there");
    Check(media::RemoveBackground(0.2f, 0.5f, 1.0f) == 0.0f, "never negative");

    // 4x2 source with an odd extra column: top row white, bottom row blue.
    std::vector<std::uint8_t> bgra(5 * 2 * 4);
    for (int x = 0; x < 5; ++x) {
        std::uint8_t* bottom = &bgra[x * 4];      // bottom-up: the first row is the bottom
        std::uint8_t* top = &bgra[(5 + x) * 4];
        bottom[0] = 255;
        top[0] = top[1] = top[2] = 255;
    }
    std::uint8_t nv12[4 * 2 * 3 / 2];
    media::BgraToNv12(bgra.data(), 5, 2, 4, 2, nv12);
    Check(nv12[0] == 235 && nv12[3] == 235, "white luma, top row first");
    Check(nv12[4] == 32, "blue luma");
    Check(std::abs(nv12[8] - 184) <= 1 && std::abs(nv12[9] - 123) <= 1, "average chroma");
    std::vector<std::uint8_t> grey(2 * 2 * 4, 128);
    std::uint8_t g[6];
    media::BgraToNv12(grey.data(), 2, 2, 2, 2, g);
    Check(g[0] == 126 && g[4] == 128 && g[5] == 128, "grey has neutral chroma");
}

void TestWave() {
    std::vector<std::int16_t> out;
    std::uint32_t rate = 0;
    // 16-bit stereo at 44.1 kHz passes through.
    std::vector<std::uint8_t> data;
    for (int i = 0; i < 441; ++i)
        for (int v : {1000, -1000}) {
            data.push_back(static_cast<std::uint8_t>(v));
            data.push_back(static_cast<std::uint8_t>(v >> 8));
        }
    Check(media::DecodeWave(Wave(1, 2, 44100, 16, data), 0, &out, &rate) && rate == 44100 && out.size() == 882 &&
              std::abs(out[0] - 1000) <= 1 && std::abs(out[1] + 1000) <= 1,
          "16-bit stereo");
    Check(media::DecodeWave(Wave(1, 2, 44100, 16, data), 0.005, &out, &rate) && out.size() == 2 * 220,
          "limited to the timeline");
    // 8-bit mono at 22.05 kHz: both channels, resampled to 48 kHz.
    Check(media::DecodeWave(Wave(1, 1, 22050, 8, std::vector<std::uint8_t>(2205, 192)), 0, &out, &rate) &&
              rate == 48000 && std::abs(static_cast<int>(out.size() / 2) - 4800) <= 1 && out[100] == out[101] &&
              std::abs(out[100] - 16383) <= 2,
          "8-bit mono resampled");
    // 24-bit and float.
    std::vector<std::uint8_t> high = {0, 0, 0x40, 0, 0, 0x40};
    Check(media::DecodeWave(Wave(1, 1, 48000, 24, high), 0, &out, &rate) && std::abs(out[0] - 16383) <= 1, "24-bit");
    const float half = -0.5f;
    std::vector<std::uint8_t> f(4);
    std::memcpy(f.data(), &half, 4);
    Check(media::DecodeWave(Wave(3, 1, 48000, 32, f), 0, &out, &rate) && std::abs(out[0] + 16383) <= 1, "float");
    Check(!media::DecodeWave({}, 0, &out, &rate) && !media::DecodeWave(Wave(2, 1, 44100, 4, high), 0, &out, &rate),
          "unsupported data is refused");
    std::vector<std::uint8_t> cut = Wave(1, 2, 44100, 16, data);
    cut.resize(60);
    Check(media::DecodeWave(cut, 0, &out, &rate) && out.size() == 8, "a truncated file plays as far as it goes");
}

void TestRate() {
    std::uint32_t n = 0, d = 0;
    media::FrameRateOf(30.0f, &n, &d);
    Check(n == 30 && d == 1, "30 fps");
    media::FrameRateOf(29.97f, &n, &d);
    Check(n == 30000 && d == 1001, "29.97 fps");
    media::FrameRateOf(12.5f, &n, &d);
    Check(n == 12500 && d == 1000, "12.5 fps");
}

} // namespace

int main() {
    TestNames();
    TestColour();
    TestWave();
    TestRate();
    if (g_failures == 0)
        std::printf("PASS\n");
    return g_failures == 0 ? 0 : 1;
}

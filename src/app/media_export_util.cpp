// Pure helpers of the media export (no Media Foundation, no COM).
#include "mikudancestudio/media_export.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mikudancestudio {
namespace {

std::wstring LowerExtension(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        return std::wstring();
    std::wstring ext = path.substr(dot);
    for (auto& c : ext)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c - L'A' + L'a');
    return ext;
}

const wchar_t* ExtensionOf(ExportKind kind) {
    switch (kind) {
    case ExportKind::Mp4H264:
    case ExportKind::Mp4Hevc:
        return L".mp4";
    case ExportKind::PngAlpha:
    case ExportKind::Png:
        return L".png";
    case ExportKind::ExrAlpha:
        return L".exr";
    default:
        return L".avi";
    }
}

ExportKind g_exportKind = ExportKind::Avi;

} // namespace

void SetExportKind(ExportKind kind) {
    g_exportKind = kind;
}

ExportKind CurrentExportKind() {
    return g_exportKind;
}

bool RunningOnWine() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

bool UsesExportSink() {
    static const bool wine = RunningOnWine();
    return wine || g_exportKind != ExportKind::Avi;
}

bool IsImageSequence(ExportKind kind) {
    return kind == ExportKind::PngAlpha || kind == ExportKind::Png || kind == ExportKind::ExrAlpha;
}

ExportKind ExportKindFor(unsigned filterIndex, const wchar_t* path) {
    const ExportKind chosen =
        filterIndex >= 1 && filterIndex <= 6 ? static_cast<ExportKind>(filterIndex - 1) : ExportKind::Avi;
    const std::wstring ext = LowerExtension(path != nullptr ? path : L"");
    if (ext == ExtensionOf(chosen))
        return chosen;
    if (ext == L".avi")
        return ExportKind::Avi;
    if (ext == L".mp4")
        return ExportKind::Mp4H264;
    if (ext == L".png")
        return ExportKind::PngAlpha;
    if (ext == L".exr")
        return ExportKind::ExrAlpha;
    return chosen;
}

std::wstring ExportPathFor(ExportKind kind, const std::wstring& path) {
    return LowerExtension(path) == ExtensionOf(kind) || kind == ExportKind::Avi ? path
                                                                               : path + ExtensionOf(kind);
}

std::wstring SequenceFileName(const std::wstring& path, unsigned index) {
    const std::wstring ext = LowerExtension(path);
    const std::wstring stem = path.substr(0, path.size() - ext.size());
    std::wstring digits = std::to_wstring(index);
    if (digits.size() < 5)
        digits.insert(0, 5 - digits.size(), L'0');
    return stem + L"_" + digits + ext;
}

namespace media {

float RemoveBackground(float colour, float alpha, float background) {
    if (alpha <= 0.0f)
        return 0.0f;
    if (alpha >= 1.0f)
        return colour;
    return (std::max)(0.0f, (colour - (1.0f - alpha) * background) / alpha);
}

void BgraToNv12(const std::uint8_t* bgra, std::int32_t strideWidth, std::int32_t sourceHeight,
                std::int32_t width, std::int32_t height, std::uint8_t* nv12) {
    // 16.16 fixed point: Y = 16 + 219 * (0.2126 R + 0.7152 G + 0.0722 B) / 255 etc.
    const auto rowOf = [&](std::int32_t y) {
        return bgra + static_cast<std::size_t>(sourceHeight - 1 - y) * strideWidth * 4;
    };
    std::uint8_t* const chroma = nv12 + static_cast<std::size_t>(width) * height;
    for (std::int32_t y = 0; y < height; y += 2) {
        const std::uint8_t* rows[2] = {rowOf(y), rowOf(y + 1)};
        std::uint8_t* luma[2] = {nv12 + static_cast<std::size_t>(y) * width,
                                 nv12 + static_cast<std::size_t>(y + 1) * width};
        std::uint8_t* uv = chroma + static_cast<std::size_t>(y / 2) * width;
        for (std::int32_t x = 0; x < width; x += 2) {
            std::int32_t r = 0, g = 0, b = 0;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) {
                    const std::uint8_t* p = rows[j] + (x + i) * 4;
                    b += p[0];
                    g += p[1];
                    r += p[2];
                    luma[j][x + i] = static_cast<std::uint8_t>(
                        (11966 * p[2] + 40254 * p[1] + 4064 * p[0] + (16 << 16) + 32768) >> 16);
                }
            // Sums of 4 pixels: the coefficients are for the average, so shift by 18.
            uv[x] = static_cast<std::uint8_t>((-6596 * r - 22189 * g + 28784 * b + (128 << 18) + (1 << 17)) >> 18);
            uv[x + 1] = static_cast<std::uint8_t>((28784 * r - 26145 * g - 2639 * b + (128 << 18) + (1 << 17)) >> 18);
        }
    }
}

bool DecodeWave(const std::vector<std::uint8_t>& file, double maxSeconds, std::vector<std::int16_t>* stereo,
                std::uint32_t* rate) {
    const auto u16 = [&](std::size_t at) { return static_cast<std::uint32_t>(file[at] | file[at + 1] << 8); };
    const auto u32 = [&](std::size_t at) { return u16(at) | u16(at + 2) << 16; };
    if (file.size() < 12 || std::memcmp(&file[0], "RIFF", 4) != 0 || std::memcmp(&file[8], "WAVE", 4) != 0)
        return false;
    std::uint32_t format = 0, channels = 0, sourceRate = 0, align = 0, bits = 0;
    std::size_t data = 0, dataSize = 0;
    for (std::size_t at = 12; at + 8 <= file.size();) {
        const std::size_t size = u32(at + 4), body = at + 8;
        const std::size_t available = (std::min)(size, file.size() - body);
        if (std::memcmp(&file[at], "fmt ", 4) == 0 && available >= 16) {
            format = u16(body);
            channels = u16(body + 2);
            sourceRate = u32(body + 4);
            align = u16(body + 12);
            bits = u16(body + 14);
            if (format == 0xFFFE && available >= 26)
                format = u16(body + 24); // WAVE_FORMAT_EXTENSIBLE: first word of the sub format
        } else if (std::memcmp(&file[at], "data", 4) == 0) {
            data = body;
            dataSize = available;
        }
        at = body + size + (size & 1);
        if (size > file.size())
            break;
    }
    const bool pcm = format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32);
    const bool ieee = format == 3 && bits == 32;
    if ((!pcm && !ieee) || channels == 0 || sourceRate == 0 || align != channels * bits / 8 || data == 0)
        return false;
    const std::size_t frames = dataSize / align;
    const auto sample = [&](std::size_t frame, std::uint32_t channel) -> float {
        const std::uint8_t* p = &file[data + frame * align + channel * (bits / 8)];
        if (ieee) {
            float f;
            std::memcpy(&f, p, 4);
            return f == f ? f : 0.0f;
        }
        switch (bits) {
        case 8:
            return (static_cast<int>(p[0]) - 128) / 128.0f;
        case 16:
            return static_cast<std::int16_t>(p[0] | p[1] << 8) / 32768.0f;
        case 24:
            return static_cast<float>(static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) << 8 |
                                                                static_cast<std::uint32_t>(p[1]) << 16 |
                                                                static_cast<std::uint32_t>(p[2]) << 24)) /
                   2147483648.0f;
        default: {
            std::int32_t v;
            std::memcpy(&v, p, 4);
            return static_cast<float>(v) / 2147483648.0f;
        }
        }
    };
    *rate = sourceRate == 44100 ? 44100u : 48000u;
    const double step = static_cast<double>(sourceRate) / *rate;
    std::size_t count = static_cast<std::size_t>(frames / step);
    if (maxSeconds > 0)
        count = (std::min)(count, static_cast<std::size_t>(maxSeconds * *rate));
    stereo->resize(count * 2);
    for (std::size_t i = 0; i < count; ++i) {
        const double at = i * step;
        const std::size_t f0 = (std::min)(static_cast<std::size_t>(at), frames - 1);
        const std::size_t f1 = (std::min)(f0 + 1, frames - 1);
        const float t = static_cast<float>(at - static_cast<double>(f0));
        for (std::uint32_t c = 0; c < 2; ++c) {
            const std::uint32_t source = (std::min)(c, channels - 1);
            const float v = sample(f0, source) * (1.0f - t) + sample(f1, source) * t;
            (*stereo)[i * 2 + c] = static_cast<std::int16_t>(
                std::lround((std::max)(-1.0f, (std::min)(1.0f, v)) * 32767.0f));
        }
    }
    return true;
}

void FrameRateOf(float fps, std::uint32_t* numerator, std::uint32_t* denominator) {
    for (const std::uint32_t base : {24u, 30u, 60u, 120u}) {
        if (std::fabs(fps - base * 1000.0f / 1001.0f) < 0.004f) {
            *numerator = base * 1000;
            *denominator = 1001;
            return;
        }
    }
    const std::uint32_t scaled = static_cast<std::uint32_t>(std::lround((std::max)(fps, 0.001f) * 1000.0f));
    if (scaled % 1000 == 0) {
        *numerator = scaled / 1000;
        *denominator = 1;
    } else {
        *numerator = scaled;
        *denominator = 1000;
    }
}

} // namespace media
} // namespace mikudancestudio

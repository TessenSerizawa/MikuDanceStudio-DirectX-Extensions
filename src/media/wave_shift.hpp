// Writes a copy of an 8 or 16-bit PCM .wav that starts later (silence in front) or
// earlier (the beginning cut off).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace mikudancestudio {

enum class WaveShiftResult { Done, CannotRead, NotPcm, CannotWrite };

inline WaveShiftResult ShiftWave(const wchar_t* source, const wchar_t* target, double seconds) {
    const auto close = [](std::FILE* f) { std::fclose(f); };
    using File = std::unique_ptr<std::FILE, decltype(close)>;
    const File in(_wfopen(source, L"rb"), close);
    if (!in)
        return WaveShiftResult::CannotRead;
    unsigned char head[12];
    if (std::fread(head, 1, 12, in.get()) != 12 || std::memcmp(head, "RIFF", 4) != 0 ||
        std::memcmp(head + 8, "WAVE", 4) != 0)
        return WaveShiftResult::NotPcm;
    unsigned char format[16] = {};
    bool haveFormat = false;
    std::uint32_t size = 0;
    for (;;) {
        unsigned char chunk[8];
        if (std::fread(chunk, 1, 8, in.get()) != 8)
            return WaveShiftResult::NotPcm;
        std::memcpy(&size, chunk + 4, 4);
        if (std::memcmp(chunk, "data", 4) == 0)
            break;
        long rest = static_cast<long>(size + (size & 1));
        if (std::memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
            if (std::fread(format, 1, 16, in.get()) != 16)
                return WaveShiftResult::NotPcm;
            haveFormat = true;
            rest -= 16;
        }
        if (std::fseek(in.get(), rest, SEEK_CUR) != 0)
            return WaveShiftResult::NotPcm;
    }
    const auto u16 = [&](int at) {
        return static_cast<std::uint32_t>(format[at] | format[at + 1] << 8);
    };
    const std::uint32_t rate = u16(4) | u16(6) << 16, frame = u16(12), bits = u16(14);
    if (!haveFormat || u16(0) != 1 || (bits != 8 && bits != 16) || frame == 0 || rate == 0)
        return WaveShiftResult::NotPcm;

    const std::uint32_t moved =
        static_cast<std::uint32_t>((seconds < 0 ? -seconds : seconds) * rate + 0.5) * frame;
    const std::uint32_t skip = seconds < 0 ? (moved < size ? moved : size / frame * frame) : 0;
    const std::uint32_t silence = seconds < 0 ? 0 : moved;
    if (static_cast<std::uint64_t>(size) - skip + silence > 0xFFFFFF00u)
        return WaveShiftResult::CannotWrite;
    const std::uint32_t length = size - skip + silence;

    File out(_wfopen(target, L"wb"), close);
    if (!out)
        return WaveShiftResult::CannotWrite;
    unsigned char start[44] = {'R', 'I', 'F', 'F', 0,   0,   0,   0, 'W',
                               'A', 'V', 'E', 'f', 'm', 't', ' ', 16};
    const std::uint32_t riff = 36 + length + (length & 1);
    std::memcpy(start + 4, &riff, 4);
    std::memcpy(start + 20, format, 16);
    std::memcpy(start + 36, "data", 4);
    std::memcpy(start + 40, &length, 4);
    bool good = std::fwrite(start, 1, 44, out.get()) == 44;
    std::vector<unsigned char> block(1 << 16, bits == 8 ? 0x80 : 0);
    for (std::uint32_t left = silence; good && left > 0;) {
        const std::size_t part = left < block.size() ? left : block.size();
        good = std::fwrite(block.data(), 1, part, out.get()) == part;
        left -= static_cast<std::uint32_t>(part);
    }
    good = good && std::fseek(in.get(), static_cast<long>(skip), SEEK_CUR) == 0;
    for (std::uint32_t left = size - skip; good && left > 0;) {
        const std::size_t want = left < block.size() ? left : block.size();
        const std::size_t got = std::fread(block.data(), 1, want, in.get());
        if (got == 0) { // the file is shorter than it says: silence keeps the length
            std::fill(block.begin(), block.end(), static_cast<unsigned char>(bits == 8 ? 0x80 : 0));
            good = std::fwrite(block.data(), 1, want, out.get()) == want;
            left -= static_cast<std::uint32_t>(want);
            continue;
        }
        good = std::fwrite(block.data(), 1, got, out.get()) == got;
        left -= static_cast<std::uint32_t>(got);
    }
    if (good && (length & 1) != 0)
        good = std::fputc(0, out.get()) != EOF;
    good = std::fflush(out.get()) == 0 && good;
    return good ? WaveShiftResult::Done : WaveShiftResult::CannotWrite;
}

} // namespace mikudancestudio

// Sound and video through Media Foundation: a .wav written from another file, and a
// video read forwards, backwards and with jumps.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <objbase.h>
#include <vfw.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mikudancestudio/dshow_recorder.hpp"
#include "mikudancestudio/media_decode.hpp"
#include "mikudancestudio/media_export.hpp"

using namespace mikudancestudio;

namespace {

int g_failures = 0;
void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

constexpr int kWidth = 320, kHeight = 240, kFrames = 60;
int LevelOf(int frame) { return 20 + frame * 3; }

void WriteWave(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f == nullptr)
        return;
    const DWORD rate = 48000, bytes = rate * 4, riff = 36 + bytes, size = 16;
    const WORD format[2] = {1, 2}, block[2] = {4, 16};
    std::fwrite("RIFF", 1, 4, f);
    std::fwrite(&riff, 4, 1, f);
    std::fwrite("WAVEfmt ", 1, 8, f);
    std::fwrite(&size, 4, 1, f);
    std::fwrite(format, 2, 2, f);
    std::fwrite(&rate, 4, 1, f);
    std::fwrite(&bytes, 4, 1, f);
    std::fwrite(block, 2, 2, f);
    std::fwrite("data", 1, 4, f);
    std::fwrite(&bytes, 4, 1, f);
    for (DWORD i = 0; i < rate; ++i) {
        const short v[2] = {static_cast<short>(i % 1000), static_cast<short>(-7)};
        std::fwrite(v, 2, 2, f);
    }
    std::fclose(f);
}

bool TestSound(const std::wstring& folder) {
    const std::wstring source = folder + L"tone.wav";
    WriteWave(source);
    std::wstring problem;
    const std::wstring wave = DecodeToWave(source, &problem);
    if (wave.empty()) {
        std::printf("no Media Foundation here: %ls\n", problem.c_str());
        return false;
    }
    std::vector<unsigned char> bytes(44 + 48000 * 4 + 1000);
    FILE* f = _wfopen(wave.c_str(), L"rb");
    bytes.resize(std::fread(bytes.data(), 1, bytes.size(), f));
    std::fclose(f);
    Check(bytes.size() == 44 + 48000 * 4, "length of the decoded sound");
    short first[4] = {};
    DWORD rate = 0;
    std::memcpy(first, bytes.data() + 44 + 500 * 4, sizeof first);
    std::memcpy(&rate, bytes.data() + 24, 4);
    Check(rate == 48000 && first[0] == 500 && first[1] == -7 && first[2] == 501,
          "samples of the decoded sound");
    Check(DecodeToWave(source, &problem) == wave, "the file is used again");
    Check(DecodeToWave(folder + L"missing.mp3", &problem).empty() && !problem.empty(),
          "missing file");
    return true;
}

int Level(void* frame) {
    if (frame == nullptr)
        return -1;
    const auto* header = static_cast<const BITMAPINFOHEADER*>(frame);
    if (header->biWidth != kWidth || header->biHeight != kHeight || header->biBitCount != 32)
        return -2;
    const auto* pixels = static_cast<const unsigned char*>(frame) + header->biSize;
    return pixels[(kHeight / 4 * kWidth + kWidth / 2) * 4 + 1]; // in the lower half
}

void TestVideo(const std::wstring& folder) {
    ExportRequest request;
    request.english = true;
    request.path = folder + L"video.mp4";
    request.width = kWidth;
    request.height = kHeight;
    request.fps = 30.0f;
    request.seconds = kFrames / 30.0;
    std::wstring error;
    IPushSource* const sink = CreateExportSink(ExportKind::Mp4H264, request, &error);
    if (sink == nullptr) {
        std::printf("SKIP: no H.264 encoder\n");
        return;
    }
    std::vector<std::uint8_t> picture(kWidth * kHeight * 4);
    for (int i = 0; i < kFrames; ++i) {
        // grey, darker by half at the top (the rows go from the bottom up)
        for (int y = 0; y < kHeight; ++y)
            std::memset(&picture[static_cast<std::size_t>(y) * kWidth * 4],
                        y < kHeight / 2 ? LevelOf(i) : LevelOf(i) / 2, kWidth * 4);
        sink->StartStreaming(reinterpret_cast<DWORD_PTR>(picture.data()));
    }
    sink->BeginStreaming();
    sink->Release();

    IAVIStream* stream = nullptr;
    IGetFrame* frames = nullptr;
    std::wstring problem;
    if (!OpenVideo(request.path.c_str(), &stream, &frames, &problem)) {
        if (RunningOnWine()) {
            std::printf("SKIP: this Wine cannot read MP4 files (%ls)\n", problem.c_str());
            return;
        }
        Check(false, "open the video");
        return;
    }
    Check(AVIStreamStart(stream) == 0 && std::abs(AVIStreamLength(stream) - kFrames) <= 1,
          "length of the video");
    Check(AVIStreamTimeToSample(stream, 1000) == 30 && AVIStreamSampleToTime(stream, 1) == 33,
          "times of the video");
    for (const int number : {0, 1, 2, 30, 29, 5, 58, 40, 41, 3, 50, 0}) {
        const int level = Level(AVIStreamGetFrame(frames, number));
        if (std::abs(level - LevelOf(number)) > 2) {
            std::printf("frame %d: level %d, expected %d\n", number, level, LevelOf(number));
            Check(false, "the asked frame");
        }
    }
    Check(Level(AVIStreamGetFrame(frames, 5000)) >= 0, "past the end");
    AVIStreamGetFrameClose(frames);
    AVIStreamRelease(stream);
    std::puts("video passed");
}

} // namespace

int main() {
    CoInitialize(nullptr);
    AVIFileInit();
    wchar_t temp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temp);
    const std::wstring folder =
        std::wstring(temp) + L"mds_media_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    Check(IsSoundFile(L"a.b\\Song.MP3") && !IsSoundFile(L"a.mp3\\song") && !IsSoundFile(L"a.wav") &&
              IsVideoFile(L"x.Mp4"),
          "file names");
    const bool available = TestSound(folder);
    if (available)
        TestVideo(folder);
    for (const wchar_t* name : {L"tone.wav", L"tone.wav.wav", L"video.mp4"})
        DeleteFileW((folder + name).c_str());
    RemoveDirectoryW(folder.c_str());
    if (g_failures != 0)
        return 1;
    return available ? 0 : 77;
}

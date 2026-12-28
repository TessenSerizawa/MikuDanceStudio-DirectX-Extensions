// Writes a short MP4, PNG and EXR sequence and reads the results back.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <vfw.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "mikudancestudio/dshow_recorder.hpp"
#include "mikudancestudio/media_export.hpp"

using namespace mikudancestudio;
using Microsoft::WRL::ComPtr;

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

constexpr int kWidth = 320, kHeight = 240, kFrames = 30;

// Upper half red (opaque), lower half: white background with half-covered blue.
std::vector<std::uint8_t> TestFrame() {
    std::vector<std::uint8_t> bgra(kWidth * kHeight * 4);
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x) {
            std::uint8_t* p = &bgra[(static_cast<std::size_t>(y) * kWidth + x) * 4];
            const bool top = y >= kHeight / 2; // the frame is bottom-up
            p[0] = top ? 0 : 255;
            p[1] = top ? 0 : 127;
            p[2] = top ? 255 : 127;
            p[3] = top ? 255 : 128;
        }
    return bgra;
}

ExportRequest Request(const std::wstring& path) {
    ExportRequest request;
    request.english = true;
    request.path = path;
    request.width = kWidth;
    request.height = kHeight;
    request.fps = 30.0f;
    request.seconds = 1.0;
    return request;
}

bool Record(ExportKind kind, const ExportRequest& request, int frames) {
    std::wstring error;
    IPushSource* sink = CreateExportSink(kind, request, &error);
    if (sink == nullptr) {
        std::printf("%ls\n", error.c_str());
        return false;
    }
    const std::vector<std::uint8_t> frame = TestFrame();
    for (int i = 0; i < frames; ++i) {
        unsigned char ready = 0;
        sink->GetStreamingState(&ready);
        Check(ready == 1, "the sink takes the next frame");
        sink->StartStreaming(reinterpret_cast<DWORD_PTR>(frame.data()));
    }
    sink->BeginStreaming();
    sink->Release();
    return true;
}

void WriteWave(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f == nullptr)
        return;
    const DWORD rate = 44100, bytes = rate * 4, riff = 36 + bytes, size = 16;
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
        const short v[2] = {static_cast<short>(i % 100 < 50 ? 4000 : -4000), 0};
        std::fwrite(v, 2, 2, f);
    }
    std::fclose(f);
}

// Counts the encoded samples of a stream and reads its last time stamp.
int CountSamples(IMFSourceReader* reader, DWORD stream) {
    int count = 0;
    for (;;) {
        DWORD actual = 0, flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample(stream, 0, &actual, &flags, &time, &sample)) ||
            (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
            return count;
        if (sample != nullptr)
            ++count;
    }
}

bool TestMp4(const std::wstring& folder) {
    ExportRequest request = Request(folder + L"test.mp4");
    request.wavPath = folder + L"test.wav";
    WriteWave(request.wavPath);
    if (!Record(ExportKind::Mp4H264, request, kFrames)) {
        std::printf("SKIP: no H.264 encoder\n");
        return false;
    }
    HMODULE plat = LoadLibraryW(L"mfplat.dll"), readWrite = LoadLibraryW(L"mfreadwrite.dll");
    const auto startup = reinterpret_cast<decltype(&MFStartup)>(GetProcAddress(plat, "MFStartup"));
    const auto shutdown = reinterpret_cast<decltype(&MFShutdown)>(GetProcAddress(plat, "MFShutdown"));
    const auto open = reinterpret_cast<decltype(&MFCreateSourceReaderFromURL)>(
        GetProcAddress(readWrite, "MFCreateSourceReaderFromURL"));
    startup(MF_VERSION, MFSTARTUP_LITE);
    {
        ComPtr<IMFSourceReader> reader;
        const HRESULT opened = open(request.path.c_str(), nullptr, &reader);
        if (FAILED(opened) && RunningOnWine()) {
            std::printf("SKIP: this Wine cannot read MP4 files\n"); // written by ffmpeg
            shutdown();
            return false;
        }
        Check(SUCCEEDED(opened), "the MP4 file opens");
        if (reader != nullptr) {
            ComPtr<IMFMediaType> type;
            UINT64 size = 0;
            constexpr DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
            constexpr DWORD audio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
            Check(SUCCEEDED(reader->GetNativeMediaType(video, 0, &type)) &&
                      SUCCEEDED(type->GetUINT64(MF_MT_FRAME_SIZE, &size)) &&
                      size == ((static_cast<UINT64>(kWidth) << 32) | kHeight),
                  "MP4 frame size");
            const int frames = CountSamples(reader.Get(), video);
            if (frames != kFrames)
                std::printf("%d frames\n", frames);
            Check(frames == kFrames, "every frame is in the MP4 file");
            Check(CountSamples(reader.Get(), audio) > 0, "the MP4 file has sound");
        }
    }
    shutdown();
    return true;
}

void TestPng(const std::wstring& folder) {
    Check(Record(ExportKind::PngAlpha, Request(folder + L"shot.png"), 3), "PNG sequence");
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                     reinterpret_cast<void**>(factory.GetAddressOf()));
    std::vector<std::uint8_t> pixels(kWidth * kHeight * 4);
    WICPixelFormatGUID format{};
    const bool read = factory != nullptr &&
                      SUCCEEDED(factory->CreateDecoderFromFilename((folder + L"shot_00002.png").c_str(), nullptr,
                                                                   GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) &&
                      SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetPixelFormat(&format)) &&
                      SUCCEEDED(frame->CopyPixels(nullptr, kWidth * 4, static_cast<UINT>(pixels.size()), pixels.data()));
    Check(read && IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA), "the third PNG has an alpha channel");
    if (!read)
        return;
    Check(pixels[2] == 255 && pixels[0] == 0 && pixels[3] == 255, "PNG: the top is opaque red");
    const std::uint8_t* p = &pixels[pixels.size() - 4];
    Check(p[3] == 128 && p[0] >= 253 && p[1] <= 2 && p[2] <= 2, "PNG: the white background is gone from the blue part");
}

// The AVI writer that replaces the DirectShow graph under Wine.
void TestAvi(const std::wstring& folder) {
    ExportRequest request = Request(folder + L"test.avi");
    request.wavPath = folder + L"test.wav";
    WriteWave(request.wavPath);
    Check(Record(ExportKind::Avi, request, kFrames), "AVI file");
    AVIFileInit();
    PAVISTREAM video = nullptr, audio = nullptr;
    Check(AVIStreamOpenFromFileW(&video, request.path.c_str(), streamtypeVIDEO, 0, OF_READ, nullptr) == 0,
          "the AVI file opens");
    Check(AVIStreamOpenFromFileW(&audio, request.path.c_str(), streamtypeAUDIO, 0, OF_READ, nullptr) == 0,
          "the AVI file has sound");
    if (video != nullptr) {
        BITMAPINFOHEADER format{};
        LONG size = sizeof(format), bytes = 0;
        Check(AVIStreamReadFormat(video, 0, &format, &size) == 0 && format.biWidth == kWidth &&
                  format.biHeight == kHeight && format.biBitCount == 32 && AVIStreamLength(video) == kFrames,
              "AVI frame size and count");
        const std::vector<std::uint8_t> expected = TestFrame();
        std::vector<std::uint8_t> pixels(expected.size());
        Check(AVIStreamRead(video, kFrames - 1, 1, pixels.data(), static_cast<LONG>(pixels.size()), &bytes, nullptr) == 0 &&
                  pixels == expected,
              "the last AVI frame is unchanged");
        AVIStreamRelease(video);
    }
    if (audio != nullptr) {
        WAVEFORMATEX format{};
        LONG size = sizeof(format);
        Check(AVIStreamReadFormat(audio, 0, &format, &size) == 0 && format.nSamplesPerSec == 44100 &&
                  AVIStreamLength(audio) == 44100,
              "one second of sound in the AVI file");
        AVIStreamRelease(audio);
    }
    AVIFileExit();
}

void TestExr(const std::wstring& folder) {
    Check(Record(ExportKind::ExrAlpha, Request(folder + L"shot.exr"), 1), "EXR sequence");
    std::uint8_t magic[4] = {};
    if (FILE* f = _wfopen((folder + L"shot_00000.exr").c_str(), L"rb")) {
        Check(std::fread(magic, 1, 4, f) == 4, "EXR is not empty");
        std::fclose(f);
    }
    Check(magic[0] == 0x76 && magic[1] == 0x2F && magic[2] == 0x31 && magic[3] == 0x01, "EXR signature");
}

} // namespace

int main() {
    wchar_t temporary[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temporary);
    const std::wstring folder =
        std::wstring(temporary) + L"mds_media_export_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(folder.c_str(), nullptr);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    TestPng(folder);
    TestExr(folder);
    TestAvi(folder);
    const bool mp4 = TestMp4(folder);
    CoUninitialize();
    for (const wchar_t* name : {L"test.mp4", L"test.avi", L"test.wav", L"shot_00000.png", L"shot_00001.png", L"shot_00002.png",
                                L"shot_00000.exr"})
        DeleteFileW((folder + name).c_str());
    RemoveDirectoryW(folder.c_str());
    if (g_failures != 0)
        return 1;
    std::printf("PASS\n");
    return mp4 ? 0 : 77;
}

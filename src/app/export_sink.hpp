// Base of the frame sinks behind CreateExportSink (media_export.hpp).
#pragma once

#include <Windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "mikudancestudio/dshow_recorder.hpp"
#include "mikudancestudio/media_export.hpp"

namespace mikudancestudio {

// The recording loop's view of a sink: always ready for the next frame.
class ExportSink : public IPushSource {
public:
    explicit ExportSink(const ExportRequest& request) : request_(request) {}
    virtual ~ExportSink() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (object == nullptr)
            return E_POINTER;
        if (riid == __uuidof(IUnknown)) {
            *object = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (count == 0)
            delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE SetBitmapInfo(const void*, int, float) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetStreamingState(void* state) override {
        if (state != nullptr)
            *static_cast<unsigned char*>(state) = 1; // the frame has been taken over
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StartStreaming(DWORD_PTR bits) override {
        if (!finished_ && error_.empty() && bits != 0)
            Frame(reinterpret_cast<const std::uint8_t*>(bits));
        return S_OK;
    }
    // Called once by TeardownDShowGraph: ends the file(s).
    HRESULT STDMETHODCALLTYPE BeginStreaming() override {
        if (finished_)
            return S_OK;
        finished_ = true;
        Finish();
        if (!error_.empty())
            MessageBoxW(request_.owner,
                        ((request_.english ? L"The output was not written completely.\n\n"
                                           : L"\u51FA\u529B\u3092\u6700\u5F8C\u307E\u3067\u66F8\u304D\u8FBC\u3081\u307E\u305B\u3093\u3067\u3057\u305F\u3002\n\n") +
                         error_).c_str(),
                        L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRate(float* rate) override {
        if (rate != nullptr)
            *rate = 1.02f;
        return S_OK;
    }

protected:
    virtual void Frame(const std::uint8_t* bgra) = 0;
    virtual void Finish() = 0;

    std::wstring NoSoundMessage() const {
        return (request_.english ? L"The sound file could not be read, so the video has no sound:\n"
                                 : L"\u97F3\u58F0\u30D5\u30A1\u30A4\u30EB\u3092\u8AAD\u307F\u8FBC\u3081\u306A\u304B\u3063\u305F\u305F\u3081\u3001\u97F3\u58F0\u306A\u3057\u3067\u51FA\u529B\u3057\u307E\u3057\u305F:\n") +
               request_.wavPath;
    }

    ExportRequest request_;
    std::wstring error_;

private:
    std::atomic<ULONG> references_{1};
    bool finished_ = false;
};

// Bit rate of an MP4 file: Renderer.ini [Video] Mp4Mbps, or one that fits the size.
double VideoBitsPerSecond(bool hevc, std::int32_t width, std::int32_t height, double fps);

// media_export_portable.cpp: sinks that need no Windows multimedia component.
IPushSource* CreateAviSink(const ExportRequest& request, std::wstring* error);
// Keeps `error` when there is no ffmpeg to use.
IPushSource* CreateFfmpegSink(bool hevc, const ExportRequest& request, std::wstring* error);

} // namespace mikudancestudio

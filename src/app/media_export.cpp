// ===========================================================================
// MP4 (Media Foundation) and PNG / EXR sequence sinks; see media_export.hpp.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "mikudancestudio/dshow_recorder.hpp"
#include "mikudancestudio/media_export.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "export_sink.hpp"

namespace mikudancestudio {
namespace {

using Microsoft::WRL::ComPtr;

FloatFrameSource g_floatFrames = nullptr;

std::wstring HexResult(HRESULT hr) {
    wchar_t text[16];
    swprintf_s(text, L"0x%08X", static_cast<unsigned>(hr));
    return text;
}

// ---- PNG / EXR sequence ------------------------------------------------------

bool WritePng(IWICImagingFactory* factory, const std::wstring& path, std::uint32_t width,
              std::uint32_t height, bool alpha, std::vector<std::uint8_t>& pixels) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    const WICPixelFormatGUID wanted = format;
    const UINT stride = width * (alpha ? 4 : 3);
    return SUCCEEDED(factory->CreateStream(&stream)) &&
           SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->SetSize(width, height)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
           IsEqualGUID(format, wanted) &&
           SUCCEEDED(frame->WritePixels(height, stride, static_cast<UINT>(pixels.size()), pixels.data())) &&
           SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

float ToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float ToDisplay(float v) {
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

// Frames are encoded on worker threads; the queue is bounded, so the
// recording waits when the disk or the encoder cannot keep up.
class SequenceSink final : public ExportSink {
public:
    SequenceSink(const ExportRequest& request, ExportKind kind) : ExportSink(request), kind_(kind) {
        const unsigned count = (std::min)(8u, (std::max)(2u, std::thread::hardware_concurrency()) - 1);
        for (unsigned i = 0; i < count; ++i)
            workers_.emplace_back([this] { Work(); });
    }
    ~SequenceSink() override { Stop(); }

private:
    struct Job {
        unsigned index = 0;
        std::vector<std::uint8_t> bgra; // bottom-up, tightly packed
        std::vector<float> rgba;        // linear, top-down (EXR from a float back buffer)
    };

    void Frame(const std::uint8_t* bgra) override {
        Job job;
        job.index = next_++;
        std::uint32_t width = 0, height = 0;
        std::vector<float> full;
        if (kind_ == ExportKind::ExrAlpha && g_floatFrames != nullptr && g_floatFrames(&full, &width, &height) &&
            width >= static_cast<std::uint32_t>(request_.width) &&
            height >= static_cast<std::uint32_t>(request_.height)) {
            // The back buffer can be larger than the output: keep its top left part.
            job.rgba.resize(static_cast<std::size_t>(request_.width) * request_.height * 4);
            for (std::int32_t y = 0; y < request_.height; ++y)
                std::copy_n(&full[static_cast<std::size_t>(y) * width * 4],
                            static_cast<std::size_t>(request_.width) * 4,
                            &job.rgba[static_cast<std::size_t>(y) * request_.width * 4]);
        } else {
            job.bgra.assign(bgra, bgra + static_cast<std::size_t>(request_.width) * request_.height * 4);
        }
        std::unique_lock<std::mutex> lock(mutex_);
        space_.wait(lock, [this] { return queue_.size() < workers_.size() * 2; });
        queue_.push_back(std::move(job));
        ready_.notify_one();
        if (!failure_.empty())
            error_ = failure_;
    }

    void Finish() override {
        Stop();
        if (error_.empty())
            error_ = failure_;
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        ready_.notify_all();
        for (auto& worker : workers_)
            if (worker.joinable())
                worker.join();
    }

    void Work() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        {
            ComPtr<IWICImagingFactory> factory;
            if (kind_ != ExportKind::ExrAlpha)
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                 __uuidof(IWICImagingFactory),
                                 reinterpret_cast<void**>(factory.GetAddressOf()));
            for (;;) {
                Job job;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    ready_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                    if (queue_.empty())
                        break; // stopped, and everything is written
                    job = std::move(queue_.front());
                    queue_.pop_front();
                    space_.notify_one();
                    if (!failure_.empty())
                        continue; // drain without writing
                }
                const std::wstring path = SequenceFileName(request_.path, job.index);
                const bool ok = kind_ == ExportKind::ExrAlpha
                                    ? SaveExr(job, path)
                                    : factory != nullptr && SavePng(factory.Get(), job, path);
                if (!ok) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (failure_.empty())
                        failure_ = path;
                }
            }
        }
        if (SUCCEEDED(com))
            CoUninitialize();
    }

    const std::uint8_t* Row(const Job& job, std::int32_t y) const {
        return &job.bgra[static_cast<std::size_t>(request_.height - 1 - y) * request_.width * 4];
    }

    bool SavePng(IWICImagingFactory* factory, const Job& job, const std::wstring& path) const {
        const bool alpha = kind_ == ExportKind::PngAlpha;
        const std::int32_t w = request_.width, h = request_.height;
        const float background = request_.blackBackground ? 0.0f : 1.0f;
        std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * h * (alpha ? 4 : 3));
        std::uint8_t* q = out.data();
        for (std::int32_t y = 0; y < h; ++y) {
            const std::uint8_t* p = Row(job, y);
            for (std::int32_t x = 0; x < w; ++x, p += 4) {
                if (!alpha || p[3] == 255) {
                    q[0] = p[0];
                    q[1] = p[1];
                    q[2] = p[2];
                } else {
                    const float a = p[3] / 255.0f;
                    for (int c = 0; c < 3; ++c)
                        q[c] = static_cast<std::uint8_t>(
                            (std::min)(255.0f, media::RemoveBackground(p[c] / 255.0f, a, background) * 255.0f + 0.5f));
                }
                if (alpha)
                    q[3] = p[3];
                q += alpha ? 4 : 3;
            }
        }
        return WritePng(factory, path, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), alpha, out);
    }

    // Linear, premultiplied.  Blending happened on display values, so the
    // background is removed there.
    bool SaveExr(Job& job, const std::wstring& path) const {
        const std::int32_t w = request_.width, h = request_.height;
        const float background = request_.blackBackground ? 0.0f : 1.0f;
        const bool fromFloat = !job.rgba.empty();
        if (!fromFloat) {
            job.rgba.resize(static_cast<std::size_t>(w) * h * 4);
            float table[256];
            for (int i = 0; i < 256; ++i)
                table[i] = ToLinear(i / 255.0f);
            float* q = job.rgba.data();
            for (std::int32_t y = 0; y < h; ++y) {
                const std::uint8_t* p = Row(job, y);
                for (std::int32_t x = 0; x < w; ++x, p += 4, q += 4) {
                    q[0] = table[p[2]];
                    q[1] = table[p[1]];
                    q[2] = table[p[0]];
                    q[3] = p[3] / 255.0f;
                }
            }
        }
        for (std::size_t i = 0; i < job.rgba.size(); i += 4) {
            float* q = &job.rgba[i];
            q[3] = (std::max)(0.0f, (std::min)(1.0f, q[3]));
            if (q[3] >= 1.0f)
                continue;
            for (int c = 0; c < 3; ++c)
                q[c] = ToLinear(media::RemoveBackground(ToDisplay((std::max)(0.0f, q[c])), q[3], background)) * q[3];
        }
        return WriteExrFile(path.c_str(), job.rgba, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
    }

    const ExportKind kind_;
    unsigned next_ = 0;
    std::mutex mutex_;
    std::condition_variable ready_, space_;
    std::deque<Job> queue_;
    std::vector<std::thread> workers_;
    std::wstring failure_;
    bool stop_ = false;
};

// ---- MP4 ---------------------------------------------------------------------

// Loaded at run time: Windows "N" editions have no Media Foundation.
struct MediaFoundation {
    decltype(&MFStartup) startup = nullptr;
    decltype(&MFShutdown) shutdown = nullptr;
    decltype(&MFCreateMediaType) createMediaType = nullptr;
    decltype(&MFCreateSample) createSample = nullptr;
    decltype(&MFCreateMemoryBuffer) createBuffer = nullptr;
    decltype(&MFCreateAttributes) createAttributes = nullptr;
    decltype(&MFCreateSinkWriterFromURL) createSinkWriter = nullptr;

    bool Load() {
        if (startup != nullptr)
            return createSinkWriter != nullptr;
        HMODULE plat = LoadLibraryW(L"mfplat.dll");
        HMODULE readWrite = LoadLibraryW(L"mfreadwrite.dll");
        if (plat == nullptr || readWrite == nullptr)
            return false;
        const auto get = [](HMODULE module, const char* name, auto* function) {
            *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(GetProcAddress(module, name));
            return *function != nullptr;
        };
        return get(plat, "MFShutdown", &shutdown) && get(plat, "MFCreateMediaType", &createMediaType) &&
               get(plat, "MFCreateSample", &createSample) && get(plat, "MFCreateMemoryBuffer", &createBuffer) &&
               get(plat, "MFCreateAttributes", &createAttributes) &&
               get(readWrite, "MFCreateSinkWriterFromURL", &createSinkWriter) &&
               get(plat, "MFStartup", &startup);
    }
};

MediaFoundation& Mf() {
    static MediaFoundation mf;
    return mf;
}

HRESULT SetPair(IMFMediaType* type, REFGUID key, std::uint32_t high, std::uint32_t low) {
    return type->SetUINT64(key, static_cast<UINT64>(high) << 32 | low);
}

std::uint32_t ConfiguredMegabits() {
    char path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = length > 0 && length < MAX_PATH ? std::strrchr(path, '\\') : nullptr;
    if (slash == nullptr)
        return 0;
    slash[1] = '\0';
    if (strcat_s(path, "Data\\Renderer.ini") != 0)
        return 0;
    return GetPrivateProfileIntA("Video", "Mp4Mbps", 0, path); // 0 = automatic
}

class Mp4Sink final : public ExportSink {
public:
    explicit Mp4Sink(const ExportRequest& request) : ExportSink(request) {}
    ~Mp4Sink() override {
        writer_.Reset();
        if (started_)
            Mf().shutdown();
    }

    bool Open(bool hevc, std::wstring* error) {
        const bool en = request_.english;
        const auto fail = [&](const wchar_t* text, HRESULT hr) {
            *error = std::wstring(text) + L"\n(" + HexResult(hr) + L")";
            return false;
        };
        if (!Mf().Load()) {
            *error = en ? L"Media Foundation is not available on this Windows (N editions need the Media Feature Pack)."
                        : L"\u3053\u306E Windows \u3067\u306F Media Foundation \u3092\u4F7F\u3048\u307E\u305B\u3093\uFF08N \u30A8\u30C7\u30A3\u30B7\u30E7\u30F3\u306F Media Feature Pack \u304C\u5FC5\u8981\u3067\u3059\uFF09\u3002";
            return false;
        }
        HRESULT hr = Mf().startup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(hr))
            return fail(L"MFStartup", hr);
        started_ = true;
        width_ = request_.width & ~1; // 4:2:0 needs even sizes: an odd last column / row is dropped
        height_ = request_.height & ~1;
        if (width_ < 2 || height_ < 2)
            return fail(en ? L"The output size is too small." : L"\u51FA\u529B\u30B5\u30A4\u30BA\u304C\u5C0F\u3055\u3059\u304E\u307E\u3059\u3002", E_INVALIDARG);
        media::FrameRateOf(request_.fps, &rateNumerator_, &rateDenominator_);
        LoadAudio();

        // Hardware encoder first; some refuse unusual sizes, then the software one.
        for (const bool hardware : {true, false}) {
            const HRESULT result = Build(hevc, hardware);
            if (SUCCEEDED(result))
                return true;
            writer_.Reset();
            DeleteFileW(request_.path.c_str());
            // The first attempt can still hold the file: its own error says more.
            if (hardware || result != HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION))
                hr = result;
        }
        if (hevc)
            return fail(en ? L"No H.265 encoder accepts this size. Choose MP4 (H.264) instead."
                           : L"\u3053\u306E\u30B5\u30A4\u30BA\u306B\u5BFE\u5FDC\u3059\u308B H.265 \u30A8\u30F3\u30B3\u30FC\u30C0\u30FC\u304C\u3042\u308A\u307E\u305B\u3093\u3002MP4 (H.264) \u3092\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002", hr);
        return fail(en ? L"The MP4 file could not be created (file in use, or a size the encoder does not support)."
                       : L"MP4 \u30D5\u30A1\u30A4\u30EB\u3092\u4F5C\u6210\u3067\u304D\u307E\u305B\u3093\uFF08\u30D5\u30A1\u30A4\u30EB\u304C\u4F7F\u7528\u4E2D\u304B\u3001\u30A8\u30F3\u30B3\u30FC\u30C0\u30FC\u304C\u5BFE\u5FDC\u3057\u306A\u3044\u30B5\u30A4\u30BA\u3067\u3059\uFF09\u3002", hr);
    }

private:
    void LoadAudio() {
        if (request_.wavPath.empty())
            return;
        std::vector<std::uint8_t> file;
        if (FILE* f = _wfopen(request_.wavPath.c_str(), L"rb")) {
            std::uint8_t block[65536];
            std::size_t n;
            while ((n = std::fread(block, 1, sizeof(block), f)) > 0)
                file.insert(file.end(), block, block + n);
            std::fclose(f);
        }
        if (!media::DecodeWave(file, request_.seconds, &audio_, &audioRate_)) {
            audio_.clear();
            audioProblem_ = true; // reported at the end; the video is still written
        }
    }

    HRESULT Build(bool hevc, bool hardware) {
        ComPtr<IMFAttributes> attributes;
        HRESULT hr = Mf().createAttributes(&attributes, 2);
        if (SUCCEEDED(hr))
            hr = attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
        if (SUCCEEDED(hr))
            hr = Mf().createSinkWriter(request_.path.c_str(), nullptr, attributes.Get(), &writer_);
        if (FAILED(hr))
            return hr;

        const double fps = static_cast<double>(rateNumerator_) / rateDenominator_;
        const double bits = VideoBitsPerSecond(hevc, width_, height_, fps);
        ComPtr<IMFMediaType> output, input;
        hr = VideoType(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264, &output);
        if (SUCCEEDED(hr))
            hr = output->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>((std::min)(bits, 240e6)));
        if (SUCCEEDED(hr) && !hevc)
            hr = output->SetUINT32(MF_MT_MPEG2_PROFILE, 100); // eAVEncH264VProfile_High
        if (SUCCEEDED(hr))
            hr = writer_->AddStream(output.Get(), &videoStream_);
        if (SUCCEEDED(hr))
            hr = VideoType(MFVideoFormat_NV12, &input);
        if (SUCCEEDED(hr))
            hr = input->SetUINT32(MF_MT_DEFAULT_STRIDE, static_cast<UINT32>(width_));
        if (SUCCEEDED(hr))
            hr = writer_->SetInputMediaType(videoStream_, input.Get(), nullptr);
        if (SUCCEEDED(hr) && !audio_.empty())
            hr = AddAudio();
        if (SUCCEEDED(hr))
            hr = writer_->BeginWriting();
        return hr;
    }

    HRESULT VideoType(REFGUID subtype, IMFMediaType** out) const {
        ComPtr<IMFMediaType> type;
        HRESULT hr = Mf().createMediaType(&type);
        if (SUCCEEDED(hr))
            hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(hr))
            hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
        if (SUCCEEDED(hr))
            hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (SUCCEEDED(hr))
            hr = SetPair(type.Get(), MF_MT_FRAME_SIZE, static_cast<std::uint32_t>(width_), static_cast<std::uint32_t>(height_));
        if (SUCCEEDED(hr))
            hr = SetPair(type.Get(), MF_MT_FRAME_RATE, rateNumerator_, rateDenominator_);
        if (SUCCEEDED(hr))
            hr = SetPair(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        // Tell players which matrix BgraToNv12 used.
        if (SUCCEEDED(hr)) {
            type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
            type->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
            type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
            type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
            *out = type.Detach();
        }
        return hr;
    }

    HRESULT AddAudio() {
        ComPtr<IMFMediaType> types[2];
        HRESULT hr = S_OK;
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i) { // 0 AAC (file), 1 PCM (input)
            hr = Mf().createMediaType(&types[i]);
            if (FAILED(hr))
                break;
            IMFMediaType* t = types[i].Get();
            t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            t->SetGUID(MF_MT_SUBTYPE, i == 0 ? MFAudioFormat_AAC : MFAudioFormat_PCM);
            t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, audioRate_);
            t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            if (i == 0) {
                t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); // 192 kbit/s
            } else {
                t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, audioRate_ * 4);
                t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
            }
        }
        if (SUCCEEDED(hr))
            hr = writer_->AddStream(types[0].Get(), &audioStream_);
        if (SUCCEEDED(hr))
            hr = writer_->SetInputMediaType(audioStream_, types[1].Get(), nullptr);
        return hr;
    }

    LONGLONG TimeOf(std::uint64_t frame) const {
        return static_cast<LONGLONG>(static_cast<double>(frame) * 1e7 * rateDenominator_ / rateNumerator_ + 0.5);
    }

    template <typename Fill>
    HRESULT Write(DWORD stream, DWORD bytes, LONGLONG time, LONGLONG duration, Fill&& fill) {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> sample;
        BYTE* data = nullptr;
        HRESULT hr = Mf().createBuffer(bytes, &buffer);
        if (SUCCEEDED(hr))
            hr = buffer->Lock(&data, nullptr, nullptr);
        if (FAILED(hr))
            return hr;
        fill(data);
        buffer->Unlock();
        hr = buffer->SetCurrentLength(bytes);
        if (SUCCEEDED(hr))
            hr = Mf().createSample(&sample);
        if (SUCCEEDED(hr))
            hr = sample->AddBuffer(buffer.Get());
        if (SUCCEEDED(hr))
            hr = sample->SetSampleTime(time);
        if (SUCCEEDED(hr))
            hr = sample->SetSampleDuration(duration);
        return SUCCEEDED(hr) ? writer_->WriteSample(stream, sample.Get()) : hr;
    }

    // Audio up to `time`, in blocks of at most a second, interleaved with the video.
    HRESULT WriteAudioUntil(LONGLONG time) {
        const std::size_t frames = audio_.size() / 2;
        const std::size_t end = (std::min)(frames, static_cast<std::size_t>(static_cast<double>(time) * audioRate_ / 1e7));
        HRESULT hr = S_OK;
        while (SUCCEEDED(hr) && audioWritten_ < end) {
            const std::size_t count = (std::min<std::size_t>)(end - audioWritten_, audioRate_);
            const std::int16_t* source = &audio_[audioWritten_ * 2];
            hr = Write(audioStream_, static_cast<DWORD>(count * 4),
                       static_cast<LONGLONG>(static_cast<double>(audioWritten_) * 1e7 / audioRate_),
                       static_cast<LONGLONG>(static_cast<double>(count) * 1e7 / audioRate_),
                       [&](BYTE* data) { std::memcpy(data, source, count * 4); });
            audioWritten_ += count;
        }
        return hr;
    }

    void Frame(const std::uint8_t* bgra) override {
        const LONGLONG time = TimeOf(frame_), next = TimeOf(frame_ + 1);
        HRESULT hr = Write(videoStream_, static_cast<DWORD>(width_ * height_ * 3 / 2), time, next - time, [&](BYTE* data) {
            media::BgraToNv12(bgra, request_.width, request_.height, width_, height_, data);
        });
        ++frame_;
        if (SUCCEEDED(hr) && !audio_.empty())
            hr = WriteAudioUntil(next);
        if (FAILED(hr))
            error_ = request_.path + L"\n(" + HexResult(hr) + L")";
    }

    void Finish() override {
        if (writer_ != nullptr && frame_ > 0) {
            const HRESULT hr = writer_->Finalize();
            if (FAILED(hr) && error_.empty())
                error_ = request_.path + L"\n(" + HexResult(hr) + L")";
        }
        writer_.Reset();
        if (frame_ == 0)
            DeleteFileW(request_.path.c_str());
        if (error_.empty() && audioProblem_)
            error_ = NoSoundMessage();
    }

    ComPtr<IMFSinkWriter> writer_;
    DWORD videoStream_ = 0, audioStream_ = 0;
    std::int32_t width_ = 0, height_ = 0;
    std::uint32_t rateNumerator_ = 30, rateDenominator_ = 1;
    std::uint64_t frame_ = 0;
    std::vector<std::int16_t> audio_;
    std::uint32_t audioRate_ = 48000;
    std::size_t audioWritten_ = 0;
    bool started_ = false, audioProblem_ = false;
};

} // namespace

double VideoBitsPerSecond(bool hevc, std::int32_t width, std::int32_t height, double fps) {
    const double configured = ConfiguredMegabits() * 1e6;
    if (configured > 0)
        return configured;
    // 1080p30: about 12 Mbit/s for H.264
    return (std::max)(4e6, (hevc ? 0.12 : 0.2) * width * height * (std::min)(fps, 60.0));
}

const wchar_t* ExportFilter(bool english) {
    return english ? L"AVI files(*.avi)\0*.avi\0"
                     L"MP4 H.264(*.mp4)\0*.mp4\0"
                     L"MP4 H.265 / HEVC(*.mp4)\0*.mp4\0"
                     L"PNG sequence, transparent(*.png)\0*.png\0"
                     L"PNG sequence, with background(*.png)\0*.png\0"
                     L"EXR sequence, transparent(*.exr)\0*.exr\0"
                     L"All Files(*.*)\0*.*\0"
                   : L"AVI files(*.avi)\0*.avi\0"
                     L"MP4 H.264(*.mp4)\0*.mp4\0"
                     L"MP4 H.265 / HEVC(*.mp4)\0*.mp4\0"
                     L"\u9023\u756A PNG \u900F\u904E(*.png)\0*.png\0"
                     L"\u9023\u756A PNG \u80CC\u666F\u3064\u304D(*.png)\0*.png\0"
                     L"\u9023\u756A EXR \u900F\u904E(*.exr)\0*.exr\0"
                     L"All Files(*.*)\0*.*\0";
}

void SetFloatFrameSource(FloatFrameSource source) {
    g_floatFrames = source;
}

IPushSource* CreateExportSink(ExportKind kind, const ExportRequest& request, std::wstring* error) {
    if (request.width <= 0 || request.height <= 0) {
        *error = L"invalid size";
        return nullptr;
    }
    if (kind == ExportKind::Mp4H264 || kind == ExportKind::Mp4Hevc) {
        const bool hevc = kind == ExportKind::Mp4Hevc;
        auto* sink = new Mp4Sink(request);
        if (sink->Open(hevc, error))
            return sink;
        sink->Release();
        return CreateFfmpegSink(hevc, request, error); // no encoder in Media Foundation (Wine)
    }
    if (IsImageSequence(kind))
        return new SequenceSink(request, kind);
    if (kind == ExportKind::Avi)
        return CreateAviSink(request, error);
    *error = L"unsupported format";
    return nullptr;
}

} // namespace mikudancestudio

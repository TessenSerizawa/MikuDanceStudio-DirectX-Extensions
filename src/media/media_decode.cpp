// See media_decode.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <vfw.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <memory>
#include <type_traits>
#include <vector>

#include "mikudancestudio/media_decode.hpp"

namespace mikudancestudio {
namespace {

using Microsoft::WRL::ComPtr;

// IID_IAVIStream and IID_IGetFrame: vfw.h declares them, no SDK library defines them.
constexpr GUID kAviStreamId{0x00020021, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
constexpr GUID kGetFrameId{0x00020023, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

// Loaded at run time: Windows "N" editions have no Media Foundation.
struct Library {
    decltype(&MFStartup) startup = nullptr;
    decltype(&MFCreateMediaType) createMediaType = nullptr;
    decltype(&MFCreateAttributes) createAttributes = nullptr;
    decltype(&MFCreateSourceReaderFromURL) createReader = nullptr;
    bool ready = false;

    Library() {
        const HMODULE plat = LoadLibraryW(L"mfplat.dll"),
                      readWrite = LoadLibraryW(L"mfreadwrite.dll");
        if (plat == nullptr || readWrite == nullptr)
            return;
        const auto get = [](HMODULE module, const char* name, auto* function) {
            *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(
                GetProcAddress(module, name));
            return *function != nullptr;
        };
        ready = get(plat, "MFStartup", &startup) &&
                get(plat, "MFCreateMediaType", &createMediaType) &&
                get(plat, "MFCreateAttributes", &createAttributes) &&
                get(readWrite, "MFCreateSourceReaderFromURL", &createReader) &&
                SUCCEEDED(startup(MF_VERSION, MFSTARTUP_LITE)); // stays for the life of the process
    }
};
Library& Mf() {
    static Library library;
    return library;
}

constexpr DWORD kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD kAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
constexpr DWORD kAll = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);
constexpr DWORD kSource = static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE);

std::wstring Failure(const wchar_t* step, HRESULT hr) {
    wchar_t text[128];
    swprintf_s(text, L"%ls (0x%08lX)", step, static_cast<unsigned long>(hr));
    return text;
}

bool OpenReader(const wchar_t* path, bool video, ComPtr<IMFSourceReader>* reader,
                std::wstring* problem) {
    Library& mf = Mf();
    if (!mf.ready) {
        *problem = L"Media Foundation";
        return false;
    }
    ComPtr<IMFAttributes> attributes;
    HRESULT hr = mf.createAttributes(&attributes, 1);
    if (SUCCEEDED(hr) && video)
        hr = attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (SUCCEEDED(hr))
        hr = mf.createReader(path, attributes.Get(), reader->ReleaseAndGetAddressOf());
    ComPtr<IMFMediaType> type;
    const DWORD stream = video ? kVideo : kAudio;
    if (SUCCEEDED(hr))
        hr = mf.createMediaType(&type);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_MAJOR_TYPE, video ? MFMediaType_Video : MFMediaType_Audio);
    if (SUCCEEDED(hr))
        hr = type->SetGUID(MF_MT_SUBTYPE, video ? MFVideoFormat_RGB32 : MFAudioFormat_PCM);
    if (SUCCEEDED(hr) && !video)
        hr = type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr))
        hr = (*reader)->SetStreamSelection(kAll, FALSE);
    if (SUCCEEDED(hr))
        hr = (*reader)->SetStreamSelection(stream, TRUE);
    if (SUCCEEDED(hr))
        hr = (*reader)->SetCurrentMediaType(stream, nullptr, type.Get());
    if (FAILED(hr))
        *problem = Failure(L"IMFSourceReader", hr);
    return SUCCEEDED(hr);
}

bool HasExtension(const wchar_t* path, std::initializer_list<const wchar_t*> extensions) {
    const wchar_t* const dot = std::wcsrchr(path, L'.');
    return dot != nullptr && std::any_of(extensions.begin(), extensions.end(),
                                         [dot](const wchar_t* e) { return _wcsicmp(dot, e) == 0; });
}

bool FileTimeOf(const std::wstring& path, FILETIME* time) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ||
        data.nFileSizeLow <= 44)
        return false;
    *time = data.ftLastWriteTime;
    return true;
}

// ---- video -------------------------------------------------------------------------

class Video {
public:
    bool Open(const wchar_t* path, std::wstring* problem) {
        if (!OpenReader(path, true, &reader_, problem) || !ReadFormat(problem))
            return false;
        PROPVARIANT value;
        PropVariantInit(&value);
        if (SUCCEEDED(reader_->GetPresentationAttribute(kSource, MF_PD_DURATION, &value)) &&
            value.vt == VT_UI8)
            duration_ = static_cast<LONGLONG>(value.uhVal.QuadPart);
        count_ = std::max<LONG>(1, static_cast<LONG>(duration_ * rate_ / scale_ / 10000000));
        if (Frame(0) == nullptr) {
            *problem = L"IMFSourceReader::ReadSample";
            return false;
        }
        return true;
    }

    void* Frame(LONG number) {
        number = std::clamp<LONG>(number, 0, count_ - 1);
        if (void* const kept = Kept(number))
            return kept;
        if (next_ < 0 || number < next_ ||
            number > next_ + 90) // far away: from the key frame before it
            Seek(number);
        void* shown = nullptr;
        while (next_ <= number) {
            LONG got = 0;
            void* const frame = Decode(&got);
            if (frame == nullptr)
                break;
            shown = frame;
            next_ = got + 1;
            if (got >= number)
                break;
        }
        if (shown == nullptr) // the end of the file: the last frame stays
            return frames_.empty() ? nullptr : frames_.front().bytes.data();
        frames_.front().last = std::max(frames_.front().last, number);
        return shown;
    }

    LONG rate_ = 30, scale_ = 1, count_ = 1, width_ = 0, height_ = 0;

private:
    struct Picture {
        LONG first, last; // shown for these frames
        std::vector<unsigned char> bytes;
    };

    bool ReadFormat(std::wstring* problem) {
        ComPtr<IMFMediaType> type;
        HRESULT hr = reader_->GetCurrentMediaType(kVideo, &type);
        UINT64 size = 0, rate = 0;
        if (SUCCEEDED(hr))
            hr = type->GetUINT64(MF_MT_FRAME_SIZE, &size);
        width_ = static_cast<LONG>(size >> 32);
        height_ = static_cast<LONG>(size & 0xFFFFFFFF);
        if (FAILED(hr) || width_ <= 0 || height_ <= 0 || width_ > 16384 || height_ > 16384) {
            *problem = Failure(L"MF_MT_FRAME_SIZE", hr);
            return false;
        }
        if (SUCCEEDED(type->GetUINT64(MF_MT_FRAME_RATE, &rate)) && (rate >> 32) != 0 &&
            (rate & 0xFFFFFFFF) != 0) {
            rate_ = static_cast<LONG>(rate >> 32);
            scale_ = static_cast<LONG>(rate & 0xFFFFFFFF);
        }
        UINT32 stride = 0;
        stride_ = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))
                      ? static_cast<LONG>(stride)
                      : width_ * 4;
        if (std::abs(stride_) < width_ * 4) // some decoders give the pitch in pixels
            stride_ = stride_ < 0 ? -width_ * 4 : width_ * 4;
        return true;
    }

    void* Kept(LONG number) {
        for (auto at = frames_.begin(); at != frames_.end(); ++at)
            if (number >= at->first && number <= at->last) {
                frames_.splice(frames_.begin(), frames_, at);
                return frames_.front().bytes.data();
            }
        return nullptr;
    }

    void Seek(LONG number) {
        PROPVARIANT value;
        PropVariantInit(&value);
        value.vt = VT_I8;
        value.hVal.QuadPart = static_cast<LONGLONG>(number) * scale_ * 10000000 / rate_ +
                              std::max<LONGLONG>(0, offset_);
        reader_->SetCurrentPosition(GUID_NULL, value);
        next_ = 0; // Decode says where it is
    }

    void* Decode(LONG* number) {
        for (int tries = 0; tries < 1000; ++tries) {
            DWORD flags = 0;
            LONGLONG time = 0;
            ComPtr<IMFSample> sample;
            if (FAILED(reader_->ReadSample(kVideo, 0, nullptr, &flags, &time, &sample)))
                return nullptr;
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                std::wstring ignored;
                const LONG width = width_, height = height_;
                // The size may only be settled with the first picture.
                if (!ReadFormat(&ignored) ||
                    (!frames_.empty() && (width != width_ || height != height_)))
                    return nullptr;
            }
            if ((flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) != 0)
                return nullptr;
            if (!sample)
                continue; // a gap
            if (offset_ < 0)
                offset_ = time; // the first picture may carry the delay of the encoder
            time = std::max<LONGLONG>(0, time - offset_);
            *number =
                static_cast<LONG>((time * rate_ + 5000000LL * scale_) / (10000000LL * scale_));
            return Keep(sample.Get(), *number);
        }
        return nullptr;
    }

    void* Keep(IMFSample* sample, LONG number) {
        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)))
            return nullptr;
        const std::size_t row = static_cast<std::size_t>(width_) * 4;
        const std::size_t size = sizeof(BITMAPINFOHEADER) + row * static_cast<std::size_t>(height_);
        // At most 256 MB, but always the shown frame and the one before.
        const std::size_t most = std::max<std::size_t>(2, (256u << 20) / size);
        Picture picture;
        if (frames_.size() >= most) { // use the memory of the oldest
            picture = std::move(frames_.back());
            frames_.pop_back();
        }
        picture.first = picture.last = number;
        picture.bytes.resize(size);
        BITMAPINFOHEADER header{};
        header.biSize = sizeof header;
        header.biWidth = width_;
        header.biHeight = height_; // bottom row first
        header.biPlanes = 1;
        header.biBitCount = 32;
        header.biCompression = BI_RGB;
        header.biSizeImage = static_cast<DWORD>(size - sizeof header);
        std::memcpy(picture.bytes.data(), &header, sizeof header);
        const auto copy = [&](const BYTE* top, LONG pitch) {
            for (LONG y = 0; y < height_; ++y)
                std::memcpy(picture.bytes.data() + sizeof header +
                                row * static_cast<std::size_t>(height_ - 1 - y),
                            top + static_cast<std::ptrdiff_t>(pitch) * y, row);
        };
        BYTE* bytes = nullptr;
        LONG pitch = 0;
        ComPtr<IMF2DBuffer> image;
        if (SUCCEEDED(buffer.As(&image)) && SUCCEEDED(image->Lock2D(&bytes, &pitch))) {
            copy(bytes, pitch);
            image->Unlock2D();
        } else {
            DWORD length = 0;
            if (FAILED(buffer->Lock(&bytes, nullptr, &length)))
                return nullptr;
            const std::size_t line = static_cast<std::size_t>(stride_ < 0 ? -stride_ : stride_);
            const bool whole = line >= row && length >= line * static_cast<std::size_t>(height_);
            if (whole)
                copy(stride_ < 0 ? bytes + line * static_cast<std::size_t>(height_ - 1) : bytes,
                     stride_);
            buffer->Unlock();
            if (!whole)
                return nullptr;
        }
        frames_.push_front(std::move(picture));
        return frames_.front().bytes.data();
    }

    ComPtr<IMFSourceReader> reader_;
    LONGLONG duration_ = 0, offset_ = -1;
    LONG stride_ = 0;
    LONG next_ = 0;             // the frame ReadSample gives next, about
    std::list<Picture> frames_; // the last used first
};

// Both interfaces share the video; MMD releases them one after the other.
class VideoStream final : public IAVIStream {
public:
    explicit VideoStream(std::shared_ptr<Video> video) : video_(std::move(video)) {}
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id != IID_IUnknown && id != kAviStreamId) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG left = InterlockedDecrement(&references_);
        if (left == 0)
            delete this;
        return static_cast<ULONG>(left);
    }
    STDMETHODIMP Create(LPARAM, LPARAM) override { return E_NOTIMPL; }
    STDMETHODIMP Info(AVISTREAMINFOW* info, LONG size) override {
        AVISTREAMINFOW all{};
        all.fccType = streamtypeVIDEO;
        all.dwScale = static_cast<DWORD>(video_->scale_);
        all.dwRate = static_cast<DWORD>(video_->rate_);
        all.dwLength = static_cast<DWORD>(video_->count_);
        all.rcFrame = {0, 0, video_->width_, video_->height_};
        std::memcpy(info, &all, std::min<std::size_t>(static_cast<std::size_t>(size), sizeof all));
        return S_OK;
    }
    STDMETHODIMP_(LONG) FindSample(LONG position, LONG) override { return position; }
    STDMETHODIMP ReadFormat(LONG, LPVOID, LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP SetFormat(LONG, LPVOID, LONG) override { return E_NOTIMPL; }
    STDMETHODIMP Read(LONG, LONG, LPVOID, LONG, LONG*, LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP Write(LONG, LONG, LPVOID, LONG, DWORD, LONG*, LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP Delete(LONG, LONG) override { return E_NOTIMPL; }
    STDMETHODIMP ReadData(DWORD, LPVOID, LONG*) override { return E_NOTIMPL; }
    STDMETHODIMP WriteData(DWORD, LPVOID, LONG) override { return E_NOTIMPL; }
    STDMETHODIMP SetInfo(AVISTREAMINFOW*, LONG) override { return E_NOTIMPL; }

private:
    ~VideoStream() = default;
    LONG references_ = 1;
    std::shared_ptr<Video> video_;
};

class VideoFrames final : public IGetFrame {
public:
    explicit VideoFrames(std::shared_ptr<Video> video) : video_(std::move(video)) {}
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (id != IID_IUnknown && id != kGetFrameId) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        *out = this;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG left = InterlockedDecrement(&references_);
        if (left == 0)
            delete this;
        return static_cast<ULONG>(left);
    }
    STDMETHODIMP_(LPVOID) GetFrame(LONG position) override { return video_->Frame(position); }
    STDMETHODIMP Begin(LONG, LONG, LONG) override { return S_OK; }
    STDMETHODIMP End() override { return S_OK; }
    STDMETHODIMP SetFormat(LPBITMAPINFOHEADER, LPVOID, int, int, int, int) override { return S_OK; }

private:
    ~VideoFrames() = default;
    LONG references_ = 1;
    std::shared_ptr<Video> video_;
};

} // namespace

bool IsSoundFile(const wchar_t* path) {
    return HasExtension(path, {L".mp3", L".m4a", L".aac", L".wma", L".flac", L".ogg", L".opus"});
}
bool IsVideoFile(const wchar_t* path) {
    return HasExtension(path, {L".mp4", L".mov", L".m4v", L".wmv", L".mkv", L".webm"});
}

std::wstring DecodeToWave(const std::wstring& path, std::wstring* problem) {
    const std::wstring target = path + L".wav";
    FILETIME source{}, before{};
    if (FileTimeOf(path, &source) && FileTimeOf(target, &before) &&
        CompareFileTime(&before, &source) >= 0)
        return target;
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES &&
        !FileTimeOf(target, &before)) {
        *problem = target; // something else has this name
        return {};
    }
    ComPtr<IMFSourceReader> reader;
    if (!OpenReader(path.c_str(), false, &reader, problem))
        return {};
    ComPtr<IMFMediaType> type;
    UINT32 channels = 0, rate = 0;
    HRESULT hr = reader->GetCurrentMediaType(kAudio, &type);
    if (SUCCEEDED(hr))
        hr = type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    if (SUCCEEDED(hr))
        hr = type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    if (FAILED(hr) || channels == 0 || channels > 8 || rate == 0) {
        *problem = Failure(L"MF_MT_AUDIO", hr);
        return {};
    }
    const std::wstring temporary = target + L".tmp";
    std::FILE* const file = _wfopen(temporary.c_str(), L"wb");
    if (file == nullptr) {
        *problem = target;
        return {};
    }
    // More than two channels (a film): only the front ones.
    const UINT32 kept = std::min(channels, 2u);
    std::uint64_t written = 0;
    unsigned char header[44] = {'R', 'I', 'F', 'F', 0,   0,  0, 0, 'W', 'A', 'V',
                                'E', 'f', 'm', 't', ' ', 16, 0, 0, 0,   1,   0};
    bool good = std::fwrite(header, 1, sizeof header, file) == sizeof header;
    std::vector<std::int16_t> front;
    LONGLONG start = -1;
    while (good) {
        DWORD flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(kAudio, 0, nullptr, &flags, &time, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
            good = false;
            break;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
            break;
        if (!sample)
            continue;
        if (start < 0) { // a track that begins later begins with silence
            start = std::max<LONGLONG>(0, time);
            const std::uint64_t silent = std::min<std::uint64_t>(
                static_cast<std::uint64_t>(start) * rate / 10000000, rate * 60ull);
            front.assign(static_cast<std::size_t>(silent) * kept, 0);
            good = std::fwrite(front.data(), 2, front.size(), file) == front.size();
            written += front.size() * 2;
        }
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* bytes = nullptr;
        DWORD length = 0;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer)) ||
            FAILED(buffer->Lock(&bytes, nullptr, &length))) {
            good = false;
            break;
        }
        const std::size_t frames = length / (2 * channels);
        front.resize(frames * kept);
        const auto* const in = reinterpret_cast<const std::int16_t*>(bytes);
        for (std::size_t i = 0; i < frames; ++i)
            for (UINT32 c = 0; c < kept; ++c)
                front[i * kept + c] = in[i * channels + c];
        buffer->Unlock();
        good = good && std::fwrite(front.data(), 2, front.size(), file) == front.size();
        written += front.size() * 2;
        good = good && written < 0x7FFFFFFF; // the limit of the .wav reader
    }
    const std::uint32_t size = static_cast<std::uint32_t>(written), riff = 36 + size,
                        average = rate * kept * 2;
    const std::uint16_t channelCount = static_cast<std::uint16_t>(kept),
                        frame = static_cast<std::uint16_t>(kept * 2), bits = 16;
    std::memcpy(header + 4, &riff, 4);
    std::memcpy(header + 22, &channelCount, 2);
    std::memcpy(header + 24, &rate, 4);
    std::memcpy(header + 28, &average, 4);
    std::memcpy(header + 32, &frame, 2);
    std::memcpy(header + 34, &bits, 2);
    std::memcpy(header + 36, "data", 4);
    std::memcpy(header + 40, &size, 4);
    good = good && written > 0 && std::fseek(file, 0, SEEK_SET) == 0 &&
           std::fwrite(header, 1, sizeof header, file) == sizeof header;
    good = std::fclose(file) == 0 && good;
    good = good && MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (!good) {
        DeleteFileW(temporary.c_str());
        *problem = Failure(target.c_str(), hr);
        return {};
    }
    return target;
}

bool OpenVideo(const wchar_t* path, IAVIStream** stream, IGetFrame** frames,
               std::wstring* problem) {
    const auto video = std::make_shared<Video>();
    if (!video->Open(path, problem))
        return false;
    *stream = new VideoStream(video);
    *frames = new VideoFrames(video);
    return true;
}

} // namespace mikudancestudio

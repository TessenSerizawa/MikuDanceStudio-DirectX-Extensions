// ===========================================================================
// Sinks without Windows multimedia components: uncompressed AVI (OpenDML) and
// MP4 through an ffmpeg process.  Used under Wine; see media_export.hpp.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "export_sink.hpp"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

namespace mikudancestudio {
namespace {

std::vector<std::uint8_t> ReadWhole(const std::wstring& path) {
    std::vector<std::uint8_t> data;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        std::uint8_t block[65536];
        std::size_t n;
        while ((n = std::fread(block, 1, sizeof(block), f)) > 0)
            data.insert(data.end(), block, block + n);
        std::fclose(f);
    }
    return data;
}

struct Bytes {
    std::vector<std::uint8_t> data;
    void U(std::uint64_t value, int size = 4) {
        for (int i = 0; i < size; ++i)
            data.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
    void Id(const char* id) { data.insert(data.end(), id, id + 4); }
    std::size_t Open(const char* id) { // chunk with a size patched by Close
        Id(id);
        U(0);
        return data.size();
    }
    void Close(std::size_t start) {
        const auto size = static_cast<std::uint32_t>(data.size() - start);
        std::memcpy(&data[start - 4], &size, 4);
    }
};

// ---- AVI -----------------------------------------------------------------------

// 32-bit bottom-up frames and the sound file's own samples, like the "AVI Raw"
// output of the DirectShow graph.  The file is a chain of RIFF parts of at most
// about 1 GB (OpenDML), so long recordings stay readable.
class AviSink final : public ExportSink {
public:
    explicit AviSink(const ExportRequest& request) : ExportSink(request) {}
    ~AviSink() override {
        if (file_ != nullptr)
            std::fclose(file_);
    }

    bool Open(std::wstring* error) {
        media::FrameRateOf(request_.fps, &rateNumerator_, &rateDenominator_);
        frameBytes_ = static_cast<std::uint32_t>(request_.width) * static_cast<std::uint32_t>(request_.height) * 4;
        LoadAudio();
        file_ = _wfopen(request_.path.c_str(), L"wb");
        if (file_ == nullptr) {
            *error = (request_.english ? L"The file could not be created:\n"
                                       : L"\u30D5\u30A1\u30A4\u30EB\u3092\u4F5C\u6210\u3067\u304D\u307E\u305B\u3093:\n") +
                     request_.path;
            return false;
        }
        std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);
        WriteHeader();
        BeginPart();
        if (!error_.empty()) {
            *error = error_;
            return false;
        }
        return true;
    }

private:
    static constexpr std::uint32_t kPartLimit = 1000u * 1000u * 1000u;
    static constexpr std::uint32_t kIndexEntries = 1024; // parts the header has room for

    struct Entry {
        std::uint32_t offset, size; // of the chunk header, from the part's 'movi'
    };
    struct Part {
        std::uint64_t indexAt;
        std::uint32_t indexSize, duration;
    };
    struct Stream {
        const char* id;
        const char* index;
        std::vector<Entry> chunks;
        std::vector<Part> parts;
        std::uint64_t units = 0; // frames / audio blocks written
        std::uint32_t partUnits = 0;
        std::uint32_t largest = 0;
    };

    void LoadAudio() {
        if (request_.wavPath.empty())
            return;
        const std::vector<std::uint8_t> wave = ReadWhole(request_.wavPath);
        const auto u32 = [&](std::size_t at) {
            std::uint32_t v;
            std::memcpy(&v, &wave[at], 4);
            return v;
        };
        if (wave.size() >= 12 && std::memcmp(&wave[0], "RIFF", 4) == 0 && std::memcmp(&wave[8], "WAVE", 4) == 0) {
            for (std::size_t at = 12; at + 8 <= wave.size();) {
                const std::size_t size = u32(at + 4), body = at + 8;
                const std::size_t available = (std::min)(size, wave.size() - body);
                if (std::memcmp(&wave[at], "fmt ", 4) == 0 && available >= 16)
                    waveFormat_.assign(&wave[body], &wave[body] + available);
                else if (std::memcmp(&wave[at], "data", 4) == 0 && available > 0)
                    audio_.assign(&wave[body], &wave[body] + available);
                if (size > wave.size())
                    break;
                at = body + size + (size & 1);
            }
        }
        if (waveFormat_.size() >= 16) {
            blockAlign_ = waveFormat_[12] | waveFormat_[13] << 8;
            std::memcpy(&bytesPerSecond_, &waveFormat_[8], 4);
        }
        if (blockAlign_ == 0 || bytesPerSecond_ == 0 || audio_.size() < blockAlign_) {
            audio_.clear();
            audioProblem_ = true;
            return;
        }
        audio_.resize((std::min)(audio_.size(), AudioBytesAt(request_.seconds)) / blockAlign_ * blockAlign_);
    }

    std::size_t AudioBytesAt(double seconds) const {
        return static_cast<std::size_t>((std::max)(0.0, seconds) * bytesPerSecond_ / blockAlign_ + 0.5) * blockAlign_;
    }

    void StreamHeader(Bytes& b, bool video) {
        const Stream& stream = video ? video_ : sound_;
        const auto list = b.Open("LIST");
        b.Id("strl");
        const auto header = b.Open("strh");
        b.Id(video ? "vids" : "auds");
        b.U(0); // handler
        b.U(0); // flags
        b.U(0); // priority, language
        b.U(0); // initial frames
        b.U(video ? rateDenominator_ : blockAlign_);
        b.U(video ? rateNumerator_ : bytesPerSecond_);
        b.U(0); // start
        b.U(stream.units);
        b.U(stream.largest);
        b.U(0xFFFFFFFFu); // quality
        b.U(video ? 0 : blockAlign_);
        b.U(0);
        b.U(video ? static_cast<std::uint32_t>(request_.width) : 0, 2);
        b.U(video ? static_cast<std::uint32_t>(request_.height) : 0, 2);
        b.Close(header);
        const auto format = b.Open("strf");
        if (video) {
            b.U(40);
            b.U(static_cast<std::uint32_t>(request_.width));
            b.U(static_cast<std::uint32_t>(request_.height)); // positive: bottom-up
            b.U(1, 2);
            b.U(32, 2);
            b.U(0); // BI_RGB
            b.U(frameBytes_);
            b.data.resize(b.data.size() + 16);
        } else {
            b.data.insert(b.data.end(), waveFormat_.begin(), waveFormat_.end());
        }
        b.Close(format);
        if (b.data.size() & 1)
            b.data.push_back(0);
        const auto index = b.Open("indx");
        b.U(4, 2); // longs per entry
        b.U(0, 2); // index of indexes
        b.U(stream.parts.size());
        b.Id(stream.id);
        b.data.resize(b.data.size() + 12);
        for (const Part& part : stream.parts) {
            b.U(part.indexAt, 8);
            b.U(part.indexSize);
            b.U(part.duration);
        }
        b.data.resize(index + 24 + kIndexEntries * 16);
        b.Close(index);
        b.Close(list);
    }

    // Written twice with the same size: at the start and, with the counts, at the end.
    void WriteHeader() {
        const std::uint32_t streams = audio_.empty() ? 1 : 2;
        Bytes b;
        b.Id("RIFF");
        b.U(firstRiffSize_);
        b.Id("AVI ");
        const auto list = b.Open("LIST");
        b.Id("hdrl");
        const auto main = b.Open("avih");
        b.U(static_cast<std::uint64_t>(1e6 * rateDenominator_ / rateNumerator_ + 0.5));
        const double perSecond = static_cast<double>(frameBytes_) * rateNumerator_ / rateDenominator_ + bytesPerSecond_;
        b.U(static_cast<std::uint32_t>((std::min)(perSecond, 4e9)));
        b.U(0);
        b.U(0x110); // has index, interleaved
        b.U(firstFrames_);
        b.U(0);
        b.U(streams);
        b.U(frameBytes_);
        b.U(static_cast<std::uint32_t>(request_.width));
        b.U(static_cast<std::uint32_t>(request_.height));
        b.data.resize(b.data.size() + 16);
        b.Close(main);
        StreamHeader(b, true);
        if (streams == 2)
            StreamHeader(b, false);
        const auto extended = b.Open("LIST");
        b.Id("odml");
        const auto total = b.Open("dmlh");
        b.U(video_.units);
        b.data.resize(total + 248);
        b.Close(total);
        b.Close(extended);
        b.Close(list);
        Put(b.data.data(), b.data.size());
    }

    void BeginPart() {
        if (partCount_ > 0) {
            riffAt_ = position_;
            Bytes b;
            b.Id("RIFF");
            b.U(0);
            b.Id("AVIX");
            Put(b.data.data(), b.data.size());
        }
        Bytes b;
        b.Id("LIST");
        b.U(0);
        Put(b.data.data(), b.data.size());
        moviAt_ = position_;
        Put("movi", 4);
        ++partCount_;
    }

    void Chunk(Stream& stream, const std::uint8_t* data, std::uint32_t size, std::uint32_t units) {
        const Entry entry{static_cast<std::uint32_t>(position_ - moviAt_), size};
        Bytes b;
        b.Id(stream.id);
        b.U(size);
        Put(b.data.data(), 8);
        Put(data, size);
        if (size & 1)
            Put("", 1);
        stream.chunks.push_back(entry);
        order_.push_back({&stream, entry});
        stream.units += units;
        stream.partUnits += units;
        stream.largest = (std::max)(stream.largest, size);
    }

    void EndPart() {
        for (Stream* stream : {&video_, &sound_}) {
            if (stream->chunks.empty())
                continue;
            Bytes b;
            const auto index = b.Open(stream->index);
            b.U(2, 2); // longs per entry
            b.U(0, 1); // no sub type
            b.U(1, 1); // index of chunks
            b.U(stream->chunks.size());
            b.Id(stream->id);
            b.U(moviAt_, 8);
            b.U(0);
            for (const Entry& entry : stream->chunks) {
                b.U(entry.offset + 8);
                b.U(entry.size);
            }
            b.Close(index);
            stream->parts.push_back({position_, static_cast<std::uint32_t>(b.data.size()), stream->partUnits});
            Put(b.data.data(), b.data.size());
            stream->chunks.clear();
            stream->partUnits = 0;
        }
        const auto moviSize = static_cast<std::uint32_t>(position_ - moviAt_);
        if (partCount_ == 1) { // index of the original AVI format, for old readers
            Bytes b;
            const auto index = b.Open("idx1");
            for (const auto& [stream, entry] : order_) {
                b.Id(stream->id);
                b.U(0x10); // key frame
                b.U(entry.offset);
                b.U(entry.size);
            }
            b.Close(index);
            Put(b.data.data(), b.data.size());
            firstFrames_ = static_cast<std::uint32_t>(video_.units);
            firstRiffSize_ = static_cast<std::uint32_t>(position_ - 8);
        }
        order_.clear();
        const std::uint64_t end = position_;
        PatchSize(moviAt_ - 4, moviSize);
        if (partCount_ > 1)
            PatchSize(riffAt_ + 4, static_cast<std::uint32_t>(end - riffAt_ - 8));
        Seek(end);
    }

    void Frame(const std::uint8_t* bgra) override {
        if (video_.partUnits > 0 && position_ - riffAt_ + frameBytes_ > kPartLimit && partCount_ < kIndexEntries) {
            EndPart();
            BeginPart();
        }
        Chunk(video_, bgra, frameBytes_, 1);
        Sound(static_cast<double>(video_.units) * rateDenominator_ / rateNumerator_);
    }

    void Sound(double until) {
        if (audio_.empty())
            return;
        const std::size_t end = (std::min)(audio_.size(), AudioBytesAt(until));
        if (end <= audioWritten_)
            return;
        const auto size = static_cast<std::uint32_t>(end - audioWritten_);
        Chunk(sound_, &audio_[audioWritten_], size, size / blockAlign_);
        audioWritten_ = end;
    }

    void Finish() override {
        if (video_.units == 0) {
            std::fclose(file_);
            file_ = nullptr;
            DeleteFileW(request_.path.c_str());
            return;
        }
        if (error_.empty()) {
            EndPart();
            Seek(0);
            WriteHeader();
        }
        if (std::fclose(file_) != 0 && error_.empty())
            error_ = request_.path;
        file_ = nullptr;
        if (error_.empty() && audioProblem_)
            error_ = NoSoundMessage();
    }

    void Put(const void* data, std::size_t size) {
        if (std::fwrite(data, 1, size, file_) != size && error_.empty())
            error_ = request_.path; // disk full
        position_ += size;
    }
    void Seek(std::uint64_t at) {
        if (_fseeki64(file_, static_cast<long long>(at), SEEK_SET) != 0 && error_.empty())
            error_ = request_.path;
        position_ = at;
    }
    void PatchSize(std::uint64_t at, std::uint32_t size) {
        Seek(at);
        Put(&size, 4);
    }

    FILE* file_ = nullptr;
    std::uint64_t position_ = 0, riffAt_ = 0, moviAt_ = 0;
    std::uint32_t frameBytes_ = 0, partCount_ = 0, firstFrames_ = 0, firstRiffSize_ = 0;
    std::uint32_t rateNumerator_ = 30, rateDenominator_ = 1;
    Stream video_{"00db", "ix00"}, sound_{"01wb", "ix01"};
    std::vector<std::pair<Stream*, Entry>> order_;
    std::vector<std::uint8_t> waveFormat_, audio_;
    std::uint32_t blockAlign_ = 0, bytesPerSecond_ = 0;
    std::size_t audioWritten_ = 0;
    bool audioProblem_ = false;
};

// ---- MP4 through ffmpeg --------------------------------------------------------

std::wstring Environment(const wchar_t* name) {
    wchar_t value[1024];
    const DWORD length = GetEnvironmentVariableW(name, value, 1024);
    return length > 0 && length < 1024 ? std::wstring(value, length) : std::wstring();
}

// Wine's own exports: the host path of a Windows path and the reverse.
std::wstring HostPath(const std::wstring& path) {
    using Function = char*(__cdecl*)(const wchar_t*);
    const auto convert = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_unix_file_name"));
    char* host = convert != nullptr ? convert(path.c_str()) : nullptr;
    if (host == nullptr)
        return std::wstring();
    wchar_t wide[4096];
    const int length = MultiByteToWideChar(CP_UTF8, 0, host, -1, wide, 4096);
    HeapFree(GetProcessHeap(), 0, host);
    return length > 0 ? std::wstring(wide) : std::wstring();
}

std::wstring DosPath(const std::wstring& path) {
    using Function = wchar_t*(__cdecl*)(const char*);
    const auto convert = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "wine_get_dos_file_name"));
    char host[4096];
    if (convert == nullptr || WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, host, 4096, nullptr, nullptr) == 0)
        return std::wstring();
    wchar_t* dos = convert(host);
    if (dos == nullptr)
        return std::wstring();
    std::wstring result(dos);
    HeapFree(GetProcessHeap(), 0, dos);
    return result;
}

// True when the file has a complete movie index, i.e. ffmpeg finished it.
bool HasMovieIndex(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (f == nullptr)
        return false;
    bool found = false;
    std::uint64_t at = 0;
    std::uint8_t box[16];
    while (!found && _fseeki64(f, static_cast<long long>(at), SEEK_SET) == 0 && std::fread(box, 1, 16, f) == 16) {
        std::uint64_t size = 0;
        for (int i = 0; i < 4; ++i)
            size = size << 8 | box[i];
        if (size == 1) {
            size = 0;
            for (int i = 8; i < 16; ++i)
                size = size << 8 | box[i];
        }
        found = std::memcmp(box + 4, "moov", 4) == 0;
        if (size < 8)
            break;
        at += size;
    }
    std::fclose(f);
    return found;
}

// Sends the frames over a local connection: Wine cannot hand a Windows pipe to
// a program of the host system.
class FfmpegSink final : public ExportSink {
public:
    explicit FfmpegSink(const ExportRequest& request) : ExportSink(request) {}
    ~FfmpegSink() override {
        if (connection_ != INVALID_SOCKET)
            closesocket(connection_);
        if (network_)
            WSACleanup();
    }

    bool Open(bool hevc, const std::wstring& ffmpeg) {
        width_ = request_.width & ~1;
        height_ = request_.height & ~1;
        if (width_ < 2 || height_ < 2)
            return false;
        const bool host = ffmpeg[0] == L'/'; // a program of the host system
        const std::wstring program = host ? DosPath(ffmpeg) : ffmpeg;
        output_ = request_.path;
        const std::wstring output = host ? HostPath(output_) : output_;
        std::wstring wave = request_.wavPath;
        if (!wave.empty()) {
            std::vector<std::int16_t> samples;
            std::uint32_t rate = 0;
            audioProblem_ = !media::DecodeWave(ReadWhole(wave), 0.1, &samples, &rate);
            wave = audioProblem_ ? std::wstring() : host ? HostPath(wave) : wave;
        }
        WSADATA data;
        if (program.empty() || output.empty() || WSAStartup(MAKEWORD(2, 2), &data) != 0)
            return false;
        network_ = true;
        const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(address);
        if (listener == INVALID_SOCKET ||
            bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0 || listen(listener, 1) != 0) {
            closesocket(listener);
            return false;
        }

        std::uint32_t numerator = 30, denominator = 1;
        media::FrameRateOf(request_.fps, &numerator, &denominator);
        const double fps = static_cast<double>(numerator) / denominator;
        const auto number = [](double v) { return std::to_wstring(static_cast<long long>(v)); };
        std::wstring command = L"\"" + ffmpeg + L"\" -hide_banner -loglevel error -nostdin -y -f rawvideo -pixel_format nv12"
                               L" -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 -video_size " +
                               number(width_) + L"x" + number(height_) + L" -framerate " + number(numerator) + L"/" +
                               number(denominator) + L" -i tcp://127.0.0.1:" + number(ntohs(address.sin_port));
        if (!wave.empty())
            command += L" -t " + std::to_wstring(request_.seconds) + L" -i \"" + wave + L"\" -map 0:v -map 1:a -c:a aac -b:a 192k";
        command += hevc ? L" -c:v libx265 -tag:v hvc1 -x265-params log-level=error" : L" -c:v libx264 -profile:v high";
        command += L" -pix_fmt yuv420p -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 -b:v " +
                   number(VideoBitsPerSecond(hevc, width_, height_, fps)) + L" -movflags +faststart -f mp4 \"" + output + L"\"";

        DeleteFileW(output_.c_str());
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        const bool started = CreateProcessW(program.c_str(), &command[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                            nullptr, nullptr, &startup, &process) != FALSE;
        if (started) {
            if (process.hThread != nullptr)
                CloseHandle(process.hThread);
            if (process.hProcess != nullptr)
                CloseHandle(process.hProcess);
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener, &set);
            timeval wait{20, 0};
            if (select(0, &set, nullptr, nullptr, &wait) == 1)
                connection_ = accept(listener, nullptr, nullptr);
        }
        closesocket(listener);
        if (connection_ == INVALID_SOCKET) {
            return false;
        }
        nv12_.resize(static_cast<std::size_t>(width_) * height_ * 3 / 2);
        return true;
    }

private:
    void Frame(const std::uint8_t* bgra) override {
        media::BgraToNv12(bgra, request_.width, request_.height, width_, height_, nv12_.data());
        for (std::size_t sent = 0; sent < nv12_.size();) {
            const int n = send(connection_, reinterpret_cast<const char*>(&nv12_[sent]),
                               static_cast<int>((std::min)(nv12_.size() - sent, std::size_t{1} << 20)), 0);
            if (n <= 0) {
                error_ = Problem();
                return;
            }
            sent += static_cast<std::size_t>(n);
        }
        ++frames_;
    }

    void Finish() override {
        // ffmpeg closes its end after the file is complete.
        shutdown(connection_, SD_SEND);
        const DWORD timeout = 10 * 60 * 1000;
        setsockopt(connection_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        char byte;
        while (recv(connection_, &byte, 1, 0) > 0) {
        }
        bool complete = false;
        for (int i = 0; i < 50 && !(complete = HasMovieIndex(output_)); ++i)
            Sleep(100);
        if (frames_ == 0)
            DeleteFileW(output_.c_str());
        else if (!complete && error_.empty())
            error_ = Problem();
        if (error_.empty() && audioProblem_)
            error_ = NoSoundMessage();
    }

    std::wstring Problem() const {
        return (request_.english ? L"ffmpeg stopped with an error (disk full, or an ffmpeg without the x264 / x265 encoder):\n"
                                 : L"ffmpeg \u304C\u30A8\u30E9\u30FC\u3067\u505C\u6B62\u3057\u307E\u3057\u305F\uFF08\u30C7\u30A3\u30B9\u30AF\u306E\u7A7A\u304D\u4E0D\u8DB3\u304B\u3001x264 / x265 \u3092\u542B\u307E\u306A\u3044 ffmpeg \u3067\u3059\uFF09\u3002\n") +
               output_;
    }

    SOCKET connection_ = INVALID_SOCKET;
    std::wstring output_;
    std::vector<std::uint8_t> nv12_;
    std::int32_t width_ = 0, height_ = 0;
    std::uint64_t frames_ = 0;
    bool network_ = false, audioProblem_ = false;
};

} // namespace

IPushSource* CreateAviSink(const ExportRequest& request, std::wstring* error) {
    auto* sink = new AviSink(request);
    if (sink->Open(error))
        return sink;
    sink->Release();
    return nullptr;
}

IPushSource* CreateFfmpegSink(bool hevc, const ExportRequest& request, std::wstring* error) {
    std::wstring ffmpeg = Environment(L"MIKUDANCESTUDIO_FFMPEG");
    if (ffmpeg.empty() && RunningOnWine())
        for (const wchar_t* path : {L"/usr/bin/ffmpeg", L"/usr/local/bin/ffmpeg"})
            if (ffmpeg.empty() && GetFileAttributesW(DosPath(path).c_str()) != INVALID_FILE_ATTRIBUTES)
                ffmpeg = path;
    if (ffmpeg.empty()) {
        if (RunningOnWine())
            *error = request.english
                         ? L"MP4 output on Linux needs ffmpeg. Install the ffmpeg package, or choose AVI or a PNG sequence."
                         : L"Linux \u3067\u306E MP4 \u51FA\u529B\u306B\u306F ffmpeg \u304C\u5FC5\u8981\u3067\u3059\u3002ffmpeg \u30D1\u30C3\u30B1\u30FC\u30B8\u3092\u5165\u308C\u308B\u304B\u3001AVI \u307E\u305F\u306F PNG \u9023\u756A\u3092\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002";
        return nullptr;
    }
    auto* sink = new FfmpegSink(request);
    if (sink->Open(hevc, ffmpeg))
        return sink;
    sink->Release();
    *error = (request.english ? L"ffmpeg could not be started: " : L"ffmpeg \u3092\u8D77\u52D5\u3067\u304D\u307E\u305B\u3093: ") + ffmpeg;
    return nullptr;
}

} // namespace mikudancestudio

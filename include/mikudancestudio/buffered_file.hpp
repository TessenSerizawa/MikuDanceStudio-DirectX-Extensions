// Block buffering for the loaders and the .pmm writer, which read and write one
// field at a time through a file descriptor (a system call each).
#pragma once

#include <io.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

namespace mikudancestudio {

// While it lives, ReadBuffered(fd, ...) takes the rest of the file from memory.
// Nothing else may move the descriptor's position meanwhile.
class ReadAhead {
public:
    explicit ReadAhead(int fd) : fd_(fd), outer_(Current()) {
        const __int64 length = _filelengthi64(fd), at = _telli64(fd);
        if (length > at && at >= 0 && length - at <= 0x7FFFFFFF) {
            data_.resize(static_cast<std::size_t>(length - at));
            std::size_t got = 0;
            while (got < data_.size()) {
                const int part = _read(
                    fd, data_.data() + got,
                    static_cast<unsigned>((std::min)(data_.size() - got, std::size_t(1) << 26)));
                if (part <= 0)
                    break;
                got += static_cast<std::size_t>(part);
            }
            data_.resize(got);
        }
        Current() = this;
    }
    ~ReadAhead() { Current() = outer_; }
    ReadAhead(const ReadAhead&) = delete;
    ReadAhead& operator=(const ReadAhead&) = delete;

    static ReadAhead* For(int fd) {
        for (ReadAhead* reader = Current(); reader != nullptr; reader = reader->outer_)
            if (reader->fd_ == fd)
                return reader;
        return nullptr;
    }
    int Read(void* out, unsigned count) {
        const std::size_t part = (std::min)(static_cast<std::size_t>(count), data_.size() - at_);
        if (part != 0)
            std::memcpy(out, data_.data() + at_, part);
        at_ += part;
        return static_cast<int>(part);
    }

    std::size_t Left() const { return data_.size() - at_; }

private:
    static ReadAhead*& Current() {
        static thread_local ReadAhead* current = nullptr;
        return current;
    }
    int fd_;
    ReadAhead* outer_;
    std::vector<char> data_;
    std::size_t at_ = 0;
};

inline int ReadBuffered(int fd, void* out, unsigned count) {
    ReadAhead* const reader = ReadAhead::For(fd);
    return reader != nullptr ? reader->Read(out, count) : _read(fd, out, count);
}

// Collects writes to one descriptor.  Finish() before anything else uses it.
class WriteBehind {
public:
    explicit WriteBehind(int fd) : fd_(fd) {
        data_.reserve(kBlock);
        Current() = this;
    }
    ~WriteBehind() {
        Finish();
        Current() = nullptr;
    }
    WriteBehind(const WriteBehind&) = delete;
    WriteBehind& operator=(const WriteBehind&) = delete;

    static WriteBehind* For(int fd) {
        return Current() != nullptr && Current()->fd_ == fd ? Current() : nullptr;
    }
    void Write(const void* bytes, unsigned count) {
        if (data_.size() + count > kBlock)
            Finish();
        const char* first = static_cast<const char*>(bytes);
        data_.insert(data_.end(), first, first + count);
    }
    // False once a write failed (disk full, drive gone).
    bool Finish() {
        std::size_t done = 0;
        while (good_ && done < data_.size()) {
            const int part =
                _write(fd_, data_.data() + done, static_cast<unsigned>(data_.size() - done));
            if (part <= 0)
                good_ = false;
            else
                done += static_cast<std::size_t>(part);
        }
        data_.clear();
        return good_;
    }

private:
    static constexpr std::size_t kBlock = 1 << 20;
    static WriteBehind*& Current() {
        static thread_local WriteBehind* current = nullptr;
        return current;
    }
    int fd_;
    bool good_ = true;
    std::vector<char> data_;
};

inline void WriteBuffered(int fd, const void* bytes, unsigned count) {
    if (WriteBehind* const writer = WriteBehind::For(fd))
        writer->Write(bytes, count);
    else
        _write(fd, bytes, count);
}

} // namespace mikudancestudio

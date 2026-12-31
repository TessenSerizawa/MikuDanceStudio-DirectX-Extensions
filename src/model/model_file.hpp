#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <io.h>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

namespace mikudancestudio::model_load {

struct InvalidModel {};

class ModelFile {
public:
    explicit ModelFile(int handle)
        : handle_(handle), end_(_filelengthi64(handle)), position_(_telli64(handle)) {}
    ModelFile(const ModelFile&) = delete;
    ModelFile& operator=(const ModelFile&) = delete;
    ~ModelFile() { Close(); }
    int Release() { return std::exchange(handle_, -1); }
    void Close() {
        if (handle_ >= 0)
            _close(Release());
    }

    // Extension: reads the rest of the file at once.  PMX files have millions of fields.
    void Buffer() {
        if (position_ < 0 || end_ - position_ <= 0 ||
            end_ - position_ > (std::numeric_limits<int>::max)())
            return;
        std::vector<char> data(static_cast<std::size_t>(end_ - position_));
        if (_read(handle_, data.data(), static_cast<unsigned>(data.size())) !=
            static_cast<int>(data.size()))
            throw InvalidModel{};
        data_ = std::move(data);
        bufferStart_ = position_;
    }

    std::int64_t Position() const { return position_; }
    bool AtEnd() const { return position_ == end_; }

    void Require(std::uint64_t count, std::uint32_t stride = 1) const {
        if (position_ < 0 || position_ > end_ || !stride ||
            count > static_cast<std::uint64_t>(end_ - position_) / stride)
            throw InvalidModel{};
    }
    void ReadBytes(void* target, std::size_t bytes) {
        Require(bytes);
        if (!data_.empty()) {
            if (bytes)
                std::memcpy(target, data_.data() + (position_ - bufferStart_), bytes);
            position_ += bytes;
            return;
        }
        if (bytes > static_cast<std::size_t>((std::numeric_limits<int>::max)()) ||
            _read(handle_, target, static_cast<unsigned>(bytes)) != static_cast<int>(bytes))
            throw InvalidModel{};
        position_ += bytes;
    }
    void Skip(std::uint32_t bytes) {
        Require(bytes);
        if (data_.empty() && bytes && _lseeki64(handle_, bytes, SEEK_CUR) != position_ + bytes)
            throw InvalidModel{};
        position_ += bytes;
    }
    template <class T> void Read(T& value) {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        ReadBytes(&value, sizeof value);
    }
    template <class T> T Read() {
        T value;
        Read(value);
        return value;
    }
    template <class T> bool ReadOptional(T& value) {
        if (AtEnd()) {
            value = {};
            return false;
        }
        Read(value);
        return true;
    }
    std::int32_t ReadIndex(unsigned width) {
        switch (width) {
        case 1:
            return Read<std::int8_t>();
        case 2:
            return Read<std::int16_t>();
        case 4:
            return Read<std::int32_t>();
        default:
            throw InvalidModel{};
        }
    }
    std::int32_t ReadVertexIndex(unsigned width) {
        switch (width) {
        case 1:
            return Read<std::uint8_t>();
        case 2:
            return Read<std::uint16_t>();
        case 4:
            return Read<std::int32_t>();
        default:
            throw InvalidModel{};
        }
    }

private:
    int handle_;
    const std::int64_t end_;
    std::int64_t position_;
    std::int64_t bufferStart_ = 0;
    std::vector<char> data_;
};

} // namespace mikudancestudio::model_load

// ===========================================================================
// MikuDanceStudio RHI - on-disk cache for compiled shaders and D3D12 PSOs
// ===========================================================================
// Files live in %LOCALAPPDATA%\MikuDanceStudio\ShaderCache (one file per
// key).  MIKUDANCESTUDIO_SHADER_CACHE=0 disables the cache; the folder may be
// deleted at any time.  Every entry carries a header with a format version
// and the full 128-bit key, so a stale or foreign file is simply ignored.
// ===========================================================================
#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mikudancestudio::rhi::cache {

// Incremental 128-bit key (two independent FNV-1a lanes).
class Key {
public:
    void Add(const void* data, std::size_t size);
    void Add(const std::string& text) {
        Add(text.data(), text.size());
        AddValue(text.size());
    }
    void Add(const char* text) { Add(std::string(text != nullptr ? text : "")); }
    template <typename T> void AddValue(const T& value) { Add(&value, sizeof(value)); }
    std::uint64_t a() const { return a_; }
    std::uint64_t b() const { return b_; }

private:
    std::uint64_t a_ = 1469598103934665603ull;
    std::uint64_t b_ = 0x9E3779B97F4A7C15ull;
};

bool Enabled();
// `kind` is a short file prefix ("fxc", "dxc", "pso").
bool Load(const char* kind, const Key& key, std::vector<std::uint8_t>* data);
void Store(const char* kind, const Key& key, const void* data, std::size_t size);
// Adds the size and timestamp of a loaded DLL, so a compiler or driver update
// invalidates the entries it produced.
void AddModuleIdentity(Key* key, HMODULE module);

} // namespace mikudancestudio::rhi::cache

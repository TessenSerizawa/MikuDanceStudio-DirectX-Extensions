// RHI entry points shared by both backends: format sizes, the device
// factory and runtime HLSL compilation through d3dcompiler_47.dll.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdio>

#include "mikudancestudio/rhi/rhi.hpp"
#include "rhi_cache.hpp"

namespace mikudancestudio::rhi {

namespace {
bool EnvFlag(const char* name) {
    char value[4] = {};
    return GetEnvironmentVariableA(name, value, sizeof(value)) > 0 && value[0] == '1';
}
} // namespace

void DebugLog(const std::string& message) {
    std::string line = "[MikuDanceStudio][rhi] " + message;
    if (line.empty() || line.back() != '\n')
        line += '\n';
    OutputDebugStringA(line.c_str());
    static const bool toConsole =
        EnvFlag("MIKUDANCESTUDIO_RHI_DEBUG") || EnvFlag("MIKUDANCESTUDIO_RHI_LOG") ||
        EnvFlag("MIKUDANCESTUDIO_RHI_STATS");
    if (toConsole) {
        // GUI processes (MikuDanceStudio.exe) have no stderr: append to a file
        // in the current directory instead.
        const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
        if (err != nullptr && err != INVALID_HANDLE_VALUE) {
            std::fputs(line.c_str(), stderr);
            std::fflush(stderr);
        } else {
            FILE* file = nullptr;
            if (fopen_s(&file, "mikudancestudio_rhi.log", "a") == 0 && file != nullptr) {
                std::fputs(line.c_str(), file);
                std::fclose(file);
            }
        }
    }
}

std::unique_ptr<Device> CreateD3D11Device(const DeviceOptions& options, std::string* error);
std::unique_ptr<Device> CreateD3D12Device(const DeviceOptions& options, std::string* error);

std::uint32_t FormatSize(Format format) {
    switch (format) {
    case Format::RGBA8_UNorm:
    case Format::BGRA8_UNorm:
    case Format::RGBA8_UInt:
    case Format::R32_Float:
    case Format::D24_UNorm_S8_UInt:
    case Format::D32_Float:
    case Format::R32_UInt:
        return 4;
    case Format::RG32_Float:
    case Format::RGBA16_Float:
        return 8;
    case Format::RGB32_Float:
        return 12;
    case Format::RGBA32_Float:
        return 16;
    case Format::R16_UInt:
    case Format::D16_UNorm:
    case Format::R32_SInt:
        return 4;
    case Format::RG32_UInt:
    case Format::RG32_SInt:
        return 8;
    case Format::RGBA32_UInt:
    case Format::RGBA32_SInt:
        return 16;
    case Format::R16_Float:
    case Format::R16_UNorm:
        return 2;
    case Format::RGB10A2_UNorm:
        return 4;
    case Format::R8_UNorm:
        return 1;
    case Format::RG16_Float:
    case Format::RG16_SInt:
    case Format::RG16_SNorm:
    case Format::RG16_UNorm:
        return 4;
    case Format::RGBA16_SInt:
    case Format::RGBA16_SNorm:
    case Format::RGBA16_UNorm:
        return 8;
    case Format::BC1_UNorm:
        return 8;
    case Format::BC2_UNorm:
    case Format::BC3_UNorm:
        return 16;
    case Format::Unknown:
        break;
    }
    return 0;
}

bool IsBlockCompressed(Format format) {
    return format == Format::BC1_UNorm || format == Format::BC2_UNorm ||
           format == Format::BC3_UNorm;
}

std::uint32_t RowPitch(Format format, std::uint32_t width) {
    if (IsBlockCompressed(format))
        return ((width + 3) / 4) * FormatSize(format);
    return width * FormatSize(format);
}

std::uint32_t RowCount(Format format, std::uint32_t height) {
    return IsBlockCompressed(format) ? (height + 3) / 4 : height;
}

std::unique_ptr<Device> CreateDevice(Backend backend, const DeviceOptions& options,
                                     std::string* error) {
    switch (backend) {
    case Backend::D3D11:
        return CreateD3D11Device(options, error);
    case Backend::D3D12:
        return CreateD3D12Device(options, error);
    }
    if (error != nullptr)
        *error = "unknown backend";
    return nullptr;
}

} // namespace mikudancestudio::rhi

// ---- disk cache ------------------------------------------------------------
namespace mikudancestudio::rhi::cache {
namespace {

constexpr std::uint32_t kMagic = 0x4344534Du; // "MSDC"
constexpr std::uint32_t kVersion = 1;

struct Header {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint64_t keyA;
    std::uint64_t keyB;
    std::uint64_t size;
};

const std::wstring& Directory() {
    static const std::wstring directory = [] {
        char flag[4] = {};
        if (GetEnvironmentVariableA("MIKUDANCESTUDIO_SHADER_CACHE", flag, sizeof(flag)) > 0 &&
            flag[0] == '0')
            return std::wstring();
        wchar_t base[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        if (length == 0 || length >= MAX_PATH)
            return std::wstring();
        std::wstring path = std::wstring(base) + L"\\MikuDanceStudio";
        CreateDirectoryW(path.c_str(), nullptr);
        path += L"\\ShaderCache";
        CreateDirectoryW(path.c_str(), nullptr);
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
            return std::wstring();
        return path;
    }();
    return directory;
}

std::wstring FileName(const char* kind, const Key& key) {
    wchar_t name[96];
    swprintf_s(name, L"\\%hs_%016llx%016llx.bin", kind, static_cast<unsigned long long>(key.a()),
               static_cast<unsigned long long>(key.b()));
    return Directory() + name;
}

} // namespace

void Key::Add(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        a_ = (a_ ^ bytes[i]) * 1099511628211ull;
        b_ = (b_ ^ bytes[i]) * 0x100000001B3ull + 0x632BE59BD9B4E019ull;
        b_ ^= b_ >> 29;
    }
}

bool Enabled() {
    return !Directory().empty();
}

bool Load(const char* kind, const Key& key, std::vector<std::uint8_t>* data) {
    if (!Enabled())
        return false;
    HANDLE file = CreateFileW(FileName(kind, key).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    Header header{};
    DWORD read = 0;
    bool ok = ReadFile(file, &header, sizeof(header), &read, nullptr) && read == sizeof(header) &&
              header.magic == kMagic && header.version == kVersion && header.keyA == key.a() &&
              header.keyB == key.b() && header.size > 0 && header.size < (64u << 20);
    if (ok) {
        data->resize(static_cast<std::size_t>(header.size));
        ok = ReadFile(file, data->data(), static_cast<DWORD>(header.size), &read, nullptr) &&
             read == header.size;
    }
    CloseHandle(file);
    if (!ok)
        data->clear();
    return ok;
}

void Store(const char* kind, const Key& key, const void* data, std::size_t size) {
    if (!Enabled() || data == nullptr || size == 0)
        return;
    const std::wstring path = FileName(kind, key);
    // Write a private temp file, then rename it over: readers never see a
    // half-written entry.
    wchar_t suffix[48]; // per process and thread: shaders compile on worker threads
    swprintf_s(suffix, L".%lu.%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    const std::wstring temp = path + suffix;
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    const Header header{kMagic, kVersion, key.a(), key.b(), size};
    DWORD written = 0;
    const bool ok = WriteFile(file, &header, sizeof(header), &written, nullptr) &&
                    written == sizeof(header) &&
                    WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr) &&
                    written == size;
    CloseHandle(file);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        DeleteFileW(temp.c_str());
}

void AddModuleIdentity(Key* key, HMODULE module) {
    wchar_t path[MAX_PATH] = {};
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (module != nullptr && GetModuleFileNameW(module, path, MAX_PATH) > 0 &&
        GetFileAttributesExW(path, GetFileExInfoStandard, &info)) {
        key->AddValue(info.nFileSizeLow);
        key->AddValue(info.nFileSizeHigh);
        key->AddValue(info.ftLastWriteTime.dwLowDateTime);
        key->AddValue(info.ftLastWriteTime.dwHighDateTime);
    } else {
        key->AddValue(0u);
    }
}

} // namespace mikudancestudio::rhi::cache

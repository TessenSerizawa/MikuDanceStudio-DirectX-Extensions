// Shorter names for files in deep folders; see long_path.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <winioctl.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "mikudancestudio/globals.hpp"
#include "mikudancestudio/long_path.hpp"
#include "mikudancestudio/mmd_app.hpp"

namespace mikudancestudio {
namespace {

std::wstring Extended(const std::wstring& path) {
    if (path.compare(0, 4, L"\\\\?\\") == 0)
        return path;
    if (path.compare(0, 2, L"\\\\") == 0)
        return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

std::wstring Plain(const std::wstring& path) {
    if (path.compare(0, 8, L"\\\\?\\UNC\\") == 0)
        return L"\\\\" + path.substr(8);
    return path.compare(0, 4, L"\\\\?\\") == 0 ? path.substr(4) : path;
}

std::wstring ShortFolder(const std::wstring& folder) {
    const std::wstring extended = Extended(folder);
    const DWORD size = GetShortPathNameW(extended.c_str(), nullptr, 0);
    if (size == 0)
        return std::wstring();
    std::vector<wchar_t> buffer(size);
    const DWORD length = GetShortPathNameW(extended.c_str(), buffer.data(), size);
    return length > 0 && length < size ? Plain(std::wstring(buffer.data(), length)) : std::wstring();
}

// Mount-point form of REPARSE_DATA_BUFFER (ntifs.h).
struct MountPointHeader {
    DWORD tag;
    WORD dataLength, reserved;
    WORD substituteOffset, substituteLength, printOffset, printLength;
};

std::wstring JunctionTo(const std::wstring& folder) {
    if (folder.size() < 3 || folder[1] != L':')
        return std::wstring(); // junctions reach local drives only
    wchar_t base[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (length == 0 || length > 150)
        return std::wstring();
    std::wstring link = std::wstring(base) + L"\\MikuDanceStudio";
    CreateDirectoryW(link.c_str(), nullptr);
    link += L"\\Links";
    CreateDirectoryW(link.c_str(), nullptr);
    std::uint64_t hash = 1469598103934665603ull;
    for (wchar_t c : folder) {
        hash ^= static_cast<std::uint64_t>(towlower(c));
        hash *= 1099511628211ull;
    }
    wchar_t name[24];
    swprintf_s(name, L"\\%016llx", static_cast<unsigned long long>(hash));
    link += name;
    // The name is derived from the target, so an existing link is the right one.
    if (GetFileAttributesW((link + L"\\.").c_str()) != INVALID_FILE_ATTRIBUTES)
        return link;
    if (!CreateDirectoryW(link.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return std::wstring();
    const std::wstring substitute = L"\\??\\" + folder;
    const std::size_t substituteBytes = substitute.size() * 2, printBytes = folder.size() * 2;
    std::vector<unsigned char> data(sizeof(MountPointHeader) + substituteBytes + 2 + printBytes + 2);
    if (data.size() > 16 * 1024)
        return std::wstring();
    MountPointHeader header{};
    header.tag = 0xA0000003; // IO_REPARSE_TAG_MOUNT_POINT
    header.dataLength = static_cast<WORD>(data.size() - 8);
    header.substituteLength = static_cast<WORD>(substituteBytes);
    header.printOffset = static_cast<WORD>(substituteBytes + 2);
    header.printLength = static_cast<WORD>(printBytes);
    std::memcpy(data.data(), &header, sizeof(header));
    std::memcpy(data.data() + sizeof(header), substitute.c_str(), substituteBytes);
    std::memcpy(data.data() + sizeof(header) + header.printOffset, folder.c_str(), printBytes);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    DWORD returned = 0;
    const bool ok = handle != INVALID_HANDLE_VALUE &&
                    DeviceIoControl(handle, 0x000900A4 /* FSCTL_SET_REPARSE_POINT */, data.data(),
                                    static_cast<DWORD>(data.size()), nullptr, 0, &returned, nullptr) != 0;
    if (handle != INVALID_HANDLE_VALUE)
        CloseHandle(handle);
    if (!ok) {
        RemoveDirectoryW(link.c_str());
        return std::wstring();
    }
    return link;
}

void ReportTooLong(HWND owner, const std::wstring& path) {
    const bool english = g_Block != nullptr && g_Block->EnglishUI() != 0;
    MessageBoxW(owner,
                ((english ? L"The path is too long. Move the file to a folder with a shorter path.\n\n"
                          : L"\u30D1\u30B9\u304C\u9577\u3059\u304E\u307E\u3059\u3002\u6D45\u3044\u30D5\u30A9\u30EB\u30C0\u30FC\u306B\u79FB\u3057\u3066\u304F\u3060\u3055\u3044\u3002\n\n") +
                 path).c_str(),
                L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
}

BOOL Run(OPENFILENAMEW* dialog, bool save) {
    std::vector<wchar_t> buffer(32768);
    wcsncpy_s(buffer.data(), buffer.size(), dialog->lpstrFile, _TRUNCATE);
    OPENFILENAMEW copy = *dialog;
    copy.lpstrFile = buffer.data();
    copy.nMaxFile = static_cast<DWORD>(buffer.size());
    if (!(save ? GetSaveFileNameW(&copy) : GetOpenFileNameW(&copy)))
        return FALSE;
    const std::wstring path = ShortenPath(buffer.data());
    if (path.size() >= dialog->nMaxFile || path.size() > 255) {
        ReportTooLong(dialog->hwndOwner, buffer.data());
        return FALSE;
    }
    wcscpy_s(dialog->lpstrFile, dialog->nMaxFile, path.c_str());
    dialog->nFilterIndex = copy.nFilterIndex;
    dialog->Flags = copy.Flags;
    const std::size_t slash = path.find_last_of(L"\\/"), dot = path.find_last_of(L'.');
    dialog->nFileOffset = static_cast<WORD>(slash == std::wstring::npos ? 0 : slash + 1);
    dialog->nFileExtension = static_cast<WORD>(dot == std::wstring::npos ? 0 : dot + 1);
    return TRUE;
}

} // namespace

bool FitsProjectFile(const std::wstring& path) {
    // 932 as in WideToSjis; the terminating zero is included in the count.
    return path.size() <= kMaxDirectPath &&
           WideCharToMultiByte(932, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr) <= 256;
}

std::wstring ShortenPath(const std::wstring& path) {
    if (FitsProjectFile(path))
        return path;
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash == 0)
        return path;
    const std::wstring folder = path.substr(0, slash), name = path.substr(slash);
    const std::wstring shortened = ShortFolder(folder);
    if (!shortened.empty() && FitsProjectFile(shortened + name))
        return shortened + name;
    const std::wstring link = JunctionTo(folder);
    if (!link.empty() && FitsProjectFile(link + name))
        return link + name;
    return !shortened.empty() && shortened.size() < folder.size() ? shortened + name : path;
}

void JoinTexturePath(wchar_t* destination, std::size_t count, const wchar_t* folder, const wchar_t* name) {
    std::wstring path = std::wstring(folder) + name;
    if (path.size() >= MAX_PATH || path.size() >= count) {
        // Without "..": a junction would resolve it in the wrong folder.
        std::vector<wchar_t> full(32768);
        const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
        if (length > 0 && length < full.size())
            path.assign(full.data(), length);
        if (path.size() >= MAX_PATH || path.size() >= count)
            path = ShortenPath(path);
        if (path.size() >= MAX_PATH || path.size() >= count)
            path.clear();
    }
    wcscpy_s(destination, count, path.c_str());
}

BOOL OpenFileNameLong(OPENFILENAMEW* dialog) {
    return Run(dialog, false);
}

BOOL SaveFileNameLong(OPENFILENAMEW* dialog) {
    return Run(dialog, true);
}

std::wstring DroppedPath(HDROP drop, UINT index, HWND owner) {
    const UINT length = DragQueryFileW(drop, index, nullptr, 0);
    std::vector<wchar_t> buffer(static_cast<std::size_t>(length) + 1);
    DragQueryFileW(drop, index, buffer.data(), length + 1);
    const std::wstring path = ShortenPath(buffer.data());
    if (path.size() <= 255)
        return path;
    ReportTooLong(owner, path);
    return std::wstring();
}

} // namespace mikudancestudio

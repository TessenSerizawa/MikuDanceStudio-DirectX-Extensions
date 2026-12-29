// Loading, calling and managing plug-ins; see plugin_host.hpp and docs/PLUGINS.md.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "mikudancestudio/plugin_host.hpp"

namespace mikudancestudio {
namespace {

constexpr unsigned kMenuFolder = kPluginMenuFirst;
constexpr unsigned kMenuRescan = kPluginMenuFirst + 1;
constexpr unsigned kMenuLog = kPluginMenuFirst + 2;
constexpr unsigned kMenuEmpty = kPluginMenuFirst + 3;
constexpr unsigned kMenuToggleFirst = kPluginMenuFirst + 0x10;
constexpr unsigned kMenuToggleLast = kPluginMenuFirst + 0xFF;
constexpr unsigned kMenuCommandFirst = kPluginMenuFirst + 0x100;

struct Command {
    int32_t id = 0;
    std::wstring text; // empty: separator
    bool checked = false, enabled = true;
    unsigned menuId = 0;
};

// One DLL found in the folder.  Never destroyed once loaded: threads a
// plug-in failed to stop may still hold its MdsHost.
struct Plugin {
    std::wstring key;    // "name.dll" or "name\name.dll"; also its name in Plugins.ini
    std::wstring folder; // with a final backslash
    std::wstring title;  // MdsPlugin::name, or the key
    std::wstring status; // why it is not running; empty when it is
    HMODULE module = nullptr;
    bool running = false;
    bool faulted = false; // crashed: never called again in this session
    MdsHost host{};
    union {
        MdsPlugin info;
        unsigned char room[1024]; // a newer plug-in may know a longer structure
    };
    std::vector<Command> commands;
    Plugin() { std::memset(room, 0, sizeof(room)); }
};

struct Task {
    Plugin* plugin;
    void(MDS_CALL* run)(void*);
    void* data;
};

struct HostState {
    bool started = false, disabled = false; // disabled: --no-plugins
    int calls = 0; // callbacks on the stack, of any plug-in
    PluginHostSetup setup;
    DWORD thread = 0;
    HMENU bar = nullptr, menu = nullptr;
    bool menuDirty = false;
    std::vector<std::unique_ptr<Plugin>> plugins;
    std::vector<std::wstring> notices; // shown between frames
    std::mutex mutex;                  // tasks, log file
    std::vector<Task> tasks;
};

HostState& State() {
    static HostState state;
    return state;
}

const wchar_t* Text(const wchar_t* japanese, const wchar_t* english) {
    return State().setup.english ? english : japanese;
}

std::wstring PluginFolder() { return State().setup.directory + L"plugins\\"; }
std::wstring LogPath() { return State().setup.directory + L"Data\\plugins.log"; }

// ---- log -------------------------------------------------------------------

void WriteLog(const std::wstring& source, const wchar_t* text) {
    auto& s = State();
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t time[40];
    swprintf_s(time, L"%04u-%02u-%02u %02u:%02u:%02u ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const std::wstring line = time + (L"[" + source + L"] ") + text + L"\r\n";
    OutputDebugStringW(line.c_str());
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0,
                                          nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>((std::max)(bytes, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), &utf8[0], bytes, nullptr, nullptr);
    std::lock_guard<std::mutex> lock(s.mutex);
    WIN32_FILE_ATTRIBUTE_DATA info{};
    const bool large = GetFileAttributesExW(LogPath().c_str(), GetFileExInfoStandard, &info) &&
                       (info.nFileSizeHigh != 0 || info.nFileSizeLow > 1024 * 1024);
    if (large) // keep one older file
        MoveFileExW(LogPath().c_str(), (LogPath() + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    if (FILE* file = _wfopen(LogPath().c_str(), L"ab")) {
        std::fwrite(utf8.data(), 1, utf8.size(), file);
        std::fclose(file);
    }
}

// ---- settings: Data\Plugins.ini ----------------------------------------------
// [Disabled] key=1; [Loading] File=key while a DLL is being loaded, so that a
// plug-in that takes the application down is left out the next time.

std::wstring IniPath() { return State().setup.directory + L"Data\\Plugins.ini"; }

void WriteIni(const wchar_t* section, const wchar_t* name, const wchar_t* value) {
    const std::wstring path = IniPath();
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (value == nullptr)
            return;
        CreateDirectoryW((State().setup.directory + L"Data").c_str(), nullptr);
        // UTF-16, or names outside the system code page would be lost.
        if (FILE* file = _wfopen(path.c_str(), L"wb")) {
            std::fwrite(L"\uFEFF", sizeof(wchar_t), 1, file);
            std::fclose(file);
        }
    }
    WritePrivateProfileStringW(section, name, value, path.c_str());
}

bool Enabled(const Plugin& p) {
    return GetPrivateProfileIntW(L"Disabled", p.key.c_str(), 0, IniPath().c_str()) == 0;
}

// ---- guarded calls -----------------------------------------------------------

struct Fault {
    DWORD code = 0;
    void* address = nullptr;
};

#if defined(_MSC_VER)
int FaultFilter(const EXCEPTION_POINTERS* e, Fault* fault) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_BREAKPOINT)
        return EXCEPTION_CONTINUE_SEARCH; // crash dump / debugger
    fault->code = code;
    fault->address = e->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}
template <typename Call> bool Guarded(Call& call, Fault* fault) {
    __try {
        call();
        return true;
    } __except (FaultFilter(GetExceptionInformation(), fault)) {
        return false;
    }
}
#else
template <typename Call> bool Guarded(Call& call, Fault*) {
    call();
    return true;
}
#endif

void RemoveTasks(const Plugin* p) {
    auto& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.tasks.erase(std::remove_if(s.tasks.begin(), s.tasks.end(), [p](const Task& t) { return t.plugin == p; }),
                  s.tasks.end());
}

// Calls into a plug-in.  After an exception it is not called again; the DLL
// stays loaded, since nobody knows what it left behind.
template <typename Call> bool Enter(Plugin& p, const wchar_t* what, Call call) {
    auto& s = State();
    Fault fault;
    ++s.calls;
    const bool ok = Guarded(call, &fault);
    --s.calls;
    if (ok)
        return true;
    p.running = false;
    p.faulted = true;
    p.commands.clear();
    p.status = Text(L"\u7570\u5E38\u304C\u8D77\u304D\u305F\u305F\u3081\u505C\u6B62", L"stopped after an error");
    RemoveTasks(&p);
    s.menuDirty = true;
    const auto offset = static_cast<const char*>(fault.address) - reinterpret_cast<const char*>(p.module);
    wchar_t line[160];
    swprintf_s(line, L"exception 0x%08lX in %ls at module+0x%llX: stopped", fault.code, what,
               static_cast<unsigned long long>(offset));
    WriteLog(p.key, line);
    s.notices.push_back(p.title +
                        Text(L"\n\n\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u4E2D\u3067\u7570\u5E38\u304C\u8D77\u304D\u305F\u305F\u3081\u3001\u505C\u6B62\u3057\u307E\u3057\u305F\u3002\n"
                             L"\u5FF5\u306E\u305F\u3081\u3001\u4F5C\u696D\u5185\u5BB9\u3092\u5225\u306E\u540D\u524D\u3067\u4FDD\u5B58\u3057\u3066\u304F\u3060\u3055\u3044\u3002\n\n\u8A73\u7D30: Data\\plugins.log",
                             L"\n\nAn error occurred inside this plug-in and it was stopped.\n"
                             L"To be safe, save your project under another name.\n\nDetails: Data\\plugins.log"));
    return false;
}

template <typename Call> void ForEachRunning(const wchar_t* what, Call call) {
    auto& s = State();
    for (std::size_t i = 0; i < s.plugins.size(); ++i) {
        Plugin& p = *s.plugins[i];
        if (p.running && !p.faulted)
            Enter(p, what, [&] { call(p); });
    }
}

// ---- host functions ------------------------------------------------------------

Plugin* Of(const MdsHost* host) { return host != nullptr ? static_cast<Plugin*>(host->context) : nullptr; }
bool MainThread() { return GetCurrentThreadId() == State().thread; }

void MDS_CALL HostLog(const MdsHost* host, const wchar_t* text) {
    if (const Plugin* p = Of(host); p != nullptr && text != nullptr)
        WriteLog(p->key, text);
}

int32_t MDS_CALL HostPost(const MdsHost* host, void(MDS_CALL* task)(void*), void* data) {
    Plugin* p = Of(host);
    if (p == nullptr || task == nullptr)
        return MDS_E_ARGUMENT;
    auto& s = State();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.tasks.push_back({p, task, data});
    return MDS_OK;
}

void* MDS_CALL HostWindow(const MdsHost*) { return State().setup.window; }
int32_t MDS_CALL HostEnglish(const MdsHost*) { return State().setup.english ? 1 : 0; }

int32_t MDS_CALL HostAddCommand(const MdsHost* host, int32_t command, const wchar_t* text) {
    Plugin* p = Of(host);
    if (p == nullptr || p->faulted)
        return MDS_E_ARGUMENT;
    if (!MainThread())
        return MDS_E_THREAD;
    if (text != nullptr && *text != L'\0') {
        for (auto& c : p->commands)
            if (!c.text.empty() && c.id == command) { // renamed
                c.text = text;
                State().menuDirty = true;
                return MDS_OK;
            }
    }
    if (p->commands.size() >= 200)
        return MDS_E_FULL;
    Command c;
    c.id = command;
    if (text != nullptr)
        c.text = text;
    p->commands.push_back(std::move(c));
    State().menuDirty = true;
    return MDS_OK;
}

int32_t MDS_CALL HostSetCommand(const MdsHost* host, int32_t command, int32_t checked, int32_t enabled) {
    Plugin* p = Of(host);
    if (p == nullptr)
        return MDS_E_ARGUMENT;
    if (!MainThread())
        return MDS_E_THREAD;
    for (auto& c : p->commands) {
        if (c.text.empty() || c.id != command)
            continue;
        c.checked = checked != 0;
        c.enabled = enabled != 0;
        if (HMENU menu = State().menu; menu != nullptr && c.menuId != 0) {
            CheckMenuItem(menu, c.menuId, MF_BYCOMMAND | (c.checked ? MF_CHECKED : MF_UNCHECKED));
            EnableMenuItem(menu, c.menuId, MF_BYCOMMAND | (c.enabled ? MF_ENABLED : MF_GRAYED));
        }
        return MDS_OK;
    }
    return MDS_E_NOT_FOUND;
}

// ---- looking at a DLL without running it -----------------------------------------

enum class DllKind { Plugin, Other, WrongArchitecture, NotADll };

// Reads the headers and export names from the file: a DLL made for something
// else (an MMD plug-in, a library) must not even get its DllMain called.
DllKind InspectDll(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return DllKind::NotADll;
    LARGE_INTEGER length{};
    GetFileSizeEx(file, &length);
    HANDLE mapping = length.QuadPart > 0 ? CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    const auto* data =
        mapping != nullptr ? static_cast<const unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) : nullptr;
    const std::uint64_t size = static_cast<std::uint64_t>(length.QuadPart);
    const auto read = [&](std::uint64_t at, auto* out) {
        if (at + sizeof(*out) > size)
            return false;
        std::memcpy(out, data + at, sizeof(*out));
        return true;
    };
    const auto inspect = [&]() -> DllKind {
        IMAGE_DOS_HEADER dos{};
        DWORD signature = 0;
        IMAGE_FILE_HEADER header{};
        if (!read(0, &dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
            !read(static_cast<std::uint64_t>(dos.e_lfanew), &signature) || signature != IMAGE_NT_SIGNATURE ||
            !read(static_cast<std::uint64_t>(dos.e_lfanew) + 4, &header) ||
            (header.Characteristics & IMAGE_FILE_DLL) == 0)
            return DllKind::NotADll;
        if (header.Machine != (sizeof(void*) == 8 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386))
            return DllKind::WrongArchitecture;
        const std::uint64_t optional = static_cast<std::uint64_t>(dos.e_lfanew) + 4 + sizeof(header);
        IMAGE_OPTIONAL_HEADER options{};
        if (header.SizeOfOptionalHeader < sizeof(options) || !read(optional, &options))
            return DllKind::NotADll;
        std::vector<IMAGE_SECTION_HEADER> sections(header.NumberOfSections);
        for (std::size_t i = 0; i < sections.size(); ++i)
            if (!read(optional + header.SizeOfOptionalHeader + i * sizeof(IMAGE_SECTION_HEADER), &sections[i]))
                return DllKind::NotADll;
        const auto offset = [&](DWORD rva) -> std::uint64_t {
            for (const auto& s : sections)
                if (rva >= s.VirtualAddress && rva - s.VirtualAddress < s.SizeOfRawData)
                    return std::uint64_t(s.PointerToRawData) + (rva - s.VirtualAddress);
            return ~std::uint64_t(0) / 2;
        };
        const auto& directory = options.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        IMAGE_EXPORT_DIRECTORY exports{};
        if (directory.VirtualAddress == 0 || !read(offset(directory.VirtualAddress), &exports))
            return DllKind::Other;
        static const char kNames[][20] = {"MdsPluginMain", "_MdsPluginMain"};
        const std::uint64_t names = offset(exports.AddressOfNames);
        for (DWORD i = 0; i < exports.NumberOfNames && i < 65536; ++i) {
            DWORD rva = 0;
            if (!read(names + std::uint64_t(i) * 4, &rva))
                break;
            const std::uint64_t at = offset(rva);
            for (const char* name : kNames) {
                const std::size_t bytes = std::strlen(name) + 1;
                if (at + bytes <= size && std::memcmp(data + at, name, bytes) == 0)
                    return DllKind::Plugin;
            }
        }
        return DllKind::Other;
    };
    const DllKind kind = data != nullptr ? inspect() : DllKind::NotADll;
    if (data != nullptr)
        UnmapViewOfFile(data);
    if (mapping != nullptr)
        CloseHandle(mapping);
    CloseHandle(file);
    return kind;
}

// ---- loading ---------------------------------------------------------------------

std::wstring SystemMessage(DWORD error) {
    wchar_t text[256] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, 256, nullptr);
    std::wstring result = text;
    while (!result.empty() && (result.back() == L'\n' || result.back() == L'\r' || result.back() == L' '))
        result.pop_back();
    return result + L" (" + std::to_wstring(error) + L")";
}

void Load(Plugin& p) {
    auto& s = State();
    if (p.running || p.faulted)
        return;
    const std::wstring path = PluginFolder() + p.key;
    const auto fail = [&](const std::wstring& reason) {
        p.status = reason;
        WriteLog(p.key, (L"not loaded: " + reason).c_str());
        s.menuDirty = true;
    };
    switch (InspectDll(path)) {
    case DllKind::Plugin:
        break;
    case DllKind::WrongArchitecture:
        return fail(sizeof(void*) == 8 ? Text(L"64bit \u7528\u306E DLL \u3067\u306F\u3042\u308A\u307E\u305B\u3093", L"not a 64-bit DLL")
                                       : Text(L"32bit \u7528\u306E DLL \u3067\u306F\u3042\u308A\u307E\u305B\u3093", L"not a 32-bit DLL"));
    case DllKind::Other:
        return fail(Text(L"MikuDanceStudio \u7528\u306E\u30D7\u30E9\u30B0\u30A4\u30F3\u3067\u306F\u3042\u308A\u307E\u305B\u3093", L"not a MikuDanceStudio plug-in"));
    case DllKind::NotADll:
        return fail(Text(L"DLL \u3068\u3057\u3066\u8AAD\u3081\u307E\u305B\u3093", L"not a readable DLL"));
    }

    WriteIni(L"Loading", L"File", p.key.c_str());
    p.module = LoadLibraryExW(path.c_str(), nullptr,
                              LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (p.module == nullptr) {
        const DWORD error = GetLastError();
        WriteIni(L"Loading", L"File", nullptr);
        return fail(error == ERROR_MOD_NOT_FOUND
                        ? Text(L"\u5FC5\u8981\u306A\u5225\u306E DLL \u304C\u898B\u3064\u304B\u308A\u307E\u305B\u3093", L"a DLL it needs is missing")
                        : SystemMessage(error));
    }
    auto entry = reinterpret_cast<MdsPluginMainFunction>(GetProcAddress(p.module, "MdsPluginMain"));
    if (entry == nullptr)
        entry = reinterpret_cast<MdsPluginMainFunction>(GetProcAddress(p.module, "_MdsPluginMain"));

    p.host = MdsHost{};
    if (s.setup.fillScene != nullptr)
        s.setup.fillScene(&p.host);
    p.host.size = sizeof(MdsHost);
    p.host.api = MDS_PLUGIN_API;
    p.host.context = &p;
    p.host.app_version = s.setup.version.c_str();
    p.host.folder = p.folder.c_str();
    p.host.renderer = s.setup.renderer;
    p.host.log = HostLog;
    p.host.post = HostPost;
    p.host.window = HostWindow;
    p.host.english = HostEnglish;
    p.host.add_command = HostAddCommand;
    p.host.set_command = HostSetCommand;
    std::memset(p.room, 0, sizeof(p.room));
    p.info.size = sizeof(MdsPlugin);
    p.status.clear();
    int accepted = 0;
    const bool returned = entry != nullptr && Enter(p, L"MdsPluginMain", [&] { accepted = entry(&p.host, &p.info); });
    WriteIni(L"Loading", L"File", nullptr);
    if (p.faulted)
        return;
    std::wstring reason;
    if (!returned || accepted == 0)
        reason = Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3\u304C\u8D77\u52D5\u3092\u4E2D\u6B62\u3057\u307E\u3057\u305F", L"the plug-in refused to run");
    else if (p.info.api == 0 || p.info.api > MDS_PLUGIN_API)
        reason = Text(L"\u3053\u306E\u30D0\u30FC\u30B8\u30E7\u30F3\u306E MikuDanceStudio \u306B\u306F\u5BFE\u5FDC\u3057\u3066\u3044\u307E\u305B\u3093",
                      L"made for a newer version of MikuDanceStudio");
    else if (p.info.name == nullptr || *p.info.name == L'\0')
        reason = Text(L"\u540D\u524D\u304C\u8A2D\u5B9A\u3055\u308C\u3066\u3044\u307E\u305B\u3093", L"it gives no name");
    if (!reason.empty()) {
        p.commands.clear();
        RemoveTasks(&p);
        FreeLibrary(p.module);
        p.module = nullptr;
        return fail(reason);
    }
    p.title = p.info.name;
    p.running = true;
    s.menuDirty = true;
    WriteLog(p.key, (L"loaded: " + p.title + L" " + (p.info.version != nullptr ? p.info.version : L"")).c_str());
}

void Unload(Plugin& p) {
    if (!p.running)
        return;
    if (p.info.device_lost != nullptr)
        Enter(p, L"device_lost", [&] { p.info.device_lost(p.info.user); });
    if (p.running && p.info.unload != nullptr)
        Enter(p, L"unload", [&] { p.info.unload(p.info.user); });
    State().menuDirty = true;
    if (p.faulted)
        return;
    p.running = false;
    p.commands.clear();
    RemoveTasks(&p);
    FreeLibrary(p.module);
    p.module = nullptr;
    WriteLog(p.key, L"unloaded");
}

void Find(const std::wstring& pattern, bool folders, std::vector<std::wstring>* names) {
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &found);
    if (find == INVALID_HANDLE_VALUE)
        return;
    do {
        if (((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == folders && found.cFileName[0] != L'.')
            names->push_back(found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
}

// Adds new DLLs, forgets deleted ones, loads what is enabled and not running.
void Scan() {
    auto& s = State();
    std::vector<std::wstring> files, folders, keys;
    Find(PluginFolder() + L"*.dll", false, &files);
    Find(PluginFolder() + L"*", true, &folders);
    std::sort(files.begin(), files.end());
    std::sort(folders.begin(), folders.end());
    keys = files;
    for (const auto& name : folders) {
        const std::wstring key = name + L"\\" + name + L".dll";
        if (GetFileAttributesW((PluginFolder() + key).c_str()) != INVALID_FILE_ATTRIBUTES)
            keys.push_back(key);
    }
    s.plugins.erase(std::remove_if(s.plugins.begin(), s.plugins.end(),
                                   [&](const std::unique_ptr<Plugin>& p) {
                                       return p->module == nullptr &&
                                              std::find(keys.begin(), keys.end(), p->key) == keys.end();
                                   }),
                    s.plugins.end());
    for (const auto& key : keys) {
        if (std::any_of(s.plugins.begin(), s.plugins.end(),
                        [&](const std::unique_ptr<Plugin>& p) { return p->key == key; }))
            continue;
        if (s.plugins.size() > kMenuToggleLast - kMenuToggleFirst)
            break;
        auto p = std::make_unique<Plugin>();
        p->key = p->title = key;
        const std::wstring path = PluginFolder() + key;
        p->folder = path.substr(0, path.find_last_of(L'\\') + 1);
        s.plugins.push_back(std::move(p));
    }
    for (std::size_t i = 0; i < s.plugins.size(); ++i) {
        Plugin& p = *s.plugins[i];
        if (Enabled(p))
            Load(p);
        else
            p.status = Text(L"\u7121\u52B9", L"disabled");
    }
    s.menuDirty = true;
}

// ---- menu ------------------------------------------------------------------------

std::wstring MenuText(const std::wstring& text) { // '&' is not an accelerator here
    std::wstring out;
    for (wchar_t c : text) {
        out += c;
        if (c == L'&')
            out += c;
    }
    return out;
}

void RebuildMenu() {
    auto& s = State();
    s.menuDirty = false;
    if (s.menu == nullptr)
        return;
    while (GetMenuItemCount(s.menu) > 0)
        DeleteMenu(s.menu, 0, MF_BYPOSITION); // submenus go with it
    unsigned next = kMenuCommandFirst;
    bool any = false;
    for (auto& entry : s.plugins) {
        Plugin& p = *entry;
        if (!p.running || p.commands.empty())
            continue;
        HMENU sub = CreatePopupMenu();
        for (auto& c : p.commands) {
            if (c.text.empty()) {
                AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
                continue;
            }
            c.menuId = next <= kPluginMenuLast ? next++ : 0;
            if (c.menuId != 0)
                AppendMenuW(sub, MF_STRING | (c.checked ? MF_CHECKED : 0) | (c.enabled ? 0 : MF_GRAYED), c.menuId,
                            c.text.c_str());
        }
        AppendMenuW(s.menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), MenuText(p.title).c_str());
        any = true;
    }
    if (any)
        AppendMenuW(s.menu, MF_SEPARATOR, 0, nullptr);
    if (s.disabled) {
        AppendMenuW(s.menu, MF_STRING | MF_GRAYED, kMenuEmpty,
                    Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3\u306A\u3057\u3067\u8D77\u52D5\u3057\u3066\u3044\u307E\u3059", L"Started without plug-ins"));
    } else {
        HMENU list = CreatePopupMenu();
        for (std::size_t i = 0; i < s.plugins.size(); ++i) {
            const Plugin& p = *s.plugins[i];
            std::wstring text = p.title;
            if (p.running && p.info.version != nullptr && *p.info.version != L'\0')
                text += std::wstring(L"  ") + p.info.version;
            if (!p.status.empty())
                text += L"  (" + p.status + L")";
            AppendMenuW(list, MF_STRING | (p.running ? MF_CHECKED : 0), kMenuToggleFirst + static_cast<unsigned>(i),
                        MenuText(text).c_str());
        }
        if (s.plugins.empty())
            AppendMenuW(list, MF_STRING | MF_GRAYED, kMenuEmpty, Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3\u304C\u3042\u308A\u307E\u305B\u3093", L"No plug-ins"));
        AppendMenuW(s.menu, MF_POPUP, reinterpret_cast<UINT_PTR>(list),
                    Text(L"\u6709\u52B9 / \u7121\u52B9\u306E\u5207\u308A\u66FF\u3048(&E)", L"Enable / disable(&E)"));
        AppendMenuW(s.menu, MF_STRING, kMenuRescan, Text(L"\u30D5\u30A9\u30EB\u30C0\u30FC\u3092\u518D\u691C\u7D22(&R)", L"Look for new plug-ins(&R)"));
    }
    AppendMenuW(s.menu, MF_STRING, kMenuFolder, Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u30D5\u30A9\u30EB\u30C0\u30FC\u3092\u958B\u304F(&O)", L"Open the plug-in folder(&O)"));
    AppendMenuW(s.menu, MF_STRING, kMenuLog, Text(L"\u30ED\u30B0\u3092\u958B\u304F(&L)", L"Open the log(&L)"));
}

const wchar_t* BarTitle() { return Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3(&P)", L"plug-in(&P)"); }

// After the last of the original menus: code elsewhere finds those by position.
void InstallMenu() {
    auto& s = State();
    s.bar = GetMenu(s.setup.window);
    if (s.bar == nullptr)
        return;
    s.menu = CreatePopupMenu();
    int at = GetMenuItemCount(s.bar);
    for (; at > 0; --at) { // MMEffect's item stays at the right edge
        MENUITEMINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = MIIM_FTYPE;
        if (!GetMenuItemInfoW(s.bar, static_cast<UINT>(at - 1), TRUE, &info) || (info.fType & MFT_RIGHTJUSTIFY) == 0)
            break;
    }
    InsertMenuW(s.bar, static_cast<UINT>(at), MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(s.menu),
                BarTitle());
    DrawMenuBar(s.setup.window);
}

void RetitleMenu() {
    auto& s = State();
    for (int i = 0, n = s.bar != nullptr ? GetMenuItemCount(s.bar) : 0; i < n; ++i)
        if (GetSubMenu(s.bar, i) == s.menu) {
            ModifyMenuW(s.bar, static_cast<UINT>(i), MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(s.menu),
                        BarTitle());
            DrawMenuBar(s.setup.window);
            break;
        }
}

void Message(const std::wstring& text, UINT icon) {
    if (State().setup.message != nullptr)
        return State().setup.message(text);
    MessageBoxW(State().setup.window, text.c_str(), L"MikuDanceStudio", MB_OK | icon);
}

void Toggle(Plugin& p) {
    if (p.faulted) {
        Message(p.title + Text(L"\n\n\u7570\u5E38\u304C\u8D77\u304D\u305F\u305F\u3081\u505C\u6B62\u3057\u3066\u3044\u307E\u3059\u3002\u3082\u3046\u4E00\u5EA6\u4F7F\u3046\u306B\u306F\u3001\u518D\u8D77\u52D5\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                               L"\n\nIt was stopped after an error. Restart the application to use it again."),
                MB_ICONINFORMATION);
        return;
    }
    if (p.running) {
        Unload(p);
        if (!p.faulted) {
            WriteIni(L"Disabled", p.key.c_str(), L"1");
            p.status = Text(L"\u7121\u52B9", L"disabled");
        }
        return;
    }
    WriteIni(L"Disabled", p.key.c_str(), nullptr);
    Load(p);
    if (!p.running && !p.faulted)
        Message(p.title + L"\n\n" + p.status, MB_ICONWARNING);
}

} // namespace

void ConsumePluginOptions(char* commandLine) {
    if (commandLine == nullptr)
        return;
    static const char kOption[] = "--no-plugins";
    char* at = commandLine + std::strspn(commandLine, " \t");
    const std::size_t length = sizeof(kOption) - 1;
    if (std::strncmp(at, kOption, length) != 0 || (at[length] != '\0' && at[length] != ' ' && at[length] != '\t'))
        return;
    State().disabled = true;
    at += length;
    at += std::strspn(at, " \t");
    std::memmove(commandLine, at, std::strlen(at) + 1);
}

void AllowPluginsForTest() { State().disabled = false; }

void StartPlugins(const PluginHostSetup& setup) {
    auto& s = State();
    if (s.started || setup.window == nullptr)
        return;
    s.started = true;
    s.setup = setup;
    s.thread = GetCurrentThreadId();
    char off[4] = {};
    if (GetEnvironmentVariableA("MIKUDANCESTUDIO_NO_PLUGINS", off, sizeof(off)) == 1 && off[0] == '1')
        s.disabled = true;
    InstallMenu();
    if (!s.disabled) {
        wchar_t last[MAX_PATH] = {};
        GetPrivateProfileStringW(L"Loading", L"File", L"", last, MAX_PATH, IniPath().c_str());
        if (last[0] != L'\0') { // the previous session ended while loading it
            WriteIni(L"Disabled", last, L"1");
            WriteIni(L"Loading", L"File", nullptr);
            WriteLog(last, L"disabled: the application ended while loading it");
            s.notices.push_back(std::wstring(last) +
                                Text(L"\n\n\u524D\u56DE\u3001\u3053\u306E\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u8AAD\u307F\u8FBC\u307F\u4E2D\u306B\u7D42\u4E86\u3057\u305F\u305F\u3081\u3001\u7121\u52B9\u306B\u3057\u307E\u3057\u305F\u3002\n"
                                     L"\u300C\u30D7\u30E9\u30B0\u30A4\u30F3 \u2192 \u6709\u52B9 / \u7121\u52B9\u306E\u5207\u308A\u66FF\u3048\u300D\u3067\u623B\u305B\u307E\u3059\u3002",
                                     L"\n\nThe application ended while loading this plug-in last time, so it has been "
                                     L"disabled.\nUse \"plug-in > Enable / disable\" to turn it on again."));
        }
        Scan();
    }
    RebuildMenu();
}

void StopPlugins() {
    auto& s = State();
    if (!s.started)
        return;
    for (std::size_t i = s.plugins.size(); i-- > 0;)
        Unload(*s.plugins[i]);
    for (auto& p : s.plugins)
        if (p->module != nullptr)
            p.release(); // crashed: leave everything it may still use
    s.plugins.clear();
    s.menu = s.bar = nullptr; // destroyed with the window
    s.started = false;
}

int LoadedPluginCount() {
    int count = 0;
    for (const auto& p : State().plugins)
        count += p->running ? 1 : 0;
    return count;
}

bool HandlePluginCommand(unsigned id) {
    auto& s = State();
    if (!s.started || id < kPluginMenuFirst || id > kPluginMenuLast)
        return false;
    // A dialog of a plug-in keeps its callback on the stack while menus still
    // work: the list of plug-ins must not change underneath it.
    if (s.calls != 0 && (id == kMenuRescan || (id >= kMenuToggleFirst && id <= kMenuToggleLast))) {
        Message(Text(L"\u30D7\u30E9\u30B0\u30A4\u30F3\u306E\u753B\u9762\u3092\u9589\u3058\u3066\u304B\u3089\u3001\u3082\u3046\u4E00\u5EA6\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002",
                     L"Close the plug-in's window first, then try again."),
                MB_ICONINFORMATION);
        return true;
    }
    if (id == kMenuFolder) {
        CreateDirectoryW(PluginFolder().c_str(), nullptr);
        ShellExecuteW(s.setup.window, L"open", PluginFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (id == kMenuLog) {
        if (GetFileAttributesW(LogPath().c_str()) == INVALID_FILE_ATTRIBUTES)
            Message(Text(L"\u30ED\u30B0\u306F\u307E\u3060\u3042\u308A\u307E\u305B\u3093\u3002", L"There is no log yet."), MB_ICONINFORMATION);
        else
            ShellExecuteW(s.setup.window, L"open", L"notepad.exe", (L"\"" + LogPath() + L"\"").c_str(), nullptr,
                          SW_SHOWNORMAL);
    } else if (id == kMenuRescan) {
        Scan();
    } else if (id >= kMenuToggleFirst && id <= kMenuToggleLast) {
        if (id - kMenuToggleFirst < s.plugins.size())
            Toggle(*s.plugins[id - kMenuToggleFirst]);
    } else if (id >= kMenuCommandFirst) {
        for (std::size_t i = 0; i < s.plugins.size(); ++i) {
            Plugin& p = *s.plugins[i];
            for (const auto& c : p.commands) {
                if (c.menuId != id || c.text.empty())
                    continue;
                const int32_t command = c.id; // the callback may change the list
                if (p.running && p.info.command != nullptr)
                    Enter(p, L"command", [&] { p.info.command(p.info.user, command); });
                return true;
            }
        }
    }
    return true;
}

void PluginsIdle(float seconds, bool english) {
    auto& s = State();
    if (!s.started)
        return;
    if (english != s.setup.english) {
        s.setup.english = english;
        s.menuDirty = true;
        RetitleMenu();
        PluginsEvent(MDS_EVENT_LANGUAGE_CHANGED, english ? 1 : 0);
    }
    std::vector<Task> tasks;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        tasks.swap(s.tasks);
    }
    for (const Task& task : tasks)
        if (task.plugin->running)
            Enter(*task.plugin, L"a posted task", [&] { task.run(task.data); });
    ForEachRunning(L"idle", [&](Plugin& p) {
        if (p.info.idle != nullptr)
            p.info.idle(p.info.user, seconds);
    });
    if (s.menuDirty)
        RebuildMenu();
    while (!s.notices.empty()) {
        const std::wstring text = s.notices.front();
        s.notices.erase(s.notices.begin());
        Message(text, MB_ICONWARNING);
    }
}

void PluginsEvent(int event, int value) {
    ForEachRunning(L"event", [&](Plugin& p) {
        if (p.info.event != nullptr)
            p.info.event(p.info.user, event, value);
    });
}

void PluginsRender(IDirect3DDevice9* device, bool recording) {
    auto& s = State();
    if (device == nullptr || std::none_of(s.plugins.begin(), s.plugins.end(), [](const std::unique_ptr<Plugin>& p) {
            return p->running && p->info.render != nullptr;
        }))
        return;
    D3DVIEWPORT9 view{}; // the picture: the scene has just been drawn into it
    if (FAILED(device->GetViewport(&view)))
        return;
    IDirect3DStateBlock9* saved = nullptr;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &saved)) || saved == nullptr)
        return;
    MdsRender info{};
    info.size = sizeof(info);
    info.device = device;
    info.left = static_cast<int32_t>(view.X);
    info.top = static_cast<int32_t>(view.Y);
    info.right = static_cast<int32_t>(view.X + view.Width);
    info.bottom = static_cast<int32_t>(view.Y + view.Height);
    info.recording = recording ? 1 : 0;
    ForEachRunning(L"render", [&](Plugin& p) {
        if (p.info.render == nullptr)
            return;
        p.info.render(p.info.user, &info);
    });
    saved->Apply();
    saved->Release();
}

void PluginsDeviceLost() {
    ForEachRunning(L"device_lost", [](Plugin& p) {
        if (p.info.device_lost != nullptr)
            p.info.device_lost(p.info.user);
    });
}

void PluginsDeviceReset(IDirect3DDevice9* device) {
    ForEachRunning(L"device_reset", [&](Plugin& p) {
        if (p.info.device_reset != nullptr)
            p.info.device_reset(p.info.user, device);
    });
}

} // namespace mikudancestudio

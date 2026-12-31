// Automatic project backup and recovery; see auto_save.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "mikudancestudio/auto_save.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/scenes.hpp"

namespace mikudancestudio {
namespace {

constexpr int kGenerations = 3;
constexpr int kMinutes[] = {0, 1, 3, 5, 10, 15}; // menu order

struct AutoSaveState {
    int minutes = -1;          // -1 = not read yet
    std::wstring folder, key;  // files of this session start with key
    HANDLE lock = INVALID_HANDLE_VALUE;
    ULONGLONG dirtySince = 0;  // first pass with unsaved changes since the last copy
    int next = 0;
    bool haveCopies = false;
    std::vector<std::wstring> recovered; // files of a restored session, removed at the end
    HMENU menu = nullptr;
};

AutoSaveState& State() {
    static AutoSaveState state;
    return state;
}

std::string IniPath() {
    char path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string text(path, length < MAX_PATH ? length : 0);
    return text.substr(0, text.find_last_of('\\') + 1) + "Data\\Renderer.ini";
}

int Minutes() {
    auto& s = State();
    if (s.minutes < 0) {
        s.minutes = static_cast<int>(GetPrivateProfileIntA("AutoSave", "Minutes", 5, IniPath().c_str()));
        if (s.minutes < 0 || s.minutes > 600)
            s.minutes = 5;
    }
    return s.minutes;
}

const std::wstring& Folder() {
    auto& s = State();
    if (s.folder.empty()) {
        wchar_t base[MAX_PATH] = {};
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        if (length == 0 || length > 150)
            return s.folder;
        std::wstring folder = std::wstring(base) + L"\\MikuDanceStudio";
        CreateDirectoryW(folder.c_str(), nullptr);
        folder += L"\\AutoSave";
        CreateDirectoryW(folder.c_str(), nullptr);
        s.folder = folder + L"\\";
    }
    return s.folder;
}

// The lock file exists exactly as long as the process: Windows deletes it when
// the handle goes away, also after a crash.
bool BeginSession() {
    auto& s = State();
    if (s.lock != INVALID_HANDLE_VALUE)
        return true;
    if (Folder().empty())
        return false;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t key[64];
    swprintf_s(key, L"%04u%02u%02u_%02u%02u%02u_%lu", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
               GetCurrentProcessId());
    s.key = key;
    s.lock = CreateFileW((s.folder + s.key + L".lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    return s.lock != INVALID_HANDLE_VALUE;
}

std::vector<std::wstring> FilesOf(const std::wstring& pattern) {
    std::vector<std::wstring> names;
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileW((Folder() + pattern).c_str(), &found);
    if (find == INVALID_HANDLE_VALUE)
        return names;
    do {
        names.push_back(found.cFileName);
    } while (FindNextFileW(find, &found));
    FindClose(find);
    return names;
}

void DeleteSession(const std::wstring& key) {
    for (const wchar_t* pattern : {L"_*.pmm", L"_*.emm", L"_*.scenes", L"_*.tmp", L".ini"})
        for (const auto& name : FilesOf(key + pattern))
            DeleteFileW((Folder() + name).c_str());
}

void CheckMenu() {
    auto& s = State();
    if (s.menu == nullptr)
        return;
    for (unsigned i = 0; i <= kAutoSaveMenuLast - kAutoSaveMenuFirst; ++i)
        CheckMenuItem(s.menu, kAutoSaveMenuFirst + i,
                      MF_BYCOMMAND | (kMinutes[i] == Minutes() ? MF_CHECKED : MF_UNCHECKED));
}

void Save(MMDApp* app) {
    auto& s = State();
    if (!BeginSession())
        return;
    const std::wstring stem = s.folder + s.key + L"_" + std::to_wstring(s.next);
    const std::wstring temporary = stem + L".tmp", file = stem + L".pmm";
    // Complete in a temporary file first: a crash while writing keeps the older copies.
    const scenes::SaveScope scope(app);
    if (!WriteSceneCopy(app, temporary.c_str()) ||
        !MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) ||
        !scope.WriteBeside(file.c_str())) {
        DeleteFileW(temporary.c_str());
        return;
    }
    const std::wstring ini = s.folder + s.key + L".ini";
    // A UTF-16 file keeps names outside the system code page.
    if (FILE* f = _wfopen(ini.c_str(), L"wb")) {
        const std::wstring text = L"\uFEFF[AutoSave]\r\nFile=" + s.key + L"_" + std::to_wstring(s.next) +
                                  L".pmm\r\nProject=" + app->EnvFileName() + L"\r\n";
        std::fwrite(text.data(), sizeof(wchar_t), text.size(), f);
        std::fclose(f);
    }
    s.haveCopies = true;
    s.next = (s.next + 1) % kGenerations;
    mme::NotifyPmmCopied(file.c_str()); // the effect assignments (.emm) go beside it
}

std::wstring ReadIni(const std::wstring& ini, const wchar_t* key) {
    wchar_t value[1024] = {};
    GetPrivateProfileStringW(L"AutoSave", key, L"", value, 1024, ini.c_str());
    return value;
}

} // namespace

void InstallAutoSaveMenu(HWND hwnd, bool english) {
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    auto& s = State();
    if (file == nullptr || s.menu != nullptr)
        return;
    s.menu = CreatePopupMenu();
    AppendMenuW(s.menu, MF_STRING, kAutoSaveMenuFirst, english ? L"Off" : L"\u3057\u306A\u3044");
    for (unsigned i = 1; i <= kAutoSaveMenuLast - kAutoSaveMenuFirst; ++i) {
        wchar_t text[32];
        swprintf_s(text, english ? L"Every %d min" : L"%d \u5206\u3054\u3068", kMinutes[i]);
        AppendMenuW(s.menu, MF_STRING, kAutoSaveMenuFirst + i, text);
    }
    const int count = GetMenuItemCount(file);
    InsertMenuW(file, count >= 2 ? static_cast<UINT>(count - 2) : 0, MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(s.menu), english ? L"Auto save(&U)" : L"\u81EA\u52D5\u4FDD\u5B58(&U)");
    CheckMenu();
    DrawMenuBar(hwnd);
}

bool HandleAutoSaveCommand(HWND hwnd, unsigned id) {
    (void)hwnd;
    if (id < kAutoSaveMenuFirst || id > kAutoSaveMenuLast)
        return false;
    auto& s = State();
    s.minutes = kMinutes[id - kAutoSaveMenuFirst];
    s.dirtySince = 0;
    const std::string ini = IniPath();
    CreateDirectoryA(ini.substr(0, ini.find_last_of('\\')).c_str(), nullptr);
    WritePrivateProfileStringA("AutoSave", "Minutes", std::to_string(s.minutes).c_str(), ini.c_str());
    CheckMenu();
    return true;
}

void AutoSaveTick(MMDApp* app) {
    auto& s = State();
    if (app == nullptr || Minutes() == 0)
        return;
    if (app->SceneModified() == 0) {
        s.dirtySince = 0;
        if (s.haveCopies) { // saved (or replaced by another project) by the user
            DeleteSession(s.key);
            s.haveCopies = false;
        }
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (s.dirtySince == 0)
        s.dirtySince = now;
    if (now - s.dirtySince < static_cast<ULONGLONG>(Minutes()) * 60000)
        return;
    // Not while playing, recording or dragging: it runs as soon as that ends.
    if (app->PlaybackActive() != 0 || app->RecordingWindow() != nullptr || GetCapture() != nullptr)
        return;
    s.dirtySince = now;
    Save(app);
}

void EndAutoSave() {
    auto& s = State();
    if (s.lock != INVALID_HANDLE_VALUE) {
        DeleteSession(s.key);
        CloseHandle(s.lock);
        s.lock = INVALID_HANDLE_VALUE;
    }
    for (const auto& key : s.recovered)
        DeleteSession(key);
    s.recovered.clear();
}

void OfferAutoSaveRecovery(MMDApp* app) {
    if (app == nullptr || Folder().empty())
        return;
    // The newest session without a lock file (its process is gone) that has a copy.
    std::wstring key, copy;
    for (const auto& name : FilesOf(L"*.ini")) {
        const std::wstring candidate = name.substr(0, name.size() - 4);
        if (GetFileAttributesW((Folder() + candidate + L".lock").c_str()) != INVALID_FILE_ATTRIBUTES)
            continue;
        const std::wstring file = Folder() + ReadIni(Folder() + name, L"File");
        const DWORD attributes = GetFileAttributesW(file.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            DeleteSession(candidate);
            continue;
        }
        if (candidate > key) { // keys start with the date
            key = candidate;
            copy = file;
        }
    }
    if (key.empty())
        return;
    const std::wstring project = ReadIni(Folder() + key + L".ini", L"Project");
    WIN32_FILE_ATTRIBUTE_DATA info{};
    FILETIME local{};
    SYSTEMTIME t{};
    GetFileAttributesExW(copy.c_str(), GetFileExInfoStandard, &info);
    FileTimeToLocalFileTime(&info.ftLastWriteTime, &local);
    FileTimeToSystemTime(&local, &t);
    wchar_t when[32];
    swprintf_s(when, L"%04u/%02u/%02u %02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    const bool english = app->EnglishUI() != 0;
    std::wstring text = english ? L"MikuDanceStudio did not end normally last time. Restore the automatic copy?\n\nSaved: "
                                : L"\u524D\u56DE\u306F\u6B63\u5E38\u306B\u7D42\u4E86\u3057\u307E\u305B\u3093\u3067\u3057\u305F\u3002\u81EA\u52D5\u4FDD\u5B58\u3057\u305F\u5185\u5BB9\u3092\u5FA9\u5143\u3057\u307E\u3059\u304B\uFF1F\n\n\u4FDD\u5B58\u65E5\u6642: ";
    text += when;
    text += english ? L"\nProject: " : L"\n\u30D7\u30ED\u30B8\u30A7\u30AF\u30C8: ";
    text += !project.empty() ? project : english ? L"(not saved yet)" : L"\uFF08\u672A\u4FDD\u5B58\uFF09";
    text += english ? L"\n\nYes: restore\nNo: discard the copy\nCancel: ask again next time"
                    : L"\n\n\u306F\u3044: \u5FA9\u5143\u3059\u308B\n\u3044\u3044\u3048: \u7834\u68C4\u3059\u308B\n\u30AD\u30E3\u30F3\u30BB\u30EB: \u6B21\u56DE\u306E\u8D77\u52D5\u6642\u306B\u3082\u3046\u4E00\u5EA6\u78BA\u8A8D\u3059\u308B";
    const HWND main = static_cast<HWND>(app->Hwnd());
    const int answer = MessageBoxW(main, text.c_str(), L"MikuDanceStudio", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer == IDNO)
        DeleteSession(key);
    if (answer != IDYES || copy.size() > 255)
        return;
    wcscpy_s(app->EnvFileName(), 0x100, copy.c_str());
    LoadSceneFile(*app);
    // Continue as the original project, with unsaved changes: "save" writes there.
    wcscpy_s(app->EnvFileName(), 0x100, project.size() <= 255 ? project.c_str() : L"");
    SetSceneTitle(app);
    app->SceneModified() = 1;
    State().recovered.push_back(key); // kept until this session ends normally
}

} // namespace mikudancestudio

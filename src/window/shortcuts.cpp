// See shortcuts.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <array>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/shortcuts.hpp"
#include "mikudancestudio/simple_form.hpp"

namespace mikudancestudio {
namespace {

// The keys MMD does not use itself.  It asks for its letters without looking at Shift,
// and takes most function keys for letters (F1 is P, F9 is X, ...).
struct Key {
    WORD code;
    const wchar_t* name;
};
constexpr Key kKeys[] = {
    {VK_OEM_COMMA, L","}, {VK_OEM_PERIOD, L"."}, {VK_OEM_2, L"/"}, {VK_OEM_4, L"["},
    {VK_OEM_6, L"]"},     {'M', L"M"},           {'N', L"N"},      {'O', L"O"},
    {'Q', L"Q"},          {'T', L"T"},           {'W', L"W"},      {'Y', L"Y"},
    {VK_F2, L"F2"},       {VK_F5, L"F5"},        {VK_F8, L"F8"},   {VK_F12, L"F12"}};
constexpr int kKeyCount = static_cast<int>(std::size(kKeys));
constexpr int kFunctionKeys = 4; // the last ones also work alone

// 0: none, then every key with Ctrl+Shift, with Ctrl+Alt, and the function keys alone.
constexpr int kChoices = 1 + 2 * kKeyCount + kFunctionKeys;

std::wstring NameOf(int choice) {
    if (choice <= 0 || choice >= kChoices)
        return {};
    --choice;
    if (choice < kKeyCount)
        return std::wstring(L"Ctrl+Shift+") + kKeys[choice].name;
    choice -= kKeyCount;
    if (choice < kKeyCount)
        return std::wstring(L"Ctrl+Alt+") + kKeys[choice].name;
    return kKeys[kKeyCount - kFunctionKeys + choice - kKeyCount].name;
}

struct Entry {
    const wchar_t *key, *preset, *japanese, *english;
};
constexpr std::size_t kCount = static_cast<std::size_t>(Shortcut::Count);
constexpr Entry kEntries[kCount] = {
    {L"Slower", L"Ctrl+Shift+,", L"\u518D\u751F\u3092\u9045\u304F", L"Slower"},
    {L"Faster", L"Ctrl+Shift+.", L"\u518D\u751F\u3092\u901F\u304F", L"Faster"},
    {L"NormalSpeed", L"Ctrl+Shift+/", L"\u7B49\u901F\u306B\u623B\u3059", L"Normal speed"},
    {L"PreviousScene", L"", L"\u524D\u306E\u30B7\u30FC\u30F3", L"Previous scene"},
    {L"NextScene", L"", L"\u6B21\u306E\u30B7\u30FC\u30F3", L"Next scene"},
    {L"NewScene", L"", L"\u65B0\u3057\u3044\u30B7\u30FC\u30F3", L"New scene"},
    {L"CopyScene", L"", L"\u30B7\u30FC\u30F3\u3092\u8907\u88FD", L"Copy the scene"},
    {L"Rename", L"", L"\u30E2\u30C7\u30EB\u540D\u3092\u5909\u66F4", L"Rename the model"},
    {L"Duplicate", L"", L"\u30E2\u30C7\u30EB\u3092\u8907\u88FD", L"Duplicate the model"},
    {L"CorrectKeys", L"", L"\u9078\u629E\u30AD\u30FC\u3092\u88DC\u6B63",
     L"Correct the selected keys"},
    {L"SurfacePaste", L"", L"\u30DC\u30FC\u30F3\u3092\u8868\u9762\u306B\u8CBC\u308A\u4ED8\u3051",
     L"Paste a bone onto a surface"},
    {L"ExportScenes", L"", L"\u5168\u30B7\u30FC\u30F3\u3092\u9806\u306B\u51FA\u529B",
     L"Write all scenes"},
};

std::wstring IniPath() {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    const std::wstring text(path, length < MAX_PATH ? length : 0);
    return text.substr(0, text.find_last_of(L'\\') + 1) + L"Data\\Renderer.ini";
}

struct Settings {
    std::array<int, kCount> choice{};
    bool numbers = true;
};

Settings Read() {
    Settings settings;
    const std::wstring ini = IniPath();
    for (std::size_t i = 0; i < kCount; ++i) {
        wchar_t text[64] = {};
        GetPrivateProfileStringW(L"Shortcuts", kEntries[i].key, kEntries[i].preset, text, 64,
                                 ini.c_str());
        for (int c = 1; c < kChoices; ++c)
            if (_wcsicmp(NameOf(c).c_str(), text) == 0)
                settings.choice[i] = c;
    }
    settings.numbers = GetPrivateProfileIntW(L"Shortcuts", L"SceneNumbers", 1, ini.c_str()) != 0;
    return settings;
}

Settings& Current() {
    static Settings settings = Read();
    return settings;
}

bool Write(const Settings& settings) {
    const std::wstring ini = IniPath();
    CreateDirectoryW(ini.substr(0, ini.find_last_of(L'\\')).c_str(), nullptr);
    bool good = true;
    for (std::size_t i = 0; i < kCount; ++i) {
        const std::wstring name = NameOf(settings.choice[i]);
        good = WritePrivateProfileStringW(L"Shortcuts", kEntries[i].key,
                                          name.empty() ? L"none" : name.c_str(),
                                          ini.c_str()) != FALSE &&
               good;
    }
    return WritePrivateProfileStringW(L"Shortcuts", L"SceneNumbers", settings.numbers ? L"1" : L"0",
                                      ini.c_str()) != FALSE &&
           good;
}

} // namespace

Shortcut ShortcutFor(const MSG& message) {
    if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN)
        return Shortcut::Count;
    int key = 0;
    while (key < kKeyCount && kKeys[key].code != message.wParam)
        ++key;
    if (key == kKeyCount)
        return Shortcut::Count;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0,
               alt = GetKeyState(VK_MENU) < 0;
    int choice = 0;
    if (ctrl && shift && !alt)
        choice = 1 + key;
    else if (ctrl && alt && !shift)
        choice = 1 + kKeyCount + key;
    else if (!ctrl && !shift && !alt && key >= kKeyCount - kFunctionKeys)
        choice = 1 + 2 * kKeyCount + key - (kKeyCount - kFunctionKeys);
    if (choice != 0)
        for (std::size_t i = 0; i < kCount; ++i)
            if (Current().choice[i] == choice)
                return static_cast<Shortcut>(i);
    return Shortcut::Count;
}

std::wstring ShortcutText(Shortcut shortcut) {
    return NameOf(Current().choice[static_cast<std::size_t>(shortcut)]);
}

bool SceneNumberKeys() { return Current().numbers; }

void AskShortcuts(MMDApp* app) {
    const bool english = app->EnglishUI() != 0;
    const HWND main = static_cast<HWND>(app->Hwnd());
    Settings settings = Current();
    std::vector<FormField> fields(kCount + 1);
    std::vector<std::wstring> names = {english ? L"None" : L"\u306A\u3057"};
    for (int c = 1; c < kChoices; ++c)
        names.push_back(NameOf(c));
    for (std::size_t i = 0; i < kCount; ++i) {
        fields[i].kind = FormField::Kind::List;
        fields[i].label = english ? kEntries[i].english : kEntries[i].japanese;
        fields[i].items = names;
        fields[i].choice = settings.choice[i];
    }
    fields[kCount].kind = FormField::Kind::Check;
    fields[kCount].label =
        english
            ? L"Ctrl+Shift+1 to 9 show a scene"
            : L"Ctrl+Shift+1\uFF5E9 \u3067\u30B7\u30FC\u30F3\u3092\u5207\u308A\u66FF\u3048\u308B";
    fields[kCount].choice = settings.numbers;
    while (AskForm(main,
                   english ? L"Shortcut keys"
                           : L"\u30B7\u30E7\u30FC\u30C8\u30AB\u30C3\u30C8\u30AD\u30FC",
                   &fields, english)) {
        const wchar_t* twice = nullptr;
        for (std::size_t i = 0; i < kCount; ++i) {
            settings.choice[i] = fields[i].choice > 0 ? fields[i].choice : 0;
            for (std::size_t k = 0; k < i; ++k)
                if (settings.choice[i] != 0 && settings.choice[i] == settings.choice[k])
                    twice = names[static_cast<std::size_t>(settings.choice[i])].c_str();
        }
        if (twice != nullptr) {
            MessageBoxW(main,
                        ((english ? L"This key is used twice: "
                                  : L"\u540C\u3058\u30AD\u30FC\u304C 2 "
                                    L"\u304B\u6240\u306B\u3042\u308A\u307E\u3059\uFF1A") +
                         std::wstring(twice))
                            .c_str(),
                        L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
            continue;
        }
        settings.numbers = fields[kCount].choice != 0;
        Current() = settings;
        if (!Write(settings))
            MessageBoxW(
                main,
                english
                    ? L"Data\\Renderer.ini could not be written."
                    : L"Data\\Renderer.ini "
                      L"\u306B\u66F8\u304D\u8FBC\u3081\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
                L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
        return;
    }
}

} // namespace mikudancestudio

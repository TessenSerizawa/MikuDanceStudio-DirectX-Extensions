// Loading and managing plug-ins (src/plugin/plugin_host.cpp) with real DLLs.
//   plugin_host_test good.dll foreign.dll refusing.dll newer.dll crashing.dll
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "mikudancestudio/plugin_host.hpp"

using namespace mikudancestudio;
namespace fs = std::filesystem;

namespace {

int failures;
std::vector<std::wstring> messages;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
void Message(const std::wstring& text) { messages.push_back(text); }

std::wstring Trace() {
    wchar_t text[600] = {};
    GetEnvironmentVariableW(L"MDS_FIXTURE_TRACE", text, 600);
    return text;
}

HMENU PluginMenu(HWND window) {
    HMENU bar = GetMenu(window);
    return GetSubMenu(bar, 1); // after "file", before the right-aligned item
}

std::wstring Label(HMENU menu, unsigned item, UINT by = MF_BYPOSITION) {
    wchar_t text[300] = {};
    GetMenuStringW(menu, item, text, 300, by);
    return text;
}

// The "enable / disable" list; its items carry the reason in parentheses.
HMENU List(HMENU menu) {
    for (int i = 0; i < GetMenuItemCount(menu); ++i)
        if (HMENU sub = GetSubMenu(menu, i); sub != nullptr && Label(menu, i).find(L"Enable") == 0)
            return sub;
    return nullptr;
}
unsigned Find(HMENU menu, const wchar_t* text) {
    for (int i = 0; menu != nullptr && i < GetMenuItemCount(menu); ++i)
        if (Label(menu, i).find(text) != std::wstring::npos)
            return GetMenuItemID(menu, i);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 6)
        return 2;
    const fs::path root = fs::temp_directory_path() / (L"mds-plugins-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root / L"plugins" / L"nested");
    fs::create_directories(root / L"plugins" / L"unrelated");
    fs::create_directories(root / L"Data");
    fs::copy_file(argv[1], root / L"plugins" / L"nested" / L"nested.dll");
    fs::copy_file(argv[1], root / L"plugins" / L"unrelated" / L"library.dll"); // not name\name.dll
    fs::copy_file(argv[2], root / L"plugins" / L"foreign.dll");
    fs::copy_file(argv[3], root / L"plugins" / L"refusing.dll");
    fs::copy_file(argv[4], root / L"plugins" / L"newer.dll");
    std::ofstream(root / L"plugins" / L"text.dll") << "this is not a DLL";

    HMENU bar = CreateMenu();
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(CreatePopupMenu()), L"file");
    AppendMenuW(bar, MF_STRING | MF_RIGHTJUSTIFY, 1, L"MMEffect");
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 300, 200, nullptr, bar,
                                  GetModuleHandleW(nullptr), nullptr);
    Check(window != nullptr && GetMenu(window) == bar, "test window");

    PluginHostSetup setup;
    setup.window = window;
    setup.directory = root.wstring() + L"\\";
    setup.english = true;
    setup.version = L"test";
    setup.message = Message;

    char options[] = "  --no-plugins --renderer=dx11 a.pmm";
    ConsumePluginOptions(options);
    Check(std::string(options) == "--renderer=dx11 a.pmm", "--no-plugins is removed from the command line");
    StartPlugins(setup);
    Check(LoadedPluginCount() == 0 && Label(bar, 1) == L"plug-in(&P)" && Label(bar, 2) == L"MMEffect",
          "--no-plugins loads nothing; the menu goes before the right-aligned item");
    StopPlugins();
    DeleteMenu(bar, 1, MF_BYPOSITION);
    char other[] = "--no-pluginsx";
    ConsumePluginOptions(other);
    Check(std::string(other) == "--no-pluginsx", "similar options are left alone");
    AllowPluginsForTest();

    StartPlugins(setup);
    HMENU menu = PluginMenu(window);
    HMENU list = List(menu);
    Check(LoadedPluginCount() == 1, "only the good plug-in runs");
    char ran[8] = {};
    Check(GetEnvironmentVariableA("MDS_FIXTURE_FOREIGN", ran, sizeof(ran)) == 0, "a foreign DLL's code never runs");
    Check(Label(menu, 0) == L"good && plain" && GetMenuItemCount(GetSubMenu(menu, 0)) == 3,
          "its commands are in the menu");
    Check(list != nullptr && GetMenuItemCount(list) == 5, "five DLLs are listed");
    Check(Find(list, L"foreign.dll  (not a MikuDanceStudio plug-in)") != 0, "reason: foreign");
    Check(Find(list, L"refusing.dll  (the plug-in refused to run)") != 0, "reason: refused");
    Check(Find(list, L"newer.dll  (made for a newer version of MikuDanceStudio)") != 0, "reason: newer");
    Check(Find(list, L"text.dll  (not a readable DLL)") != 0, "reason: not a DLL");
    Check(messages.empty(), "no message boxes at start-up");

    const unsigned run = GetMenuItemID(GetSubMenu(menu, 0), 0);
    Check(HandlePluginCommand(run) && Trace() == L"command;thread;", "command, and host calls from a thread");
    Check((GetMenuState(menu, run, MF_BYCOMMAND) & MF_CHECKED) != 0, "a command can check itself");
    PluginsIdle(0.25f, true);
    Check(Trace() == L"command;thread;post;idle;", "posted tasks run before idle");
    PluginsIdle(0, false);
    Check(Trace() == L"command;thread;post;idle;japanese;" && Label(bar, 1) != L"plug-in(&P)", "language change");
    PluginsIdle(0, true);
    Check(!HandlePluginCommand(353), "other commands are not taken");

    // Disabling unloads (the file can be replaced) and is remembered.
    list = List(menu);
    HandlePluginCommand(Find(list, L"good && plain"));
    PluginsIdle(0, true);
    Check(LoadedPluginCount() == 0 && Trace().find(L"english;lost;unload;") != std::wstring::npos,
          "disabling releases device resources, then unloads");
    Check(fs::remove(root / L"plugins" / L"nested" / L"nested.dll"), "the DLL is no longer in use");
    fs::copy_file(argv[1], root / L"plugins" / L"nested" / L"nested.dll");
    StopPlugins();
    DeleteMenu(bar, 1, MF_BYPOSITION);
    StartPlugins(setup);
    menu = PluginMenu(window);
    Check(LoadedPluginCount() == 0 && Find(List(menu), L"(disabled)") != 0, "still disabled after a restart");
    HandlePluginCommand(Find(List(menu), L"(disabled)"));
    PluginsIdle(0, true);
    Check(LoadedPluginCount() == 1, "enabled again");

    // A DLL added while running, and one whose loading ended the application.
    fs::copy_file(argv[5], root / L"plugins" / L"crashing.dll");
    HandlePluginCommand(Find(menu, L"Look for new"));
    PluginsIdle(0, true);
    Check(LoadedPluginCount() == 2, "a new DLL is found");
#if defined(_MSC_VER)
    HMENU commands = nullptr;
    for (int i = 0; i < GetMenuItemCount(menu); ++i)
        if (Label(menu, i) == L"crash")
            commands = GetSubMenu(menu, i);
    messages.clear();
    HandlePluginCommand(GetMenuItemID(commands, 0));
    PluginsIdle(0.25f, true);
    Check(LoadedPluginCount() == 1 && messages.size() == 1, "a crashing plug-in is stopped, the others go on");
    Check(Find(List(menu), L"(stopped after an error)") != 0, "and says so");
#endif
    StopPlugins();
    DeleteMenu(bar, 1, MF_BYPOSITION);
    Check(Trace().size() >= 7 && Trace().substr(Trace().size() - 7) == L"unload;", "unloaded at the end");

    WritePrivateProfileStringW(L"Loading", L"File", L"crashing.dll", (root / L"Data" / L"Plugins.ini").c_str());
    messages.clear();
    StartPlugins(setup);
    PluginsIdle(0, true);
    Check(LoadedPluginCount() == 1 && messages.size() == 1 && messages[0].find(L"crashing.dll") == 0,
          "a DLL that ended the application while loading is left out");
    StopPlugins();

    std::ifstream log(root / L"Data" / L"plugins.log", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
    Check(text.find("[nested\\nested.dll] hello from the fixture") != std::string::npos, "log");
    log.close();
    DestroyWindow(window);
    std::error_code ignored; // a crashed plug-in stays loaded
    fs::remove_all(root, ignored);
    std::printf(failures == 0 ? "PASS\n" : "%d failure(s)\n", failures);
    return failures != 0;
}

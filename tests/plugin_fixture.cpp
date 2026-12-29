// Plug-ins for plugin_host_test; PLUGIN_FIXTURE_KIND selects one.
//   1 a well-behaved plug-in  2 no entry point; its DllMain reports that it ran
//   3 refuses to run  4 made for a newer API  5 crashes in a command
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include "mikudancestudio/plugin/mds_plugin.h"

#if PLUGIN_FIXTURE_KIND == 2
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        SetEnvironmentVariableA("MDS_FIXTURE_FOREIGN", "ran");
    return TRUE;
}
extern "C" __declspec(dllexport) int start() { return 0; }
#else
namespace {
const MdsHost* host;
HANDLE worker;
wchar_t trace[512];

// The test reads what happened from an environment variable.
void Note(const wchar_t* text) {
    lstrcatW(trace, text);
    SetEnvironmentVariableW(L"MDS_FIXTURE_TRACE", trace);
}
void MDS_CALL Posted(void* data) { Note(static_cast<const wchar_t*>(data)); }
DWORD WINAPI Work(void*) {
    host->post(host, Posted, const_cast<wchar_t*>(L"post;"));
    return host->add_command(host, 9, L"no") == MDS_E_THREAD ? 0 : 1;
}
void MDS_CALL Command(void* user, int32_t command) {
#if PLUGIN_FIXTURE_KIND == 5
    *static_cast<volatile int*>(user) = command;
#else
    Note(user == &host && command == 7 ? L"command;" : L"bad;");
    host->set_command(host, 7, 1, 1);
    worker = CreateThread(nullptr, 0, Work, nullptr, 0, nullptr);
    WaitForSingleObject(worker, INFINITE);
    DWORD code = 1;
    GetExitCodeThread(worker, &code);
    Note(code == 0 ? L"thread;" : L"bad;");
#endif
}
void MDS_CALL Idle(void*, float seconds) {
    if (seconds == 0.25f)
        Note(L"idle;");
}
void MDS_CALL Event(void*, int32_t event, int32_t value) {
    if (event == MDS_EVENT_LANGUAGE_CHANGED)
        Note(value ? L"english;" : L"japanese;");
}
void MDS_CALL Lost(void*) { Note(L"lost;"); }
void MDS_CALL Unload(void*) { Note(L"unload;"); }
} // namespace

MDS_PLUGIN_EXPORT int MDS_CALL MdsPluginMain(const MdsHost* h, MdsPlugin* plugin) {
    host = h;
#if PLUGIN_FIXTURE_KIND == 3
    return 0;
#endif
    plugin->api = PLUGIN_FIXTURE_KIND == 4 ? MDS_PLUGIN_API + 1 : MDS_PLUGIN_API;
    plugin->name = PLUGIN_FIXTURE_KIND == 5 ? L"crash" : L"good & plain";
    plugin->version = L"1.2";
    plugin->user = PLUGIN_FIXTURE_KIND == 5 ? nullptr : static_cast<void*>(&host);
    plugin->command = Command;
#if PLUGIN_FIXTURE_KIND != 5
    plugin->idle = Idle;
    plugin->event = Event;
    plugin->device_lost = Lost;
    plugin->unload = Unload;
#endif
    host->add_command(host, 7, L"Run");
    host->add_command(host, 0, nullptr);
    host->add_command(host, 8, L"Other");
    host->log(host, L"hello from the fixture");
    return 1;
}
#endif

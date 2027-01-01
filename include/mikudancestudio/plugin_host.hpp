// Plug-ins: DLLs in the "plugins" folder beside the EXE that use the C API of
// plugin/mds_plugin.h.  plugin_host.cpp loads and calls them; plugin_scene.cpp
// gives them access to the scene.  Main thread only unless noted.
#pragma once

#include <Windows.h>

#include <string>

#include "mikudancestudio/plugin/mds_plugin.h"

struct IDirect3DDevice9;

namespace mikudancestudio {

class MMDApp;

// WM_COMMAND ids of the plug-in menu.
constexpr unsigned kPluginMenuFirst = 0x7000;
constexpr unsigned kPluginMenuLast = 0x7FFF;

struct PluginHostSetup {
    HWND window = nullptr;
    std::wstring directory; // of the EXE, with a final backslash
    bool english = false;
    int renderer = 9;
    std::wstring version;
    void (*fillScene)(MdsHost* host) = nullptr; // sets the scene functions
    void (*message)(const std::wstring& text) = nullptr; // instead of a message box (tests)
};

// Removes a leading --no-plugins from the command line.
void ConsumePluginOptions(char* commandLine);
void AllowPluginsForTest(); // takes --no-plugins back
// Adds the menu and loads the enabled plug-ins.  Nothing is loaded (the menu
// says so) after --no-plugins or with MIKUDANCESTUDIO_NO_PLUGINS=1.
void StartPlugins(const PluginHostSetup& setup);
void StopPlugins();
bool HandlePluginCommand(unsigned id);

void PluginsIdle(float seconds, bool english); // posted tasks, idle(), menu upkeep
void PluginsEvent(int event, int value);
// Before EndScene of the finished picture.
void PluginsRender(IDirect3DDevice9* device, bool recording);
void PluginsDeviceLost();
void PluginsDeviceReset(IDirect3DDevice9* device);
int LoadedPluginCount();

// ---- plugin_scene.cpp -------------------------------------------------------
void FillPluginSceneApi(MdsHost* host);
// ---- plugin_files.cpp -------------------------------------------------------
void FillPluginFileApi(MdsHost* host);
void PluginFilesTick(MMDApp* app); // gives the output size back after a picture

// StartPlugins with the application's settings; once the window exists.
void StartScenePlugins(MMDApp* app);
// After every pass of the frame driver: scene events, then PluginsIdle.
void PluginsTick(MMDApp* app);

} // namespace mikudancestudio

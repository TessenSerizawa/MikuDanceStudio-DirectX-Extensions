// ===========================================================================
// MikuDanceStudio - render backend selection (DX9 / DX11 / DX12)
// ===========================================================================
// See include/mikudancestudio/render_backend.hpp and
// docs/DX11_DX12_PORTING.md.  Every D3D12 / D3D9On12 entry point is resolved
// with GetProcAddress so the EXE still starts on systems (or SDKs) without
// them, and plain DX9 keeps exactly the original Direct3DCreate9 path.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/load_times.hpp"
#include "mikudancestudio/render_backend.hpp"

namespace mikudancestudio {
namespace {

// Same layout as D3D9ON12_ARGS in the Windows 10 SDK (d3d9.h).  Declared
// locally so the project also builds against SDKs that predate it.
struct D3D9On12Args {
    BOOL Enable9On12;
    IUnknown* pD3D12Device;
    IUnknown* ppD3D12Queues[2];
    UINT NumQueues;
    UINT NodeMask;
};

using PFN_Direct3DCreate9On12 = IDirect3D9*(WINAPI*)(UINT, D3D9On12Args*, UINT);
using PFN_D3D12CreateDeviceFn = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_D3D12GetDebugInterfaceFn = HRESULT(WINAPI*)(REFIID, void**);

struct BackendState {
    RenderBackend requested = RenderBackend::D3D9;
    RenderBackend active = RenderBackend::D3D9;
    const char* requestSource = "default";
    char fallbackReason[256] = {};
    HMODULE d3d12Module = nullptr;
    ID3D12Device* d3d12Device = nullptr;
    bool restartOnExit = false;
    IDXGIAdapter1* adapter = nullptr; // chosen GPU, nullptr = Windows default
    unsigned d3d9Adapter = 0;         // D3DADAPTER_DEFAULT
    wchar_t gpuName[128] = {};
    std::string startupGpu = "auto"; // Gpu setting the device was created with
    IDirect3DDevice9* device = nullptr; // not owned; for File > Render settings > info
};

BackendState& State() {
    static BackendState state;
    return state;
}

void Log(const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    OutputDebugStringA("[MikuDanceStudio][renderer] ");
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");
}

void SetFallback(const char* reason) {
    auto& s = State();
    std::snprintf(s.fallbackReason, sizeof(s.fallbackReason), "%s", reason);
    Log("fallback: %s", reason);
}

bool EqualsNoCase(const char* a, const char* b) {
    for (; *a != '\0' && *b != '\0'; ++a, ++b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b)))
            return false;
    }
    return *a == '\0' && *b == '\0';
}

bool StartsWithNoCase(const char* text, const char* prefix, const char** rest) {
    const char* t = text;
    for (const char* p = prefix; *p != '\0'; ++p, ++t) {
        if (*t == '\0' ||
            std::tolower(static_cast<unsigned char>(*t)) !=
                std::tolower(static_cast<unsigned char>(*p)))
            return false;
    }
    *rest = t;
    return true;
}

// Parses one option token (already split on whitespace).
bool ParseOptionToken(const char* token, RenderBackend* out) {
    const char* rest = nullptr;
    for (const char* prefix :
         {"--renderer=", "-renderer=", "/renderer=", "/renderer:", "-renderer:"}) {
        if (StartsWithNoCase(token, prefix, &rest))
            return ParseRenderBackend(rest, out);
    }
    for (const char* prefix : {"--", "-", "/"}) {
        if (StartsWithNoCase(token, prefix, &rest) && *rest != '\0' &&
            (StartsWithNoCase(rest, "dx", &rest) || StartsWithNoCase(rest, "d3d", &rest))) {
            char shorthand[16];
            std::snprintf(shorthand, sizeof(shorthand), "dx%s", rest);
            return ParseRenderBackend(shorthand, out);
        }
    }
    return false;
}

void ExeDirectory(char* buffer, DWORD size) {
    const DWORD length = GetModuleFileNameA(nullptr, buffer, size);
    if (length == 0 || length >= size) {
        buffer[0] = '\0';
        return;
    }
    char* slash = std::strrchr(buffer, '\\');
    if (slash != nullptr)
        slash[1] = '\0';
}

// ---- GPU selection (Data\Renderer.ini [Renderer] Gpu) ----------------------
// Values: "auto" (Windows default / graphics settings), "high" (high
// performance), "low" (power saving), or "pci:VVVV:DDDD:SSSSSSSS" for one
// adapter by PCI vendor / device / subsystem id (LUIDs change at reboot).

struct AdapterEntry {
    IDXGIAdapter1* adapter = nullptr; // owned
    DXGI_ADAPTER_DESC1 desc{};
};

using PFN_CreateDXGIFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);

IDXGIFactory1* CreateFactory() {
    static HMODULE dxgi = LoadLibraryA("dxgi.dll");
    auto create = dxgi == nullptr ? nullptr
                                  : reinterpret_cast<PFN_CreateDXGIFactory1Fn>(
                                        GetProcAddress(dxgi, "CreateDXGIFactory1"));
    IDXGIFactory1* factory = nullptr;
    if (create == nullptr ||
        FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
        return nullptr;
    return factory;
}

bool IsHardware(const DXGI_ADAPTER_DESC1& d) {
    // Skip WARP / "Microsoft Basic Render Driver".
    return (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 && !(d.VendorId == 0x1414 && d.DeviceId == 0x8C);
}

// Hardware adapters in DXGI order; release with ReleaseAdapters.
std::vector<AdapterEntry> EnumerateAdapters() {
    std::vector<AdapterEntry> list;
    IDXGIFactory1* factory = CreateFactory();
    if (factory == nullptr)
        return list;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        AdapterEntry e;
        e.adapter = adapter;
        if (FAILED(adapter->GetDesc1(&e.desc)) || !IsHardware(e.desc)) {
            adapter->Release();
            continue;
        }
        // The same GPU can be listed once per output on some systems.
        bool duplicate = false;
        for (const auto& known : list)
            duplicate = duplicate || (known.desc.AdapterLuid.LowPart == e.desc.AdapterLuid.LowPart &&
                                      known.desc.AdapterLuid.HighPart == e.desc.AdapterLuid.HighPart);
        if (duplicate || list.size() > kGpuMenuAdapterLast - kGpuMenuAdapterFirst) {
            adapter->Release();
            continue;
        }
        list.push_back(e);
    }
    factory->Release();
    return list;
}

void ReleaseAdapters(std::vector<AdapterEntry>& list) {
    for (auto& e : list)
        if (e.adapter != nullptr)
            e.adapter->Release();
    list.clear();
}

void PciId(const DXGI_ADAPTER_DESC1& d, char* out, std::size_t size) {
    std::snprintf(out, size, "pci:%04X:%04X:%08X", d.VendorId, d.DeviceId, d.SubSysId);
}

// Adapter for a high-performance / power-saving request (AddRef'd).
IDXGIAdapter1* AdapterByPreference(bool highPerformance) {
    IDXGIFactory1* factory = CreateFactory();
    if (factory == nullptr)
        return nullptr;
    IDXGIAdapter1* result = nullptr;
    IDXGIFactory6* f6 = nullptr;
    if (SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&f6)))) {
        // Windows 10 1803+: the same ranking as Windows' graphics settings.
        const auto pref = highPerformance ? DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE
                                          : DXGI_GPU_PREFERENCE_MINIMUM_POWER;
        for (UINT i = 0; result == nullptr; ++i) {
            IDXGIAdapter1* a = nullptr;
            if (FAILED(f6->EnumAdapterByGpuPreference(i, pref, __uuidof(IDXGIAdapter1),
                                                      reinterpret_cast<void**>(&a))))
                break;
            DXGI_ADAPTER_DESC1 d{};
            if (SUCCEEDED(a->GetDesc1(&d)) && IsHardware(d))
                result = a;
            else
                a->Release();
        }
        f6->Release();
    }
    factory->Release();
    if (result != nullptr)
        return result;
    // Older Windows: most / least dedicated video memory.
    auto list = EnumerateAdapters();
    std::size_t best = list.size();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const SIZE_T mem = list[i].desc.DedicatedVideoMemory;
        if (best == list.size() ||
            (highPerformance ? mem > list[best].desc.DedicatedVideoMemory
                             : mem < list[best].desc.DedicatedVideoMemory))
            best = i;
    }
    if (best < list.size()) {
        result = list[best].adapter;
        result->AddRef();
    }
    ReleaseAdapters(list);
    return result;
}

bool GpuIniPath(char* path, DWORD size);

std::string ConfiguredGpu() {
    char path[MAX_PATH], text[64] = {};
    char env[64] = {};
    if (GetEnvironmentVariableA("MIKUDANCESTUDIO_GPU", env, sizeof(env)) > 0)
        return env; // auto / high / low / pci:...
    if (GpuIniPath(path, MAX_PATH) &&
        GetPrivateProfileStringA("Renderer", "Gpu", "auto", text, sizeof(text), path) > 0)
        return text;
    return "auto";
}

// Resolves the configured GPU into State().adapter (nullptr: Windows default).
void ResolveConfiguredGpu() {
    auto& s = State();
    if (s.adapter != nullptr) {
        s.adapter->Release();
        s.adapter = nullptr;
    }
    s.gpuName[0] = L'\0';
    const std::string gpu = ConfiguredGpu();
    s.startupGpu = gpu;
    if (_stricmp(gpu.c_str(), "high") == 0 || _stricmp(gpu.c_str(), "low") == 0) {
        s.adapter = AdapterByPreference(_stricmp(gpu.c_str(), "high") == 0);
    } else if (_strnicmp(gpu.c_str(), "pci:", 4) == 0) {
        auto list = EnumerateAdapters();
        for (auto& e : list) {
            char id[40];
            PciId(e.desc, id, sizeof(id));
            if (s.adapter == nullptr && _stricmp(id, gpu.c_str()) == 0) {
                s.adapter = e.adapter;
                s.adapter->AddRef();
            }
        }
        ReleaseAdapters(list);
        if (s.adapter == nullptr)
            Log("GPU %s is not present; using the Windows default", gpu.c_str());
    }
    if (s.adapter != nullptr) {
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(s.adapter->GetDesc1(&d)))
            wcsncpy_s(s.gpuName, d.Description, _TRUNCATE);
        char name[256] = {};
        WideCharToMultiByte(CP_UTF8, 0, s.gpuName, -1, name, sizeof(name), nullptr, nullptr);
        Log("GPU %s -> %s", gpu.c_str(), name);
    } else {
        // Windows default: DXGI's first adapter is the one a null adapter picks.
        auto list = EnumerateAdapters();
        if (!list.empty())
            wcsncpy_s(s.gpuName, list[0].desc.Description, _TRUNCATE);
        ReleaseAdapters(list);
    }
}

// Native DX9: the D3D9 ordinal of the chosen GPU (D3D9 may not list a GPU
// that drives no display, e.g. the discrete GPU of a hybrid laptop).
unsigned D3D9OrdinalFor(IDirect3D9* d3d, IDXGIAdapter1* adapter) {
    if (d3d == nullptr || adapter == nullptr)
        return 0;
    DXGI_ADAPTER_DESC1 want{};
    if (FAILED(adapter->GetDesc1(&want)))
        return 0;
    for (UINT i = 0, n = d3d->GetAdapterCount(); i < n; ++i) {
        D3DADAPTER_IDENTIFIER9 id{};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(i, 0, &id)) && id.VendorId == want.VendorId &&
            id.DeviceId == want.DeviceId && id.SubSysId == want.SubSysId)
            return i;
    }
    Log("the chosen GPU is not listed by Direct3D 9; using the default adapter");
    return 0;
}

// ---- crash dumps (Data\CrashDumps) ------------------------------------------
// MIKUDANCESTUDIO_CRASHDUMP=0 turns them off, =full writes a full-memory dump.

using PFN_MiniDumpWriteDump = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, void*, void*, void*);

struct CrashContext {
    EXCEPTION_POINTERS* pointers = nullptr;
    DWORD threadId = 0;
    wchar_t path[MAX_PATH] = {};
    bool written = false;
};

DWORD WINAPI WriteDumpThread(void* param) {
    auto* c = static_cast<CrashContext*>(param);
    HMODULE dbghelp = LoadLibraryW(L"dbghelp.dll");
    auto write = dbghelp == nullptr
                     ? nullptr
                     : reinterpret_cast<PFN_MiniDumpWriteDump>(GetProcAddress(dbghelp, "MiniDumpWriteDump"));
    if (write == nullptr)
        return 0;
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (wchar_t* slash = wcsrchr(exe, L'\\'))
        slash[1] = L'\0';
    std::wstring dir = std::wstring(exe) + L"Data";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\CrashDumps";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    swprintf_s(c->path, L"%s\\MikuDanceStudio_%04u%02u%02u_%02u%02u%02u.dmp", dir.c_str(), t.wYear,
               t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    HANDLE file = CreateFileW(c->path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    struct {
        DWORD ThreadId;
        EXCEPTION_POINTERS* ExceptionPointers;
        BOOL ClientPointers;
    } info = {c->threadId, c->pointers, FALSE}; // MINIDUMP_EXCEPTION_INFORMATION
    char mode[8] = {};
    GetEnvironmentVariableA("MIKUDANCESTUDIO_CRASHDUMP", mode, sizeof(mode));
    // MiniDumpWithDataSegs | WithHandleData | WithIndirectlyReferencedMemory |
    // WithThreadInfo, or MiniDumpWithFullMemory for "full".
    const int type = _stricmp(mode, "full") == 0 ? 0x00000002 : 0x00000001 | 0x00000004 | 0x00000040 | 0x00001000;
    c->written = write(GetCurrentProcess(), GetCurrentProcessId(), file, type,
                       c->pointers != nullptr ? &info : nullptr, nullptr, nullptr) != FALSE;
    CloseHandle(file);
    return 0;
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* pointers) {
    static volatile LONG entered = 0;
    if (InterlockedExchange(&entered, 1) != 0)
        return EXCEPTION_CONTINUE_SEARCH; // a crash while handling a crash
    CrashContext c;
    c.pointers = pointers;
    c.threadId = GetCurrentThreadId();
    // Written from another thread: the crashed one may have no stack left.
    HANDLE thread = CreateThread(nullptr, 0, WriteDumpThread, &c, 0, nullptr);
    if (thread != nullptr) {
        WaitForSingleObject(thread, 60000);
        CloseHandle(thread);
    }
    wchar_t text[MAX_PATH + 256];
    if (c.written)
        swprintf_s(text,
                   L"MikuDanceStudio \u304C\u7570\u5E38\u7D42\u4E86\u3057\u307E\u3057\u305F\u3002\n"
                   L"\u30AF\u30E9\u30C3\u30B7\u30E5\u30C0\u30F3\u30D7\u3092\u4FDD\u5B58\u3057\u307E\u3057\u305F:\n%s\n\n"
                   L"MikuDanceStudio crashed. A crash dump was saved (see above).",
                   c.path); // "...crashed. The crash dump was saved:"
    else
        swprintf_s(text, L"MikuDanceStudio \u304C\u7570\u5E38\u7D42\u4E86\u3057\u307E\u3057\u305F\u3002\n"
                         L"MikuDanceStudio crashed (no crash dump could be written).");
    MessageBoxW(nullptr, text, L"MikuDanceStudio", MB_OK | MB_ICONERROR | MB_TOPMOST);
    return EXCEPTION_EXECUTE_HANDLER;
}

// DX11 / DX12 GPU removed (TDR, driver crash / update): keep a report and a
// dump of the moment in Data\CrashDumps and tell the user to save and restart.
void OnDeviceLost(const char* report) {
    CrashContext c; // a dump without an exception: the state when it happened
    c.threadId = GetCurrentThreadId();
    char mode[8] = {};
    const bool dumps = !(GetEnvironmentVariableA("MIKUDANCESTUDIO_CRASHDUMP", mode, sizeof(mode)) > 0 &&
                         mode[0] == '0');
    HANDLE thread = dumps ? CreateThread(nullptr, 0, WriteDumpThread, &c, 0, nullptr) : nullptr;
    if (thread != nullptr) {
        WaitForSingleObject(thread, 60000);
        CloseHandle(thread);
    }
    std::wstring textPath;
    if (c.written) {
        textPath = c.path;
        const std::size_t dot = textPath.rfind(L'.');
        textPath = textPath.substr(0, dot) + L"_gpu.txt";
        if (FILE* file = _wfopen(textPath.c_str(), L"wb")) {
            char gpu[256] = {};
            WideCharToMultiByte(CP_UTF8, 0, State().gpuName, -1, gpu, sizeof(gpu), nullptr, nullptr);
            std::fprintf(file, "MikuDanceStudio GPU device removed\r\nBackend: %s\r\nGPU: %s\r\n\r\n",
                         RenderBackendName(State().active), gpu);
            for (const char* p = report; *p != '\0'; ++p) {
                if (*p == '\n')
                    std::fputc('\r', file);
                std::fputc(*p, file);
            }
            std::fputs("\r\n", file);
            std::fclose(file);
        } else {
            textPath.clear();
        }
    }
    std::string first(report);
    first = first.substr(0, first.find('\n'));
    wchar_t reason[256] = {};
    MultiByteToWideChar(CP_UTF8, 0, first.c_str(), -1, reason, 256);
    std::wstring text =
        L"GPU \u304C\u30EA\u30BB\u30C3\u30C8\u3055\u308C\u307E\u3057\u305F\u3002"
        L"\u753B\u9762\u306F\u3053\u308C\u4EE5\u4E0A\u66F4\u65B0\u3055\u308C\u307E\u305B\u3093\u3002\n"
        L"\u4F5C\u696D\u3092\u4FDD\u5B58\u3057\u3066 MikuDanceStudio \u3092\u518D\u8D77\u52D5\u3057\u3066\u304F\u3060\u3055\u3044\u3002\n\n"
        L"The GPU was reset (driver stop / update, or a GPU command took too long). "
        L"Save your work and restart MikuDanceStudio.\n\n";
    text += reason;
    if (!textPath.empty())
        text += L"\n\n" + textPath;
    MessageBoxW(GetActiveWindow(), text.c_str(), L"MikuDanceStudio", MB_OK | MB_ICONERROR);
}

void __cdecl PureCallHandler() {
    RaiseException(0xE0000001u, EXCEPTION_NONCONTINUABLE, 0, nullptr); // into CrashFilter
}

// A text that does not fit (a huge value from a damaged file) is dropped instead of
// ending the program: the CRT functions then return their error codes.
void __cdecl IgnoreInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned,
                                    uintptr_t) {}

void InstallCrashHandler() {
    _set_invalid_parameter_handler(IgnoreInvalidParameter);
    static bool installed = false;
    char mode[8] = {};
    if (installed || (GetEnvironmentVariableA("MIKUDANCESTUDIO_CRASHDUMP", mode, sizeof(mode)) > 0 &&
                      mode[0] == '0'))
        return;
    installed = true;
    SetUnhandledExceptionFilter(CrashFilter);
    _set_purecall_handler(PureCallHandler);
}

// ---- render settings (Data\Renderer.ini [Renderer]) ------------------------
// MSAA=auto|0|2|4|8, VSync=0|1, FrameLimit=0|30|60|120|144, ShaderCache=1|0,
// Log=0|1, Debug=0|1.  Environment variables keep precedence over the file.

struct RenderSettings {
    int msaa = -1;        // -1 auto (highest available), 0 off, 2 / 4 / 8 at most
    bool vsync = false;
    int frameLimit = 0;   // frames per second, 0 = none
    bool shaderCache = true;
    bool log = false;
    bool debug = false;
    bool renderDoc = false; // load renderdoc.dll at start-up
    int output = 8;         // 8, 10 or 16 (= HDR, scRGB)
    int hdrNits = 200;      // brightness of SDR white in HDR output
    int tonemap = 0;        // 0 none, 1 soft, 2 ACES (10-bit / HDR output)
    int dpi = 0;            // 0 bitmap scaling by Windows (as MMD), 1 the same with sharp text, 2 no scaling
    bool mmdTitle = false;  // window title "MikuMikuDance [...]"
    bool sceneOrderAuto = true; // sort added models / accessories into the draw order
    bool particleGuard = true;  // see MmeHostSetParticleGuard
    bool smoothOutline = false; // see SetSkinningOptions
    bool gpuSkinning = false;
};

bool SettingsIniPath(char* path, DWORD size);

int ReadInt(const char* key, int fallback) {
    char path[MAX_PATH];
    if (!SettingsIniPath(path, MAX_PATH))
        return fallback;
    char text[32] = {};
    GetPrivateProfileStringA("Renderer", key, "", text, sizeof(text), path);
    if (text[0] == '\0')
        return fallback;
    if (_stricmp(text, "auto") == 0)
        return -1;
    return std::atoi(text);
}

// GPU skinning is on trial for its first seconds in a run.  Ending the program then,
// other than by closing it, turns it off for the next one.
enum { kTrialNone, kTrialRunning, kTrialPassed, kTrialFailed };
int g_skinningTrial = kTrialNone, g_skinningFrames = 0;
ULONGLONG g_skinningSince = 0;

void SetTrialMark(bool on) {
    char path[MAX_PATH];
    if (SettingsIniPath(path, MAX_PATH))
        WritePrivateProfileStringA("Renderer", "GpuSkinningStarting", on ? "1" : nullptr, path);
}

RenderSettings LoadSettings() {
    RenderSettings r;
    r.msaa = ReadInt("MSAA", -1);
    if (r.msaa != -1 && r.msaa != 0 && r.msaa != 2 && r.msaa != 4 && r.msaa != 8)
        r.msaa = -1;
    r.vsync = ReadInt("VSync", 0) != 0;
    r.frameLimit = (std::max)(0, ReadInt("FrameLimit", 0));
    r.shaderCache = ReadInt("ShaderCache", 1) != 0;
    r.log = ReadInt("Log", 0) != 0;
    r.debug = ReadInt("Debug", 0) != 0;
    r.renderDoc = ReadInt("RenderDoc", 0) != 0;
    r.dpi = ReadInt("Dpi", 0);
    if (r.dpi < 0 || r.dpi > 2)
        r.dpi = 0;
    r.mmdTitle = ReadInt("MmdTitle", 0) != 0;
    r.sceneOrderAuto = ReadInt("SceneOrderAuto", 1) != 0;
    r.particleGuard = ReadInt("ParticleGuard", 1) != 0;
    r.smoothOutline = ReadInt("SmoothOutline", 0) != 0;
    r.gpuSkinning = ReadInt("GpuSkinning", 0) != 0;
    if (r.gpuSkinning && ReadInt("GpuSkinningStarting", 0) != 0) {
        // The last run ended while it was being tried (see RenderBackendGpuSkinningRan).
        r.gpuSkinning = false;
        g_skinningTrial = kTrialFailed;
        SetTrialMark(false);
        char path[MAX_PATH];
        if (SettingsIniPath(path, MAX_PATH))
            WritePrivateProfileStringA("Renderer", "GpuSkinning", "0", path);
    }
    {
        char path[MAX_PATH], text[16] = {};
        if (SettingsIniPath(path, MAX_PATH))
            GetPrivateProfileStringA("Renderer", "Output", "8", text, sizeof(text), path);
        r.output = _stricmp(text, "hdr") == 0 ? 16 : std::atoi(text) == 10 ? 10 : 8;
    }
    r.hdrNits = ReadInt("HdrNits", 200);
    if (r.hdrNits != 100 && r.hdrNits != 200 && r.hdrNits != 300)
        r.hdrNits = 200;
    {
        char path[MAX_PATH], text[16] = {};
        if (SettingsIniPath(path, MAX_PATH))
            GetPrivateProfileStringA("Renderer", "Tonemap", "none", text, sizeof(text), path);
        r.tonemap = _stricmp(text, "aces") == 0 ? 2 : _stricmp(text, "soft") == 0 ? 1 : 0;
    }
    return r;
}

RenderSettings& Settings() {
    static RenderSettings settings = LoadSettings();
    return settings;
}

// Applies the file's debugging switches as environment variables for the
// RHI (which reads them once, lazily); variables set by the user win.
void ApplySettingsToEnvironment() {
    const RenderSettings& r = Settings();
    const auto setIfAbsent = [](const char* name, const char* value) {
        char existing[8];
        if (GetEnvironmentVariableA(name, existing, sizeof(existing)) == 0)
            SetEnvironmentVariableA(name, value);
    };
    if (!r.shaderCache)
        setIfAbsent("MIKUDANCESTUDIO_SHADER_CACHE", "0");
    if (r.log)
        setIfAbsent("MIKUDANCESTUDIO_RHI_LOG", "1");
    if (r.debug)
        setIfAbsent("MIKUDANCESTUDIO_RHI_DEBUG", "1");
    if (r.output != 8)
        setIfAbsent("MIKUDANCESTUDIO_OUTPUT", r.output == 16 ? "hdr" : "10");
    char nits[8];
    std::snprintf(nits, sizeof(nits), "%d", r.hdrNits);
    setIfAbsent("MIKUDANCESTUDIO_HDR_NITS", nits);
    static const char* const kTonemaps[3] = {"none", "soft", "aces"};
    setIfAbsent("MIKUDANCESTUDIO_TONEMAP", kTonemaps[r.tonemap]);
    // Optional ini key HdrPeak = nits: overrides the monitor's peak luminance.
    const int peak = ReadInt("HdrPeak", 0);
    if (peak >= 100) {
        char value[16];
        std::snprintf(value, sizeof(value), "%d", peak);
        setIfAbsent("MIKUDANCESTUDIO_HDR_PEAK", value);
    }
}

// High-DPI monitors.  The window layout and its painting use fixed pixel
// positions, so Windows enlarges the window as a whole:
//   0  as a bitmap (the default, exactly what MMD looks like)
//   1  GDI text and lines are drawn at the monitor's resolution (sharp), the
//      viewport is enlarged (Windows 10 1809+, otherwise like 0)
//   2  not at all: every pixel is a monitor pixel, the viewport is sharpest,
//      buttons and text are small
// Must run before the first window is created.
void ApplyDpiMode(int mode) {
    using Function = BOOL(WINAPI*)(HANDLE);
    auto set = reinterpret_cast<Function>(
        GetProcAddress(GetModuleHandleA("user32.dll"), "SetProcessDpiAwarenessContext"));
    if (set == nullptr)
        return;
    if (mode == 1)
        set(reinterpret_cast<HANDLE>(static_cast<LONG_PTR>(-5))); // UNAWARE_GDISCALED
    else if (mode == 2)
        set(reinterpret_cast<HANDLE>(static_cast<LONG_PTR>(-2))); // SYSTEM_AWARE
}

std::wstring ShaderCacheDirectory() {
    wchar_t base[MAX_PATH] = {};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return std::wstring();
    return std::wstring(base) + L"\\MikuDanceStudio\\ShaderCache";
}

// Deletes the cached shaders / pipelines; returns the number of files removed.
int ClearShaderCache() {
    const std::wstring dir = ShaderCacheDirectory();
    if (dir.empty())
        return 0;
    int removed = 0;
    WIN32_FIND_DATAW found{};
    HANDLE find = FindFirstFileW((dir + L"\\*.bin").c_str(), &found);
    if (find == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
            DeleteFileW((dir + L"\\" + found.cFileName).c_str()))
            ++removed;
    } while (FindNextFileW(find, &found));
    FindClose(find);
    return removed;
}

// ---- frame limiter -----------------------------------------------------------

struct FrameLimiter {
    LARGE_INTEGER frequency{};
    long long next = 0;
    HANDLE timer = nullptr;
};

FrameLimiter& Limiter() {
    static FrameLimiter limiter;
    return limiter;
}

void WaitUntil(FrameLimiter& l, long long target) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (now.QuadPart >= target)
        return;
    if (l.timer == nullptr) {
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803+), else a plain timer.
        l.timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
        if (l.timer == nullptr)
            l.timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    // Sleep until ~1 ms before the target, then spin the rest.
    const long long remaining = target - now.QuadPart;
    const long long hundredNs = remaining * 10000000 / l.frequency.QuadPart - 10000;
    if (hundredNs > 0 && l.timer != nullptr) {
        LARGE_INTEGER due;
        due.QuadPart = -hundredNs;
        if (SetWaitableTimer(l.timer, &due, 0, nullptr, nullptr, FALSE))
            WaitForSingleObject(l.timer, 1000);
    }
    do {
        YieldProcessor();
        QueryPerformanceCounter(&now);
    } while (now.QuadPart < target);
}

// Encoding a recording must not be slowed down.
bool Recording() {
    return FindWindowW(L"RecWindow", nullptr) != nullptr;
}

// ---- RenderDoc (in-application API 1.1.2) ----------------------------------
// renderdoc.dll must be in the process before the D3D11 / D3D12 device is
// created: launched from RenderDoc it already is, otherwise it is loaded at
// start-up when File > Render settings > Load RenderDoc is on (or
// MIKUDANCESTUDIO_RENDERDOC=1).  RenderDoc does not capture Direct3D 9.

struct RenderDocApi {
    void* GetAPIVersion;
    void* SetCaptureOptionU32;
    void* SetCaptureOptionF32;
    void* GetCaptureOptionU32;
    void* GetCaptureOptionF32;
    void* SetFocusToggleKeys;
    void* SetCaptureKeys;
    void* GetOverlayBits;
    void(__cdecl* MaskOverlayBits)(std::uint32_t andMask, std::uint32_t orMask);
    void* RemoveHooks;
    void* UnloadCrashHandler;
    void(__cdecl* SetCaptureFilePathTemplate)(const char* pathTemplate);
    void* GetCaptureFilePathTemplate;
    std::uint32_t(__cdecl* GetNumCaptures)();
    std::uint32_t(__cdecl* GetCapture)(std::uint32_t index, char* filename, std::uint32_t* length,
                                       std::uint64_t* timestamp);
    void(__cdecl* TriggerCapture)();
    std::uint32_t(__cdecl* IsTargetControlConnected)();
    std::uint32_t(__cdecl* LaunchReplayUI)(std::uint32_t connectTargetControl, const char* cmdline);
};

RenderDocApi* g_renderDoc = nullptr;

using PFN_RENDERDOC_GetAPI = int(__cdecl*)(int version, void** api);

void LoadRenderDoc(bool loadIfAbsent) {
    if (g_renderDoc != nullptr)
        return;
    HMODULE module = GetModuleHandleA("renderdoc.dll"); // launched from RenderDoc
    if (module == nullptr && loadIfAbsent) {
        char path[MAX_PATH];
        ExeDirectory(path, MAX_PATH);
        if (strcat_s(path, MAX_PATH, "renderdoc.dll") == 0)
            module = LoadLibraryA(path);
        if (module == nullptr) {
            char programFiles[MAX_PATH] = {};
            if (GetEnvironmentVariableA("ProgramFiles", programFiles, MAX_PATH) > 0) {
                std::snprintf(path, sizeof(path), "%s\\RenderDoc\\renderdoc.dll", programFiles);
                module = LoadLibraryA(path);
            }
        }
    }
    if (module == nullptr)
        return;
    auto getApi = reinterpret_cast<PFN_RENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
    void* api = nullptr;
    if (getApi == nullptr || getApi(10102 /* eRENDERDOC_API_Version_1_1_2 */, &api) != 1 || api == nullptr)
        return;
    g_renderDoc = static_cast<RenderDocApi*>(api);
    char captures[MAX_PATH];
    ExeDirectory(captures, MAX_PATH);
    if (strcat_s(captures, MAX_PATH, "Data") == 0) {
        CreateDirectoryA(captures, nullptr);
        strcat_s(captures, MAX_PATH, "\\Captures");
        CreateDirectoryA(captures, nullptr);
        strcat_s(captures, MAX_PATH, "\\MikuDanceStudio");
        g_renderDoc->SetCaptureFilePathTemplate(captures);
    }
    g_renderDoc->MaskOverlayBits(0, 0); // no RenderDoc overlay over the viewport
    Log("RenderDoc loaded");
}

// ---- D3D12 / D3D9On12 ----------------------------------------------------

bool CreateD3D12Device(BackendState& s) {
    s.d3d12Module = LoadLibraryA("d3d12.dll");
    if (s.d3d12Module == nullptr) {
        SetFallback("d3d12.dll was not found (Windows 10 or later is required for DX12)");
        return false;
    }

    char debugFlag[8] = {};
    if (GetEnvironmentVariableA("MIKUDANCESTUDIO_D3D12_DEBUG", debugFlag, sizeof(debugFlag)) >
            0 &&
        debugFlag[0] == '1') {
        auto getDebug = reinterpret_cast<PFN_D3D12GetDebugInterfaceFn>(
            GetProcAddress(s.d3d12Module, "D3D12GetDebugInterface"));
        ID3D12Debug* debug = nullptr;
        if (getDebug != nullptr &&
            SUCCEEDED(getDebug(__uuidof(ID3D12Debug), reinterpret_cast<void**>(&debug)))) {
            debug->EnableDebugLayer();
            debug->Release();
            Log("D3D12 debug layer enabled");
        }
    }

    auto createDevice = reinterpret_cast<PFN_D3D12CreateDeviceFn>(
        GetProcAddress(s.d3d12Module, "D3D12CreateDevice"));
    if (createDevice == nullptr) {
        SetFallback("D3D12CreateDevice is not exported by d3d12.dll");
        return false;
    }
    const HRESULT hr = createDevice(s.adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                    reinterpret_cast<void**>(&s.d3d12Device));
    if (FAILED(hr) || s.d3d12Device == nullptr) {
        char reason[128];
        std::snprintf(reason, sizeof(reason),
                      "D3D12CreateDevice(FL 11_0) failed (hr=0x%08X)",
                      static_cast<unsigned>(hr));
        SetFallback(reason);
        s.d3d12Device = nullptr;
        return false;
    }
    return true;
}

IDirect3D9* CreateD3D9On12(BackendState& s) {
    HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
    if (d3d9 == nullptr)
        d3d9 = LoadLibraryA("d3d9.dll");
    auto create9On12 = d3d9 == nullptr ? nullptr
                                       : reinterpret_cast<PFN_Direct3DCreate9On12>(
                                             GetProcAddress(d3d9, "Direct3DCreate9On12"));
    if (create9On12 == nullptr) {
        SetFallback("Direct3DCreate9On12 is unavailable (Windows 10 1803 or later is required)");
        return nullptr;
    }
    if (!CreateD3D12Device(s))
        return nullptr;

    D3D9On12Args args{};
    args.Enable9On12 = TRUE;
    args.pD3D12Device = s.d3d12Device;
    args.NumQueues = 0; // let the mapping layer create its own queue
    IDirect3D9* d3d = create9On12(D3D_SDK_VERSION, &args, 1);
    if (d3d == nullptr) {
        SetFallback("Direct3DCreate9On12 returned null");
        return nullptr;
    }
    return d3d;
}

} // namespace

const char* RenderBackendName(RenderBackend backend) {
    switch (backend) {
    case RenderBackend::D3D9:
        return "DX9";
    case RenderBackend::D3D9On12:
        return "DX12 (D3D9On12)";
    case RenderBackend::D3D11:
        return "DX11";
    case RenderBackend::D3D12:
        return "DX12";
    }
    return "DX9";
}

bool ParseRenderBackend(const char* text, RenderBackend* out) {
    if (text == nullptr || out == nullptr)
        return false;
    struct Alias {
        const char* name;
        RenderBackend backend;
    };
    static constexpr Alias kAliases[] = {
        {"dx9", RenderBackend::D3D9},           {"d3d9", RenderBackend::D3D9},
        {"9", RenderBackend::D3D9},             {"dx11", RenderBackend::D3D11},
        {"d3d11", RenderBackend::D3D11},        {"11", RenderBackend::D3D11},
        {"dx12", RenderBackend::D3D12},         {"d3d12", RenderBackend::D3D12},
        {"12", RenderBackend::D3D12},           {"9on12", RenderBackend::D3D9On12},
        {"d3d9on12", RenderBackend::D3D9On12},  {"dx9on12", RenderBackend::D3D9On12},
    };
    for (const auto& alias : kAliases) {
        if (EqualsNoCase(text, alias.name)) {
            *out = alias.backend;
            return true;
        }
    }
    return false;
}

bool ConsumeRenderBackendOptions(char* commandLine, RenderBackend* out) {
    if (commandLine == nullptr)
        return false;
    bool found = false;
    char* cursor = commandLine;
    for (;;) {
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        // Options are only recognised before the file path; a quoted
        // argument always starts the path.
        if (*cursor != '-' && *cursor != '/')
            break;
        char* end = cursor;
        while (*end != '\0' && *end != ' ' && *end != '\t')
            ++end;
        char token[64];
        const size_t length = static_cast<size_t>(end - cursor);
        if (length >= sizeof(token))
            break;
        std::memcpy(token, cursor, length);
        token[length] = '\0';
        RenderBackend parsed;
        if (!ParseOptionToken(token, &parsed))
            break;
        *out = parsed;
        found = true;
        cursor = end;
    }
    if (found) {
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        std::memmove(commandLine, cursor, std::strlen(cursor) + 1);
    }
    return found;
}

void SelectRenderBackend(char* commandLine) {
    auto& s = State();
    ApplyDpiMode(Settings().dpi);
    RenderBackend backend = RenderBackend::D3D9;
    const char* source = "default";

    char text[32] = {};
    if (ConsumeRenderBackendOptions(commandLine, &backend)) {
        source = "command line";
    } else if (GetEnvironmentVariableA("MIKUDANCESTUDIO_RENDERER", text, sizeof(text)) > 0 &&
               ParseRenderBackend(text, &backend)) {
        source = "MIKUDANCESTUDIO_RENDERER";
    } else {
        char path[MAX_PATH];
        ExeDirectory(path, MAX_PATH);
        if (path[0] != '\0' &&
            strcat_s(path, MAX_PATH, "Data\\Renderer.ini") == 0 &&
            GetPrivateProfileStringA("Renderer", "Backend", "", text, sizeof(text), path) > 0 &&
            ParseRenderBackend(text, &backend)) {
            source = "Data\\Renderer.ini";
        }
    }
    s.requested = backend;
    s.requestSource = source;
    Log("requested %s (from %s)", RenderBackendName(backend), source);
    InstallCrashHandler();
    d3d9rhi::SetDeviceLostHandler(&OnDeviceLost);
    ApplySettingsToEnvironment();
}

unsigned RenderBackendMsaaLimit() {
    const int msaa = Settings().msaa;
    return msaa < 0 ? 8u : static_cast<unsigned>(msaa);
}

bool RenderBackendSceneOrderAuto() {
    return Settings().sceneOrderAuto;
}

bool RenderBackendParticleGuard() {
    return Settings().particleGuard;
}

bool RenderBackendSmoothOutline() {
    return Settings().smoothOutline;
}

bool RenderBackendGpuSkinning() {
    return Settings().gpuSkinning;
}

void RenderBackendGpuSkinningRan() {
    if (g_skinningTrial == kTrialPassed)
        return;
    if (g_skinningTrial != kTrialRunning) {
        g_skinningTrial = kTrialRunning;
        g_skinningFrames = 0;
        g_skinningSince = GetTickCount64();
        SetTrialMark(true);
    } else if (++g_skinningFrames >= 300 && GetTickCount64() - g_skinningSince >= 5000) {
        g_skinningTrial = kTrialPassed;
        SetTrialMark(false);
    }
}

bool RenderBackendGpuSkinningFailed() {
    const bool failed = g_skinningTrial == kTrialFailed;
    if (failed)
        g_skinningTrial = kTrialNone;
    return failed;
}

bool RenderBackendVSync() {
    return Settings().vsync;
}

namespace {

// ---- GPU timing on a native D3D9 device (timestamp queries) ----------------
// The emulated DX11 / DX12 devices time every draw inside d3d9rhi; on DX9 the
// sections come from MMEffect (one per effect pass) and everything between
// them is "MMD (other)".
class NativeTiming {
public:
    static constexpr std::uint32_t kFrames = 4, kMaxSections = 256;

    void Enable(IDirect3DDevice9* device, bool enabled) {
        Release();
        enabled_ = enabled && device != nullptr;
        device_ = device;
    }
    bool Enabled() const { return enabled_; }
    // Queries do not survive IDirect3DDevice9::Reset: drop them; the next
    // section creates new ones.
    void BeforeReset() { Release(); }

    void Section(const char* label) {
        if (!enabled_)
            return;
        Frame& f = frames_[index_];
        if (!f.begun && !BeginFrame(f))
            return;
        const char* name = label != nullptr ? label : kOther;
        if (!f.labels.empty() && f.labels.back() == name)
            return;
        if (f.labels.size() + 1 >= kMaxSections || !Stamp(f))
            return;
        f.labels.push_back(name);
    }

    // Right before Present: closes the frame and collects finished ones.
    void EndFrame() {
        if (!enabled_)
            return;
        Frame& f = frames_[index_];
        if (f.begun) {
            Stamp(f); // end of the last section
            f.disjoint->Issue(D3DISSUE_END);
            f.frequency->Issue(D3DISSUE_END);
            f.begun = false;
            f.pending = true;
        }
        index_ = (index_ + 1) % kFrames;
        for (std::uint32_t i = 1; i < kFrames; ++i)
            Poll(frames_[(index_ + i) % kFrames]);
        Frame& next = frames_[index_];
        if (next.pending) // the GPU is more than kFrames behind: drop it
            next.pending = false;
        Section(nullptr); // the next frame starts with MMD's own drawing
    }

    bool Latest(std::vector<rhi::GpuTiming>* out) {
        if (!ready_)
            return false;
        *out = latest_;
        ready_ = false;
        return true;
    }

    ~NativeTiming() { Release(); }

private:
    static constexpr const char* kOther = "MMD (other)";
    struct Frame {
        IDirect3DQuery9* disjoint = nullptr;
        IDirect3DQuery9* frequency = nullptr;
        std::vector<IDirect3DQuery9*> stamps;
        std::vector<std::string> labels;
        std::uint32_t used = 0;
        bool begun = false, pending = false;
    };

    bool BeginFrame(Frame& f) {
        if (f.pending)
            return false; // still in flight (EndFrame drops it when reused)
        if (f.disjoint == nullptr &&
            (FAILED(device_->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &f.disjoint)) ||
             FAILED(device_->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &f.frequency)))) {
            enabled_ = false; // the driver has no timestamp queries
            return false;
        }
        f.labels.clear();
        f.used = 0;
        f.disjoint->Issue(D3DISSUE_BEGIN);
        f.begun = true;
        return true;
    }

    bool Stamp(Frame& f) {
        if (f.used == f.stamps.size()) {
            IDirect3DQuery9* q = nullptr;
            if (FAILED(device_->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q)))
                return false;
            f.stamps.push_back(q);
        }
        f.stamps[f.used++]->Issue(D3DISSUE_END);
        return true;
    }

    void Poll(Frame& f) {
        if (!f.pending)
            return;
        BOOL disjoint = FALSE;
        UINT64 frequency = 0;
        HRESULT hr = f.disjoint->GetData(&disjoint, sizeof(disjoint), 0);
        if (hr == S_FALSE)
            return;
        if (hr == S_OK)
            hr = f.frequency->GetData(&frequency, sizeof(frequency), 0);
        std::vector<UINT64> ticks(f.used);
        for (std::uint32_t i = 0; hr == S_OK && i < f.used; ++i)
            hr = f.stamps[i]->GetData(&ticks[i], sizeof(UINT64), 0);
        if (hr == S_FALSE)
            return;
        f.pending = false;
        if (hr != S_OK || disjoint || frequency == 0)
            return; // lost device / unreliable frame
        latest_.clear();
        for (std::size_t i = 0; i < f.labels.size() && i + 1 < ticks.size(); ++i) {
            const double ms = static_cast<double>(ticks[i + 1] - ticks[i]) * 1000.0 /
                              static_cast<double>(frequency);
            latest_.push_back({f.labels[i], ms});
        }
        ready_ = true;
    }

    void Release() {
        for (Frame& f : frames_) {
            if (f.disjoint != nullptr)
                f.disjoint->Release();
            if (f.frequency != nullptr)
                f.frequency->Release();
            for (IDirect3DQuery9* q : f.stamps)
                q->Release();
            f = Frame();
        }
        index_ = 0;
        ready_ = false;
    }

    IDirect3DDevice9* device_ = nullptr;
    bool enabled_ = false;
    Frame frames_[kFrames];
    std::uint32_t index_ = 0;
    std::vector<rhi::GpuTiming> latest_;
    bool ready_ = false;
};

NativeTiming& NativeTimer() {
    static NativeTiming timer;
    return timer;
}

bool IsEmulatedBackend(RenderBackend backend) {
    return backend != RenderBackend::D3D9 && backend != RenderBackend::D3D9On12;
}

} // namespace

bool RenderBackendNativeTimingActive() {
    return NativeTimer().Enabled();
}

void RenderBackendNativeTimingSection(const char* label) {
    NativeTimer().Section(label);
}

void RenderBackendBeforeReset() {
    NativeTimer().BeforeReset();
}

void RenderBackendBeforePresent() {
    NativeTimer().EndFrame();
    const int fps = Settings().frameLimit;
    auto& l = Limiter();
    if (fps <= 0 || Recording()) {
        l.next = 0;
        return;
    }
    if (l.frequency.QuadPart == 0)
        QueryPerformanceFrequency(&l.frequency);
    const long long interval = l.frequency.QuadPart / fps;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // Far behind (a stall, or the first frame): start counting again.
    if (l.next == 0 || now.QuadPart > l.next + interval * 4)
        l.next = now.QuadPart;
    WaitUntil(l, l.next);
    l.next += interval;
}

void RenderBackendSetDevice(IDirect3DDevice9* device) {
    State().device = device;
}

RenderBackend RequestedRenderBackend() {
    return State().requested;
}

RenderBackend ActiveRenderBackend() {
    return State().active;
}

namespace {
// Native DX11 / DX12: the D3D9 API emulated on the RHI (src/d3d9rhi).
IDirect3D9* CreateNative(BackendState& s, rhi::Backend backend) {
    rhi::DeviceOptions options;
    char flag[8] = {};
    options.debugLayer =
        (GetEnvironmentVariableA("MIKUDANCESTUDIO_RHI_DEBUG", flag, sizeof(flag)) > 0 &&
         flag[0] == '1') ||
        (GetEnvironmentVariableA("MIKUDANCESTUDIO_D3D12_DEBUG", flag, sizeof(flag)) > 0 &&
         flag[0] == '1');
    options.adapter = s.adapter;
    std::string error;
    IDirect3D9* d3d = d3d9rhi::CreateDirect3D9OnRhi(backend, options, &error);
    if (d3d == nullptr) {
        char reason[256];
        std::snprintf(reason, sizeof(reason), "native %s unavailable: %s",
                      backend == rhi::Backend::D3D12 ? "DX12" : "DX11", error.c_str());
        SetFallback(reason);
    }
    return d3d;
}
} // namespace

IDirect3D9* CreateDirect3D9ForTest() {
    char empty[1] = {0};
    SelectRenderBackend(empty);
    return CreateDirect3D9ForSelectedBackend();
}

IDirect3D9* CreateDirect3D9ForSelectedBackend() {
    auto& s = State();
    s.fallbackReason[0] = '\0';
    s.d3d9Adapter = 0;
    ResolveConfiguredGpu();
    {
        char flag[4] = {};
        const bool envRenderDoc = GetEnvironmentVariableA("MIKUDANCESTUDIO_RENDERDOC", flag, sizeof(flag)) > 0 &&
                                  flag[0] == '1';
        LoadRenderDoc(Settings().renderDoc || envRenderDoc); // before any device exists
    }
    IDirect3D9* d3d = nullptr;

    switch (s.requested) {
    case RenderBackend::D3D12:
        d3d = CreateNative(s, rhi::Backend::D3D12);
        if (d3d != nullptr) {
            s.active = RenderBackend::D3D12;
            Log("active %s", RenderBackendName(s.active));
            return d3d;
        }
        // Next best on the D3D12 runtime: the D3D9On12 mapping layer.
        [[fallthrough]];
    case RenderBackend::D3D9On12:
        d3d = CreateD3D9On12(s);
        if (d3d != nullptr) {
            s.active = RenderBackend::D3D9On12;
            Log("active %s", RenderBackendName(s.active));
            return d3d;
        }
        break;
    case RenderBackend::D3D11:
        d3d = CreateNative(s, rhi::Backend::D3D11);
        if (d3d != nullptr) {
            s.active = RenderBackend::D3D11;
            Log("active %s", RenderBackendName(s.active));
            return d3d;
        }
        break;
    case RenderBackend::D3D9:
        break;
    }

    if (s.d3d12Device != nullptr) {
        s.d3d12Device->Release();
        s.d3d12Device = nullptr;
    }
    s.active = RenderBackend::D3D9;
    d3d = Direct3DCreate9(D3D_SDK_VERSION);
    s.d3d9Adapter = D3D9OrdinalFor(d3d, s.adapter);
    if (d3d != nullptr && s.adapter == nullptr) {
        D3DADAPTER_IDENTIFIER9 id{};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(s.d3d9Adapter, 0, &id)))
            MultiByteToWideChar(CP_ACP, 0, id.Description, -1, s.gpuName, 128);
    }
    Log("active %s%s", RenderBackendName(s.active), d3d == nullptr ? " (failed)" : "");
    return d3d;
}

unsigned RenderBackendD3D9Adapter() {
    return State().d3d9Adapter;
}

const wchar_t* RenderBackendGpuName() {
    return State().gpuName;
}

IUnknown* RenderBackendD3D12Device() {
    return State().d3d12Device;
}

const char* RenderBackendFallbackReason() {
    return State().fallbackReason;
}

void ApplyRenderBackendTitle(HWND hwnd) {
    auto& s = State();
    if (hwnd == nullptr)
        return;
    const bool fellBack = s.requested != RenderBackend::D3D9 && s.active == RenderBackend::D3D9;
    const bool chosenGpu = s.adapter != nullptr && s.gpuName[0] != L'\0';
    if (s.active == RenderBackend::D3D9 && !fellBack && !chosenGpu)
        return; // keep the original title for plain DX9
    wchar_t title[512] = {};
    GetWindowTextW(hwnd, title, 512);
    wchar_t suffix[256];
    if (fellBack)
        swprintf_s(suffix, L" [%hs -> DX9]", RenderBackendName(s.requested));
    else
        swprintf_s(suffix, L" [%hs]", RenderBackendName(s.active));
    wcscat_s(title, suffix);
    if (chosenGpu) { // a GPU picked in File > GPU
        swprintf_s(suffix, L" [%s]", s.gpuName);
        wcscat_s(title, suffix);
    }
    SetWindowTextW(hwnd, title);
}

namespace {

constexpr const char* kIniBackendNames[] = {"dx9", "dx11", "dx12"};

bool IniPath(char* path, DWORD size) {
    ExeDirectory(path, size);
    return path[0] != '\0' && strcat_s(path, size, "Data\\Renderer.ini") == 0;
}


bool GpuIniPath(char* path, DWORD size) {
    return IniPath(path, size);
}

bool SettingsIniPath(char* path, DWORD size) {
    return IniPath(path, size);
}

// Backend stored in Data\Renderer.ini (DX9 when absent or unreadable).
RenderBackend ConfiguredRenderBackend() {
    char path[MAX_PATH], text[32] = {};
    RenderBackend backend = RenderBackend::D3D9;
    if (IniPath(path, MAX_PATH) &&
        GetPrivateProfileStringA("Renderer", "Backend", "", text, sizeof(text), path) > 0)
        ParseRenderBackend(text, &backend);
    return backend;
}

int MenuIndexOf(RenderBackend backend) {
    switch (backend) {
    case RenderBackend::D3D11:
        return 1;
    case RenderBackend::D3D12:
    case RenderBackend::D3D9On12:
        return 2;
    default:
        return 0;
    }
}

void CheckRendererItem(HMENU menu, RenderBackend backend) {
    CheckMenuRadioItem(menu, kRendererMenuDx9, kRendererMenuDx12,
                       kRendererMenuDx9 + MenuIndexOf(backend), MF_BYCOMMAND);
}

// PCI ids of the adapters listed in File > GPU, by menu position.
std::vector<std::string>& MenuAdapters() {
    static std::vector<std::string> ids;
    return ids;
}

unsigned GpuMenuIdFor(const std::string& gpu) {
    if (_stricmp(gpu.c_str(), "high") == 0)
        return kGpuMenuHighPerformance;
    if (_stricmp(gpu.c_str(), "low") == 0)
        return kGpuMenuPowerSaving;
    const auto& ids = MenuAdapters();
    for (std::size_t i = 0; i < ids.size(); ++i)
        if (_stricmp(ids[i].c_str(), gpu.c_str()) == 0)
            return kGpuMenuAdapterFirst + static_cast<unsigned>(i);
    return kGpuMenuAuto;
}

void CheckGpuItem(HMENU menu, const std::string& gpu) {
    const unsigned id = GpuMenuIdFor(gpu);
    for (unsigned item : {kGpuMenuAuto, kGpuMenuHighPerformance, kGpuMenuPowerSaving})
        CheckMenuItem(menu, item, MF_BYCOMMAND | (item == id ? MF_CHECKED : MF_UNCHECKED));
    for (unsigned i = 0; i < MenuAdapters().size(); ++i)
        CheckMenuItem(menu, kGpuMenuAdapterFirst + i,
                      MF_BYCOMMAND | (kGpuMenuAdapterFirst + i == id ? MF_CHECKED : MF_UNCHECKED));
}

HMENU BuildGpuMenu(bool english) {
    HMENU sub = CreatePopupMenu();
    // "Automatic (Windows graphics settings)", "High performance", "Power saving"
    AppendMenuW(sub, MF_STRING, kGpuMenuAuto,
                english ? L"Automatic (Windows setting)"
                        : L"\u81EA\u52D5 (Windows\u306E\u8A2D\u5B9A)");
    AppendMenuW(sub, MF_STRING, kGpuMenuHighPerformance,
                english ? L"High performance" : L"\u9AD8\u30D1\u30D5\u30A9\u30FC\u30DE\u30F3\u30B9");
    AppendMenuW(sub, MF_STRING, kGpuMenuPowerSaving,
                english ? L"Power saving" : L"\u7701\u96FB\u529B");
    auto list = EnumerateAdapters();
    auto& ids = MenuAdapters();
    ids.clear();
    if (!list.empty())
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    for (std::size_t i = 0; i < list.size(); ++i) {
        char id[40];
        PciId(list[i].desc, id, sizeof(id));
        ids.push_back(id);
        wchar_t label[192];
        const double gb = static_cast<double>(list[i].desc.DedicatedVideoMemory) / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 0.5)
            swprintf_s(label, L"%s (%.0f GB)", list[i].desc.Description, gb);
        else
            swprintf_s(label, L"%s", list[i].desc.Description);
        AppendMenuW(sub, MF_STRING, kGpuMenuAdapterFirst + static_cast<unsigned>(i), label);
    }
    ReleaseAdapters(list);
    CheckGpuItem(sub, ConfiguredGpu());
    return sub;
}

struct Choice {
    int value;
    const wchar_t* label;
};
const Choice kMsaaChoices[] = {{-1, L"auto"}, {0, L"off"}, {2, L"2x"}, {4, L"4x"}, {8, L"8x"}};
const int kFpsChoices[] = {0, 30, 60, 120, 144};

void CheckSettingsItems(HMENU menu) {
    const RenderSettings& r = Settings();
    for (unsigned i = 0; i < 5; ++i) {
        CheckMenuItem(menu, kSettingsMsaaAuto + i,
                      MF_BYCOMMAND | (kMsaaChoices[i].value == r.msaa ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(menu, kSettingsFpsNone + i,
                      MF_BYCOMMAND | (kFpsChoices[i] == r.frameLimit ? MF_CHECKED : MF_UNCHECKED));
    }
    CheckMenuItem(menu, kSettingsVSync, MF_BYCOMMAND | (r.vsync ? MF_CHECKED : MF_UNCHECKED));
    const int outputs[3] = {8, 10, 16};
    const int nits[3] = {100, 200, 300};
    for (unsigned i = 0; i < 3; ++i) {
        CheckMenuItem(menu, kSettingsOutput8 + i,
                      MF_BYCOMMAND | (outputs[i] == r.output ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(menu, kSettingsNits100 + i,
                      MF_BYCOMMAND | (nits[i] == r.hdrNits ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(menu, kSettingsTonemapNone + i,
                      MF_BYCOMMAND | (static_cast<int>(i) == r.tonemap ? MF_CHECKED : MF_UNCHECKED));
    }
    for (unsigned i = 0; i < 3; ++i)
        CheckMenuItem(menu, kSettingsDpiFirst + i,
                      MF_BYCOMMAND | (static_cast<int>(i) == r.dpi ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsMmdTitle, MF_BYCOMMAND | (r.mmdTitle ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsParticleGuard, MF_BYCOMMAND | (r.particleGuard ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsSmoothOutline, MF_BYCOMMAND | (r.smoothOutline ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsGpuSkinning, MF_BYCOMMAND | (r.gpuSkinning ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsShaderCache, MF_BYCOMMAND | (r.shaderCache ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsLog, MF_BYCOMMAND | (r.log ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsDebugLayer, MF_BYCOMMAND | (r.debug ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, kSettingsRenderDocLoad, MF_BYCOMMAND | (r.renderDoc ? MF_CHECKED : MF_UNCHECKED));
    const UINT rdState = g_renderDoc != nullptr ? MF_ENABLED : MF_GRAYED;
    EnableMenuItem(menu, kSettingsRenderDocCapture, MF_BYCOMMAND | rdState);
    EnableMenuItem(menu, kSettingsRenderDocOpen, MF_BYCOMMAND | rdState);
}

// ---- GPU time per pass window ---------------------------------------------
struct GpuTimingWindow {
    HWND window = nullptr;
    HWND text = nullptr;
    HFONT font = nullptr;
    bool english = false;
    // label -> (sum of ms, frames seen) since the last refresh
    std::map<std::string, std::pair<double, int>> sums;
    int frames = 0;
    double frameTotal = 0.0;
};
GpuTimingWindow g_timing;
constexpr UINT_PTR kTimingSampleTimer = 1, kTimingRefreshTimer = 2;

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0)
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

bool SetTimingEnabled(bool enabled) {
    if (State().device == nullptr)
        return false;
    if (IsEmulatedBackend(State().active))
        return d3d9rhi::SetGpuTimingEnabled(State().device, enabled);
    NativeTimer().Enable(State().device, enabled);
    return true;
}

void SampleGpuTimings() {
    std::vector<rhi::GpuTiming> timings;
    if (State().device == nullptr)
        return;
    const bool got = IsEmulatedBackend(State().active) ? d3d9rhi::GetGpuTimings(State().device, &timings)
                                                        : NativeTimer().Latest(&timings);
    if (!got || timings.empty())
        return;
    double total = 0.0;
    for (const rhi::GpuTiming& t : timings) {
        auto& slot = g_timing.sums[t.label];
        slot.first += t.milliseconds;
        slot.second += 1;
        total += t.milliseconds;
    }
    g_timing.frameTotal += total;
    ++g_timing.frames;
}

void RefreshGpuTimingText() {
    const bool en = g_timing.english;
    std::wstring text;
    if (g_timing.frames == 0) {
        text = en ? L"Waiting for frames...\r\n(Timings are measured while the view is being redrawn.)"
                  : L"\u30D5\u30EC\u30FC\u30E0\u5F85\u3061...\r\n(\u753B\u9762\u304C\u518D\u63CF\u753B\u3055\u308C\u3066\u3044\u308B\u9593\u3060\u3051\u8A08\u6E2C\u3057\u307E\u3059)";
    } else {
        std::vector<std::pair<double, std::string>> rows;
        for (const auto& [label, slot] : g_timing.sums)
            rows.emplace_back(slot.first / g_timing.frames, label);
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        const double total = g_timing.frameTotal / g_timing.frames;
        wchar_t line[128];
        std::swprintf(line, 128, en ? L"GPU total %.3f ms / frame  (%d frames)\r\n\r\n"
                                    : L"GPU \u5408\u8A08 %.3f ms / \u30D5\u30EC\u30FC\u30E0  (%d \u30D5\u30EC\u30FC\u30E0)\r\n\r\n",
                      total, g_timing.frames);
        text = line;
        for (const auto& [ms, label] : rows) {
            std::swprintf(line, 128, L"%9.3f ms  %5.1f%%  ", ms, total > 0.0 ? ms * 100.0 / total : 0.0);
            text += line;
            text += Utf8ToWide(label);
            text += L"\r\n";
        }
    }
    SetWindowTextW(g_timing.text, text.c_str());
    g_timing.sums.clear();
    g_timing.frames = 0;
    g_timing.frameTotal = 0.0;
}

LRESULT CALLBACK GpuTimingProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_timing.text = CreateWindowExW(0, L"EDIT", L"",
                                        WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                                            ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
                                        0, 0, 0, 0, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        g_timing.font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0,
                                    CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"MS Gothic");
        SendMessageW(g_timing.text, WM_SETFONT, reinterpret_cast<WPARAM>(g_timing.font), TRUE);
        SetTimer(hwnd, kTimingSampleTimer, 50, nullptr);
        SetTimer(hwnd, kTimingRefreshTimer, 500, nullptr);
        SetTimingEnabled(true);
        RefreshGpuTimingText();
        return 0;
    }
    case WM_SIZE:
        MoveWindow(g_timing.text, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
        return 0;
    case WM_TIMER:
        SampleGpuTimings();
        if (wp == kTimingRefreshTimer)
            RefreshGpuTimingText();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimingSampleTimer);
        KillTimer(hwnd, kTimingRefreshTimer);
        SetTimingEnabled(false);
        if (g_timing.font != nullptr)
            DeleteObject(g_timing.font);
        g_timing = GpuTimingWindow();
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void ShowGpuTimingWindow(HWND owner, bool english) {
    if (g_timing.window != nullptr) {
        ShowWindow(g_timing.window, SW_SHOWNORMAL);
        SetForegroundWindow(g_timing.window);
        return;
    }
    if (State().device == nullptr) {
        MessageBoxW(owner, english ? L"No Direct3D device yet." : L"Direct3D \u30C7\u30D0\u30A4\u30B9\u304C\u307E\u3060\u3042\u308A\u307E\u305B\u3093\u3002",
                    L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc = {sizeof(wc)};
        wc.lpfnWndProc = GpuTimingProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"MikuDanceStudioGpuTiming";
        registered = RegisterClassExW(&wc) != 0;
    }
    g_timing.english = english;
    g_timing.window = CreateWindowExW(WS_EX_TOOLWINDOW, L"MikuDanceStudioGpuTiming",
                                      english ? L"GPU time per pass" : L"\u30D1\u30B9\u3054\u3068\u306E GPU \u51E6\u7406\u6642\u9593",
                                      WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 640, 420, owner, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
    if (g_timing.window != nullptr)
        ShowWindow(g_timing.window, SW_SHOWNORMAL);
}

HMENU BuildSettingsMenu(bool english) {
    HMENU menu = CreatePopupMenu();
    HMENU msaa = CreatePopupMenu();
    AppendMenuW(msaa, MF_STRING, kSettingsMsaaAuto, english ? L"Automatic (highest)" : L"\u81EA\u52D5 (\u6700\u5927)");
    AppendMenuW(msaa, MF_STRING, kSettingsMsaaAuto + 1, english ? L"Off" : L"\u30AA\u30D5");
    AppendMenuW(msaa, MF_STRING, kSettingsMsaaAuto + 2, L"2x");
    AppendMenuW(msaa, MF_STRING, kSettingsMsaaAuto + 3, L"4x");
    AppendMenuW(msaa, MF_STRING, kSettingsMsaaAuto + 4, L"8x");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(msaa),
                english ? L"Anti-aliasing(&A)" : L"\u30A2\u30F3\u30C1\u30A8\u30A4\u30EA\u30A2\u30B9(&A)");
    AppendMenuW(menu, MF_STRING, kSettingsVSync, english ? L"Vertical sync(&V)" : L"\u5782\u76F4\u540C\u671F(&V)");
    HMENU output = CreatePopupMenu();
    AppendMenuW(output, MF_STRING, kSettingsOutput8, english ? L"8-bit (standard)" : L"8bit (\u6A19\u6E96)");
    AppendMenuW(output, MF_STRING, kSettingsOutput8 + 1, L"10bit");
    AppendMenuW(output, MF_STRING, kSettingsOutputHdr, L"HDR (scRGB)");
    AppendMenuW(output, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(output, MF_STRING, kSettingsNits100, english ? L"HDR white: 100 nits" : L"HDR \u306E\u767D: 100 nits");
    AppendMenuW(output, MF_STRING, kSettingsNits100 + 1, english ? L"HDR white: 200 nits" : L"HDR \u306E\u767D: 200 nits");
    AppendMenuW(output, MF_STRING, kSettingsNits300, english ? L"HDR white: 300 nits" : L"HDR \u306E\u767D: 300 nits");
    AppendMenuW(output, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(output, MF_STRING, kSettingsTonemapNone,
                english ? L"Tone mapping: off" : L"\u30C8\u30FC\u30F3\u30DE\u30C3\u30D7: \u306A\u3057");
    AppendMenuW(output, MF_STRING, kSettingsTonemapNone + 1,
                english ? L"Tone mapping: soft (compress highlights)"
                        : L"\u30C8\u30FC\u30F3\u30DE\u30C3\u30D7: \u30BD\u30D5\u30C8 (\u9AD8\u8F1D\u5EA6\u3092\u5727\u7E2E)");
    AppendMenuW(output, MF_STRING, kSettingsTonemapAces,
                english ? L"Tone mapping: ACES filmic" : L"\u30C8\u30FC\u30F3\u30DE\u30C3\u30D7: ACES");
    AppendMenuW(output, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(output, MF_STRING, kSettingsSaveExr,
                english ? L"Save the screen as HDR (EXR)..." : L"\u753B\u9762\u3092 HDR (EXR) \u3067\u4FDD\u5B58...");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(output),
                english ? L"Output format (DX11/DX12)(&O)" : L"\u51FA\u529B\u5F62\u5F0F (DX11/DX12)(&O)");
    HMENU fps = CreatePopupMenu();
    AppendMenuW(fps, MF_STRING, kSettingsFpsNone, english ? L"None" : L"\u306A\u3057");
    AppendMenuW(fps, MF_STRING, kSettingsFpsNone + 1, L"30 fps");
    AppendMenuW(fps, MF_STRING, kSettingsFpsNone + 2, L"60 fps");
    AppendMenuW(fps, MF_STRING, kSettingsFpsNone + 3, L"120 fps");
    AppendMenuW(fps, MF_STRING, kSettingsFpsNone + 4, L"144 fps");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fps),
                english ? L"Frame rate limit(&F)" : L"\u30D5\u30EC\u30FC\u30E0\u30EC\u30FC\u30C8\u4E0A\u9650(&F)");
    HMENU dpi = CreatePopupMenu();
    AppendMenuW(dpi, MF_STRING, kSettingsDpiFirst, english ? L"Enlarged by Windows (same as MMD)" : L"Windows \u306E\u62E1\u5927\u8868\u793A (MMD \u3068\u540C\u3058)");
    AppendMenuW(dpi, MF_STRING, kSettingsDpiFirst + 1,
                english ? L"Enlarged, sharp text" : L"\u62E1\u5927\u3057\u3066\u6587\u5B57\u3092\u304F\u3063\u304D\u308A");
    AppendMenuW(dpi, MF_STRING, kSettingsDpiLast,
                english ? L"Not enlarged (sharp viewport, small text)" : L"\u62E1\u5927\u3057\u306A\u3044 (\u63CF\u753B\u306F\u6700\u3082\u9BAE\u660E\u3001\u6587\u5B57\u306F\u5C0F\u3055\u3044)");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(dpi),
                english ? L"High-DPI display(&H)" : L"\u9AD8DPI\u8868\u793A(&H)");
    AppendMenuW(menu, MF_STRING, kSettingsMmdTitle,
                english ? L"Window title \"MikuMikuDance\" (for external tools)(&T)"
                        : L"\u30BF\u30A4\u30C8\u30EB\u3092 MikuMikuDance \u306B\u3059\u308B (\u5916\u90E8\u30C4\u30FC\u30EB\u7528)(&T)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettingsShaderCache,
                english ? L"Use shader cache(&S)" : L"\u30B7\u30A7\u30FC\u30C0\u30AD\u30E3\u30C3\u30B7\u30E5\u3092\u4F7F\u3046(&S)");
    AppendMenuW(menu, MF_STRING, kSettingsClearShaderCache,
                english ? L"Clear shader cache(&C)" : L"\u30B7\u30A7\u30FC\u30C0\u30AD\u30E3\u30C3\u30B7\u30E5\u3092\u524A\u9664(&C)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettingsLog,
                english ? L"Write diagnostic log(&L)" : L"\u4E0D\u5177\u5408\u8ABF\u67FB\u7528\u30ED\u30B0\u3092\u51FA\u529B(&L)");
    AppendMenuW(menu, MF_STRING, kSettingsDebugLayer,
                english ? L"DirectX validation layer (slow)(&D)" : L"DirectX \u691C\u8A3C\u30EC\u30A4\u30E4\u30FC (\u91CD\u3044)(&D)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettingsRenderDocLoad,
                english ? L"Load RenderDoc at start-up" : L"RenderDoc \u3092\u8D77\u52D5\u6642\u306B\u8AAD\u307F\u8FBC\u3080");
    AppendMenuW(menu, MF_STRING, kSettingsRenderDocCapture,
                english ? L"Capture a frame with RenderDoc" : L"RenderDoc \u3067 1 \u30D5\u30EC\u30FC\u30E0\u53D6\u308A\u8FBC\u3080");
    AppendMenuW(menu, MF_STRING, kSettingsRenderDocOpen,
                english ? L"Open the latest capture in RenderDoc" : L"\u6700\u65B0\u306E\u53D6\u308A\u8FBC\u307F\u3092 RenderDoc \u3067\u958B\u304F");
    AppendMenuW(menu, MF_STRING, kSettingsTessellation,
                english ? L"Tessellation of the selected model(&T)..." : L"\u9078\u629E\u30E2\u30C7\u30EB\u306E\u30C6\u30C3\u30BB\u30EC\u30FC\u30B7\u30E7\u30F3(&T)...");
    AppendMenuW(menu, MF_STRING, kSettingsSmoothOutline,
                english ? L"Outline without gaps (smoothed normals)(&E)" : L"\u8F2A\u90ED\u7DDA\u306E\u9014\u5207\u308C\u3092\u9632\u3050 (\u5E73\u6ED1\u6CD5\u7DDA)(&E)");
    AppendMenuW(menu, MF_STRING, kSettingsGpuSkinning,
                english ? L"Skin models on the GPU (DX11/DX12)(&U)" : L"\u30E2\u30C7\u30EB\u306E\u5909\u5F62\u3092 GPU \u3067\u8A08\u7B97 (DX11/DX12)(&U)");
    AppendMenuW(menu, MF_STRING, kSettingsSceneOrder,
                english ? L"Draw order of models and accessories(&M)..." : L"\u30E2\u30C7\u30EB\u30FB\u30A2\u30AF\u30BB\u30B5\u30EA\u306E\u63CF\u753B\u9806(&M)...");
    AppendMenuW(menu, MF_STRING, kSettingsParticleGuard,
                english ? L"Keep particles out of other effects' targets(&K)" : L"\u9023\u51E7\u3092\u9632\u3050(&K)");
    AppendMenuW(menu, MF_STRING, kSettingsDrawOrder,
                english ? L"Transparent draw order of the selected model(&P)..." : L"\u9078\u629E\u30E2\u30C7\u30EB\u306E\u900F\u660E\u6750\u8CEA\u306E\u63CF\u753B\u9806(&P)...");
    AppendMenuW(menu, MF_STRING, kSettingsGpuTiming,
                english ? L"GPU time per pass(&G)..." : L"\u30D1\u30B9\u3054\u3068\u306E GPU \u51E6\u7406\u6642\u9593(&G)...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kSettingsInfo,
                english ? L"Render information(&I)..." : L"\u63CF\u753B\u60C5\u5831(&I)...");
    CheckSettingsItems(menu);
    return menu;
}

bool EnglishMenu(HMENU file) {
    wchar_t first[64] = {};
    GetMenuStringW(file, 0, first, 64, MF_BYPOSITION);
    return first[0] < 0x80; // "new(&N)" vs "\u65B0\u898F(&N)"
}

} // namespace

void InstallRenderBackendMenu(HWND hwnd) {
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    if (file == nullptr || GetMenuState(file, kRendererMenuDx9, MF_BYCOMMAND) != static_cast<UINT>(-1))
        return;
    const bool english = EnglishMenu(file);
    HMENU sub = CreatePopupMenu();
    AppendMenuW(sub, MF_STRING, kRendererMenuDx9, L"DirectX 9");
    AppendMenuW(sub, MF_STRING, kRendererMenuDx11, L"DirectX 11");
    AppendMenuW(sub, MF_STRING, kRendererMenuDx12, L"DirectX 12");
    CheckRendererItem(sub, ConfiguredRenderBackend());
    // Before the separator that precedes Exit, so the positions of every
    // original item stay as the ported code expects.
    const int count = GetMenuItemCount(file);
    const UINT at = count >= 2 ? static_cast<UINT>(count - 2) : 0;
    InsertMenuW(file, at, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
    InsertMenuW(file, at + 1, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(sub),
                english ? L"renderer(&R)" : L"\u63CF\u753BAPI(&R)"); // "Byouga API"
    InsertMenuW(file, at + 2, MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(BuildGpuMenu(english)), L"GPU(&G)");
    InsertMenuW(file, at + 3, MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(BuildSettingsMenu(english)),
                english ? L"Render settings(&V)" : L"\u63CF\u753B\u8A2D\u5B9A(&V)");
    DrawMenuBar(hwnd);
}

namespace {

bool WriteRendererSetting(HWND hwnd, const char* key, const char* value) {
    char path[MAX_PATH];
    char dir[MAX_PATH];
    ExeDirectory(dir, MAX_PATH);
    if (strcat_s(dir, MAX_PATH, "Data") == 0)
        CreateDirectoryA(dir, nullptr); // no-op when it exists
    if (!IniPath(path, MAX_PATH) || !WritePrivateProfileStringA("Renderer", key, value, path)) {
        MessageBoxW(hwnd, L"Data\\Renderer.ini \u306B\u66F8\u304D\u8FBC\u3081\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
                    L"MikuDanceStudio", MB_OK | MB_ICONWARNING); // "...could not be written."
        return false;
    }
    return true;
}

// d3d9.dll beside the application (a plug-in loader or wrapper) instead of the
// one from Windows; "" when there is none.  DX11 / DX12 never call it.
std::wstring LocalD3D9() {
    HMODULE module = GetModuleHandleW(L"d3d9.dll");
    wchar_t path[MAX_PATH] = {}, system[MAX_PATH] = {};
    if (module == nullptr || GetModuleFileNameW(module, path, MAX_PATH) == 0 ||
        GetWindowsDirectoryW(system, MAX_PATH) == 0 || _wcsnicmp(path, system, wcslen(system)) == 0)
        return std::wstring();
    return path;
}

void OfferRestart(HWND hwnd, bool english, bool gpu) {
    std::wstring text;
    if (english) {
        text = gpu ? L"The GPU will change after a restart.\nRestart now?"
                   : L"The renderer will change after a restart.\nRestart now?";
    } else {
        // "<GPU / The renderer> changes after a restart. Restart now?"
        text = std::wstring(gpu ? L"GPU" : L"\u63CF\u753BAPI") +
               L"\u306F\u518D\u8D77\u52D5\u5F8C\u306B\u5207\u308A\u66FF\u308F\u308A"
               L"\u307E\u3059\u3002\n\u4ECA\u3059\u3050\u518D\u8D77\u52D5\u3057\u307E\u3059\u304B\uFF1F";
    }
    const char* variable = gpu ? "MIKUDANCESTUDIO_GPU" : "MIKUDANCESTUDIO_RENDERER";
    char env[8] = {};
    if (GetEnvironmentVariableA(variable, env, sizeof(env)) > 0) {
        const std::wstring name = gpu ? L"MIKUDANCESTUDIO_GPU" : L"MIKUDANCESTUDIO_RENDERER";
        text += english ? L"\n\n(" + name + L" is set and takes precedence.)"
                        : L"\n\n(\u74B0\u5883\u5909\u6570 " + name + L" \u304C\u512A\u5148\u3055\u308C\u307E\u3059\u3002)";
    }
    if (!gpu && ConfiguredRenderBackend() != RenderBackend::D3D9 && !LocalD3D9().empty())
        text += english ? L"\n\nPlug-ins that work through d3d9.dll in this folder are not active with DX11 / DX12. "
                          L"Choose DirectX 9 to use them."
                        : L"\n\n\u3053\u306E\u30D5\u30A9\u30EB\u30C0\u30FC\u306E d3d9.dll \u3092\u4F7F\u3046\u30D7\u30E9\u30B0\u30A4\u30F3\u306F DX11 / DX12 \u3067\u306F\u50CD\u304D\u307E\u305B\u3093\u3002"
                          L"\u4F7F\u3046\u3068\u304D\u306F DirectX 9 \u3092\u9078\u3093\u3067\u304F\u3060\u3055\u3044\u3002";
    if (MessageBoxW(hwnd, text.c_str(), L"MikuDanceStudio", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    State().restartOnExit = true;
    // WM_CLOSE runs the usual save prompt; if the user cancels it the
    // window survives and no restart happens.
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    if (IsWindow(hwnd))
        State().restartOnExit = false;
}

HMENU FindSubMenuWith(HWND hwnd, unsigned id) {
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    if (file == nullptr)
        return nullptr;
    for (int i = 0, n = GetMenuItemCount(file); i < n; ++i) {
        HMENU sub = GetSubMenu(file, i);
        if (sub != nullptr && GetMenuState(sub, id, MF_BYCOMMAND) != static_cast<UINT>(-1))
            return sub;
    }
    return nullptr;
}

bool HandleGpuCommand(HWND hwnd, unsigned id) {
    std::string value;
    if (id == kGpuMenuAuto)
        value = "auto";
    else if (id == kGpuMenuHighPerformance)
        value = "high";
    else if (id == kGpuMenuPowerSaving)
        value = "low";
    else if (id >= kGpuMenuAdapterFirst && id - kGpuMenuAdapterFirst < MenuAdapters().size())
        value = MenuAdapters()[id - kGpuMenuAdapterFirst];
    else
        return false;
    if (!WriteRendererSetting(hwnd, "Gpu", value.c_str()))
        return true;
    if (HMENU sub = FindSubMenuWith(hwnd, kGpuMenuAuto))
        CheckGpuItem(sub, value);
    if (_stricmp(value.c_str(), State().startupGpu.c_str()) == 0)
        return true; // already running with it
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    OfferRestart(hwnd, file != nullptr && EnglishMenu(file), true);
    return true;
}

std::wstring RenderInformation(bool english) {
    auto& s = State();
    std::wstring text;
    wchar_t line[512];
    swprintf_s(line, L"%s: %hs\n", english ? L"Renderer" : L"\u63CF\u753BAPI", RenderBackendName(s.active));
    text += line;
    if (s.fallbackReason[0] != '\0') {
        swprintf_s(line, L"  (%hs)\n", s.fallbackReason);
        text += line;
    }
    swprintf_s(line, L"GPU: %s\n", s.gpuName[0] != L'\0' ? s.gpuName : L"-");
    text += line;
    if (const std::wstring local = LocalD3D9(); !local.empty()) {
        const bool used = !IsEmulatedBackend(s.active);
        text += L"d3d9.dll: " + local + L"\n  (" +
                (used ? (english ? L"in use" : L"\u4F7F\u7528\u4E2D")
                      : (english ? L"not used by DX11 / DX12" : L"DX11 / DX12 \u3067\u306F\u4F7F\u308F\u308C\u307E\u305B\u3093")) +
                L")\n";
    }
    rhi::Device* rhiDevice = s.device != nullptr ? d3d9rhi::GetRhiDevice(s.device) : nullptr;
    if (rhiDevice != nullptr) {
        const std::uint32_t sm = rhiDevice->MaxShaderModel();
        swprintf_s(line, L"%s: %hs, Shader Model %u.%u\n", english ? L"Device" : L"\u30C7\u30D0\u30A4\u30B9",
                   rhiDevice->Description(), sm >> 4, sm & 0xF);
        text += line;
        std::string dxcError;
        const bool dxc = rhi::DxcAvailable(&dxcError);
        if (rhiDevice->GetBackend() == rhi::Backend::D3D12) {
            swprintf_s(line, L"%s: %s\n", english ? L"SM6 effects" : L"SM6 \u30A8\u30D5\u30A7\u30AF\u30C8",
                       dxc && sm >= 0x60 ? (english ? L"available" : L"\u4F7F\u7528\u53EF")
                                         : (english ? L"unavailable" : L"\u4F7F\u7528\u4E0D\u53EF"));
            text += line;
            if (!dxc) {
                swprintf_s(line, L"  (%hs)\n", dxcError.c_str());
                text += line;
            }
        }
        swprintf_s(line, L"%s: %s\n", english ? L"SM5 effects" : L"SM5 \u30A8\u30D5\u30A7\u30AF\u30C8",
                   english ? L"available" : L"\u4F7F\u7528\u53EF");
        text += line;
    } else {
        swprintf_s(line, L"%s: %s\n", english ? L"SM5 / SM6 effects" : L"SM5 / SM6 \u30A8\u30D5\u30A7\u30AF\u30C8",
                   english ? L"DX11 / DX12 only" : L"DX11 / DX12 \u3067\u306E\u307F\u4F7F\u7528\u53EF");
        text += line;
    }
    if (s.device != nullptr) {
        IDirect3DSurface9* back = nullptr;
        D3DSURFACE_DESC desc{};
        if (SUCCEEDED(s.device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back != nullptr) {
            back->GetDesc(&desc);
            back->Release();
            if (desc.MultiSampleType == D3DMULTISAMPLE_NONE)
                swprintf_s(line, L"%s: %s\n", english ? L"Anti-aliasing" : L"\u30A2\u30F3\u30C1\u30A8\u30A4\u30EA\u30A2\u30B9",
                           english ? L"off" : L"\u30AA\u30D5");
            else
                swprintf_s(line, L"%s: %ux\n", english ? L"Anti-aliasing" : L"\u30A2\u30F3\u30C1\u30A8\u30A4\u30EA\u30A2\u30B9",
                           static_cast<unsigned>(desc.MultiSampleType));
            text += line;
        }
    }
    const RenderSettings& r = Settings();
    swprintf_s(line, L"%s: %s\n", english ? L"Output" : L"\u51FA\u529B\u5F62\u5F0F",
               r.output == 16 ? L"HDR (scRGB)" : r.output == 10 ? L"10bit" : L"8bit");
    text += line;
    swprintf_s(line, L"%s: %s\n", english ? L"Vertical sync" : L"\u5782\u76F4\u540C\u671F",
               r.vsync ? L"ON" : L"OFF");
    text += line;
    if (r.frameLimit > 0)
        swprintf_s(line, L"%s: %d fps\n", english ? L"Frame rate limit" : L"\u30D5\u30EC\u30FC\u30E0\u30EC\u30FC\u30C8\u4E0A\u9650", r.frameLimit);
    else
        swprintf_s(line, L"%s: %s\n", english ? L"Frame rate limit" : L"\u30D5\u30EC\u30FC\u30E0\u30EC\u30FC\u30C8\u4E0A\u9650",
                   english ? L"none" : L"\u306A\u3057");
    text += line;
    char cacheFlag[4] = {};
    const bool cacheOn = !(GetEnvironmentVariableA("MIKUDANCESTUDIO_SHADER_CACHE", cacheFlag, sizeof(cacheFlag)) > 0 &&
                           cacheFlag[0] == '0');
    swprintf_s(line, L"%s: %s\n  %s\n", english ? L"Shader cache" : L"\u30B7\u30A7\u30FC\u30C0\u30AD\u30E3\u30C3\u30B7\u30E5",
               cacheOn ? L"ON" : L"OFF", ShaderCacheDirectory().c_str());
    text += line;
    text += load_times::Text(load_times::g_load, false, english);
    text += load_times::Text(load_times::g_save, true, english);
    return text;
}

// Items that only take effect at the next start ask to restart.
void OfferSettingsRestart(HWND hwnd, bool english) {
    const wchar_t* text = english ? L"This setting takes effect after a restart.\nRestart now?"
                                  : L"\u3053\u306E\u8A2D\u5B9A\u306F\u518D\u8D77\u52D5\u5F8C\u306B\u53CD\u6620\u3055\u308C\u307E\u3059\u3002\n\u4ECA\u3059\u3050\u518D\u8D77\u52D5\u3057\u307E\u3059\u304B\uFF1F";
    if (MessageBoxW(hwnd, text, L"MikuDanceStudio", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    State().restartOnExit = true;
    SendMessageW(hwnd, WM_CLOSE, 0, 0);
    if (IsWindow(hwnd))
        State().restartOnExit = false;
}

// ---- OpenEXR (scanline, uncompressed, half RGBA) ----------------------------
std::uint16_t ExrHalf(float f) {
    std::uint32_t bits;
    std::memcpy(&bits, &f, 4);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (((bits >> 23) & 0xFFu) == 0xFFu)
        return static_cast<std::uint16_t>(sign | 0x7C00u | (mantissa ? 0x200u : 0u)); // inf / nan
    if (exponent >= 31)
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    if (exponent <= 0) {
        if (exponent < -10)
            return static_cast<std::uint16_t>(sign);
        mantissa |= 0x800000u;
        return static_cast<std::uint16_t>(sign | (mantissa >> (14 - exponent)));
    }
    return static_cast<std::uint16_t>(sign | (exponent << 10) | (mantissa >> 13));
}

bool WriteExr(const wchar_t* path, const std::vector<float>& rgba, std::uint32_t width,
              std::uint32_t height) {
    std::vector<std::uint8_t> out;
    const auto put = [&out](const void* data, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(data);
        out.insert(out.end(), p, p + size);
    };
    const auto u32 = [&put](std::uint32_t v) { put(&v, 4); };
    const auto attribute = [&](const char* name, const char* type, std::uint32_t size) {
        put(name, std::strlen(name) + 1);
        put(type, std::strlen(type) + 1);
        u32(size);
    };
    u32(20000630u); // magic
    u32(2u);        // version 2, scanline
    // channels: A, B, G, R (alphabetical), HALF, linear
    attribute("channels", "chlist", 4 * (2 + 16) + 1);
    for (const char* c : {"A", "B", "G", "R"}) {
        put(c, 2);
        u32(1);                          // HALF
        const std::uint8_t pLinear[4] = {0, 0, 0, 0};
        put(pLinear, 4);
        u32(1);                          // xSampling
        u32(1);                          // ySampling
    }
    out.push_back(0);
    attribute("compression", "compression", 1);
    out.push_back(0); // NO_COMPRESSION
    const std::int32_t box[4] = {0, 0, static_cast<std::int32_t>(width) - 1, static_cast<std::int32_t>(height) - 1};
    attribute("dataWindow", "box2i", 16);
    put(box, 16);
    attribute("displayWindow", "box2i", 16);
    put(box, 16);
    attribute("lineOrder", "lineOrder", 1);
    out.push_back(0); // INCREASING_Y
    const float one = 1.0f, zero[2] = {0, 0};
    attribute("pixelAspectRatio", "float", 4);
    put(&one, 4);
    attribute("screenWindowCenter", "v2f", 8);
    put(zero, 8);
    attribute("screenWindowWidth", "float", 4);
    put(&one, 4);
    out.push_back(0); // end of header
    const std::uint32_t lineBytes = width * 4 * 2;
    std::uint64_t offset = out.size() + static_cast<std::uint64_t>(height) * 8;
    for (std::uint32_t y = 0; y < height; ++y) {
        put(&offset, 8);
        offset += 8 + lineBytes;
    }
    std::vector<std::uint16_t> line(static_cast<std::size_t>(width) * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        const float* row = &rgba[static_cast<std::size_t>(y) * width * 4];
        static const int kOrder[4] = {3, 2, 1, 0}; // A B G R from RGBA
        for (int c = 0; c < 4; ++c)
            for (std::uint32_t x = 0; x < width; ++x)
                line[static_cast<std::size_t>(c) * width + x] = ExrHalf(row[x * 4 + kOrder[c]]);
        const std::int32_t yy = static_cast<std::int32_t>(y);
        put(&yy, 4);
        u32(lineBytes);
        put(line.data(), lineBytes);
    }
    FILE* file = _wfopen(path, L"wb");
    if (file == nullptr)
        return false;
    const bool ok = std::fwrite(out.data(), 1, out.size(), file) == out.size();
    return std::fclose(file) == 0 && ok;
}

void SaveScreenExr(HWND hwnd, bool english) {
    std::vector<float> rgba;
    std::uint32_t width = 0, height = 0;
    if (State().device == nullptr || !IsEmulatedBackend(State().active) ||
        !d3d9rhi::CaptureBackBuffer(State().device, &rgba, &width, &height)) {
        MessageBoxW(hwnd, english ? L"The screen can be saved as EXR with DX11 / DX12 only."
                                  : L"EXR \u3067\u306E\u4FDD\u5B58\u306F DX11 / DX12 \u306E\u3068\u304D\u3060\u3051\u3067\u304D\u307E\u3059\u3002",
                    L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
        return;
    }
    wchar_t directory[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, directory, MAX_PATH);
    if (wchar_t* slash = wcsrchr(directory, L'\\'))
        slash[1] = L'\0';
    std::wstring path = directory;
    path += L"Data";
    CreateDirectoryW(path.c_str(), nullptr);
    path += L"\\Captures";
    CreateDirectoryW(path.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf_s(name, L"\\MikuDanceStudio_%04u%02u%02u_%02u%02u%02u.exr", t.wYear, t.wMonth, t.wDay,
               t.wHour, t.wMinute, t.wSecond);
    path += name;
    if (!WriteExr(path.c_str(), rgba, width, height)) {
        MessageBoxW(hwnd, (std::wstring(english ? L"Could not write " : L"\u66F8\u304D\u8FBC\u3081\u307E\u305B\u3093\u3067\u3057\u305F: ") + path).c_str(),
                    L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
        return;
    }
    MessageBoxW(hwnd, (std::wstring(english ? L"Saved:\n" : L"\u4FDD\u5B58\u3057\u307E\u3057\u305F:\n") + path).c_str(),
                L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
}

bool HandleSettingsCommand(HWND hwnd, unsigned id) {
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    const bool english = file != nullptr && EnglishMenu(file);
    RenderSettings& r = Settings();
    bool restart = false;
    char value[16];
    if (id >= kSettingsMsaaAuto && id <= kSettingsMsaa8x) {
        r.msaa = kMsaaChoices[id - kSettingsMsaaAuto].value;
        if (r.msaa < 0)
            strcpy_s(value, "auto");
        else
            std::snprintf(value, sizeof(value), "%d", r.msaa);
        if (!WriteRendererSetting(hwnd, "MSAA", value))
            return true;
        restart = true;
    } else if (id == kSettingsVSync) {
        r.vsync = !r.vsync;
        if (!WriteRendererSetting(hwnd, "VSync", r.vsync ? "1" : "0"))
            return true;
        restart = true;
    } else if (id >= kSettingsFpsNone && id <= kSettingsFps144) {
        r.frameLimit = kFpsChoices[id - kSettingsFpsNone]; // takes effect at once
        std::snprintf(value, sizeof(value), "%d", r.frameLimit);
        if (!WriteRendererSetting(hwnd, "FrameLimit", value))
            return true;
    } else if (id == kSettingsShaderCache) {
        r.shaderCache = !r.shaderCache;
        if (!WriteRendererSetting(hwnd, "ShaderCache", r.shaderCache ? "1" : "0"))
            return true;
        restart = true;
    } else if (id == kSettingsClearShaderCache) {
        const int removed = ClearShaderCache();
        wchar_t text[160];
        swprintf_s(text, english ? L"Deleted %d cached shader files." : L"\u30B7\u30A7\u30FC\u30C0\u30AD\u30E3\u30C3\u30B7\u30E5\u3092 %d \u500B\u524A\u9664\u3057\u307E\u3057\u305F\u3002",
                   removed);
        MessageBoxW(hwnd, text, L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
        return true;
    } else if (id == kSettingsLog) {
        r.log = !r.log;
        if (!WriteRendererSetting(hwnd, "Log", r.log ? "1" : "0"))
            return true;
        restart = true;
    } else if (id == kSettingsDebugLayer) {
        r.debug = !r.debug;
        if (!WriteRendererSetting(hwnd, "Debug", r.debug ? "1" : "0"))
            return true;
        restart = true;
    } else if (id >= kSettingsOutput8 && id <= kSettingsOutputHdr) {
        const int outputs[3] = {8, 10, 16};
        r.output = outputs[id - kSettingsOutput8];
        if (!WriteRendererSetting(hwnd, "Output", r.output == 16 ? "hdr" : r.output == 10 ? "10" : "8"))
            return true;
        restart = true;
    } else if (id >= kSettingsNits100 && id <= kSettingsNits300) {
        const int nits[3] = {100, 200, 300};
        r.hdrNits = nits[id - kSettingsNits100];
        std::snprintf(value, sizeof(value), "%d", r.hdrNits);
        if (!WriteRendererSetting(hwnd, "HdrNits", value))
            return true;
        restart = r.output == 16;
    } else if (id >= kSettingsTonemapNone && id <= kSettingsTonemapAces) {
        static const char* const kTonemaps[3] = {"none", "soft", "aces"};
        r.tonemap = static_cast<int>(id - kSettingsTonemapNone);
        if (!WriteRendererSetting(hwnd, "Tonemap", kTonemaps[r.tonemap]))
            return true;
        restart = r.output != 8;
    } else if (id >= kSettingsDpiFirst && id <= kSettingsDpiLast) {
        r.dpi = static_cast<int>(id - kSettingsDpiFirst);
        std::snprintf(value, sizeof(value), "%d", r.dpi);
        if (!WriteRendererSetting(hwnd, "Dpi", value))
            return true;
        restart = true;
    } else if (id == kSettingsMmdTitle) {
        const std::wstring before = AppTitleName();
        r.mmdTitle = !r.mmdTitle;
        if (!WriteRendererSetting(hwnd, "MmdTitle", r.mmdTitle ? "1" : "0"))
            return true;
        wchar_t title[0x200] = {};
        GetWindowTextW(hwnd, title, 0x200);
        if (before.compare(0, before.size(), title, (std::min)(before.size(), wcslen(title))) == 0)
            SetWindowTextW(hwnd, (AppTitleName() + std::wstring(title + before.size())).c_str());
    } else if (id == kSettingsParticleGuard) {
        r.particleGuard = !r.particleGuard;
        if (!WriteRendererSetting(hwnd, "ParticleGuard", r.particleGuard ? "1" : "0"))
            return true;
    } else if (id == kSettingsSmoothOutline) {
        r.smoothOutline = !r.smoothOutline;
        if (!WriteRendererSetting(hwnd, "SmoothOutline", r.smoothOutline ? "1" : "0"))
            return true;
    } else if (id == kSettingsGpuSkinning) {
        r.gpuSkinning = !r.gpuSkinning;
        if (!WriteRendererSetting(hwnd, "GpuSkinning", r.gpuSkinning ? "1" : "0"))
            return true;
    } else if (id == kSettingsSaveExr) {
        SaveScreenExr(hwnd, english);
        return true;
    } else if (id == kSettingsRenderDocLoad) {
        r.renderDoc = !r.renderDoc;
        if (!WriteRendererSetting(hwnd, "RenderDoc", r.renderDoc ? "1" : "0"))
            return true;
        restart = r.renderDoc && g_renderDoc == nullptr;
    } else if (id == kSettingsRenderDocCapture) {
        if (g_renderDoc == nullptr)
            return true;
        if (State().active == RenderBackend::D3D9 || State().active == RenderBackend::D3D9On12) {
            MessageBoxW(hwnd, english ? L"RenderDoc captures DX11 / DX12 only (native renderer)."
                                      : L"RenderDoc \u3067\u53D6\u308A\u8FBC\u3081\u308B\u306E\u306F DX11 / DX12 \u306E\u3068\u304D\u3060\u3051\u3067\u3059\u3002",
                        L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
            return true;
        }
        g_renderDoc->TriggerCapture();
        InvalidateRect(hwnd, nullptr, FALSE); // make sure a frame is drawn
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        return true;
    } else if (id == kSettingsRenderDocOpen) {
        if (g_renderDoc == nullptr)
            return true;
        const std::uint32_t count = g_renderDoc->GetNumCaptures();
        if (count == 0) {
            MessageBoxW(hwnd, english ? L"No frame has been captured yet."
                                      : L"\u307E\u3060\u53D6\u308A\u8FBC\u3093\u3060\u30D5\u30EC\u30FC\u30E0\u304C\u3042\u308A\u307E\u305B\u3093\u3002",
                        L"MikuDanceStudio", MB_OK | MB_ICONINFORMATION);
            return true;
        }
        char path[MAX_PATH * 2] = {};
        std::uint32_t length = sizeof(path);
        std::uint64_t stamp = 0;
        if (g_renderDoc->GetCapture(count - 1, path, &length, &stamp) != 0) {
            std::string cmdline = std::string("\"") + path + "\"";
            g_renderDoc->LaunchReplayUI(1, cmdline.c_str());
        }
        return true;
    } else if (id == kSettingsGpuTiming) {
        ShowGpuTimingWindow(hwnd, english);
        return true;
    } else if (id == kSettingsInfo) {
        MessageBoxW(hwnd, RenderInformation(english).c_str(),
                    english ? L"Render information" : L"\u63CF\u753B\u60C5\u5831", MB_OK | MB_ICONINFORMATION);
        return true;
    } else {
        return false;
    }
    if (HMENU sub = FindSubMenuWith(hwnd, kSettingsVSync))
        CheckSettingsItems(sub);
    if (restart)
        OfferSettingsRestart(hwnd, english);
    return true;
}

} // namespace

const wchar_t* AppTitleName() {
    return Settings().mmdTitle ? L"MikuMikuDance" : L"MikuDanceStudio DirectX Extensions";
}

bool WriteExrFile(const wchar_t* path, const std::vector<float>& rgba, std::uint32_t width,
                  std::uint32_t height) {
    return WriteExr(path, rgba, width, height);
}

bool HandleRenderBackendCommand(HWND hwnd, unsigned id) {
    if ((id >= kGpuMenuAuto && id <= kGpuMenuPowerSaving) ||
        (id >= kGpuMenuAdapterFirst && id <= kGpuMenuAdapterLast))
        return HandleGpuCommand(hwnd, id);
    if (id >= kSettingsMsaaAuto && id <= kSettingsLast)
        return HandleSettingsCommand(hwnd, id);
    if (id < kRendererMenuDx9 || id > kRendererMenuDx12)
        return false;
    const int index = static_cast<int>(id - kRendererMenuDx9);
    RenderBackend chosen = RenderBackend::D3D9;
    ParseRenderBackend(kIniBackendNames[index], &chosen);
    if (!WriteRendererSetting(hwnd, "Backend", kIniBackendNames[index]))
        return true;
    if (HMENU sub = FindSubMenuWith(hwnd, kRendererMenuDx9))
        CheckRendererItem(sub, chosen);
    if (MenuIndexOf(chosen) == MenuIndexOf(ActiveRenderBackend()))
        return true; // already running on it
    // The device is created once at start-up, so the switch needs a restart.
    HMENU bar = GetMenu(hwnd);
    HMENU file = bar != nullptr ? GetSubMenu(bar, 0) : nullptr;
    OfferRestart(hwnd, file != nullptr && EnglishMenu(file), false);
    return true;
}

void ShutdownRenderBackend() {
    auto& s = State();
    if (g_skinningTrial == kTrialRunning)
        SetTrialMark(false);
    g_skinningTrial = kTrialNone;
    if (s.restartOnExit) {
        s.restartOnExit = false;
        wchar_t exe[MAX_PATH];
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0) {
            std::wstring command = L"\"" + std::wstring(exe) + L"\"";
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
    }
    if (s.d3d12Device != nullptr) {
        s.d3d12Device->Release();
        s.d3d12Device = nullptr;
    }
    if (s.adapter != nullptr) {
        s.adapter->Release();
        s.adapter = nullptr;
    }
    if (s.d3d12Module != nullptr) {
        FreeLibrary(s.d3d12Module);
        s.d3d12Module = nullptr;
    }
}

bool SetRenderBackendSceneOrderAuto(HWND hwnd, bool enabled) {
    Settings().sceneOrderAuto = enabled;
    return WriteRendererSetting(hwnd, "SceneOrderAuto", enabled ? "1" : "0");
}

} // namespace mikudancestudio

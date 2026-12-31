#include "effect_engine.h"

#include <direct.h>
#include <wrl/client.h>
#include <map>
#include <set>
#include <vector>
#include <algorithm>
#include <stdio.h>
#include <stdlib.h>

#include "mme_globals.h"
#include "mme_log.h"
#include "mme_util.h"
#include "sas_interpreter.h"   // [PHASE3 wiring] SasParse/SasUnload/SasGetLog
#include "mikudancestudio/effect/fx_d3dx_effect.hpp" // SM6 effects (DX12)
#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp" // GPU timing pass labels

namespace mme {

namespace {

Microsoft::WRL::ComPtr<ID3DXEffectPool> effectPool;
Microsoft::WRL::ComPtr<IDirect3DSurface9> fallbackTarget;

HRESULT CreateFallbackTarget(IDirect3DDevice9* device)
{
    if (!device)
        return E_FAIL;
    return device->CreateRenderTarget(16, 16, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE,
                                      0, FALSE, fallbackTarget.ReleaseAndGetAddressOf(), nullptr);
}

using EffectCache = std::map<std::string, std::weak_ptr<LoadedEffect>>;
using TextureCache = std::map<TextureFileKey, std::weak_ptr<IDirect3DBaseTexture9>>;

EffectCache& EffectCacheRef()
{
    static EffectCache cache;
    return cache;
}

TextureCache& TextureCacheRef()
{
    static TextureCache cache;
    return cache;
}

std::vector<std::weak_ptr<LoadedEffect>>& EffectInstances()
{
    static std::vector<std::weak_ptr<LoadedEffect>> instances;
    return instances;
}

std::vector<std::shared_ptr<LoadedEffect>> LiveEffects()
{
    std::vector<std::shared_ptr<LoadedEffect>> result;
    // Sources precede their clones, including versions still in use after a reload.
    MmeEngineRetireUnusedEffects();
    for (const auto& weak : EffectInstances())
        if (auto instance = weak.lock())
            result.push_back(std::move(instance));
    return result;
}

class ScopedChdir {
public:
    explicit ScopedChdir(const std::string& path) : previous_(_getcwd(nullptr, 0), &free)
    {
        const auto separator = path.find_last_of("/\\");
        if (previous_ && separator != std::string::npos)
            _chdir(path.substr(0, separator + 1).c_str());
    }

    ~ScopedChdir()
    {
        if (previous_)
            _chdir(previous_.get());
    }

    ScopedChdir(const ScopedChdir&) = delete;
    ScopedChdir& operator=(const ScopedChdir&) = delete;

private:
    std::unique_ptr<char, decltype(&free)> previous_;
};

// Shader compiler flags from d3dx9shader.h.
const unsigned long kD3dxShaderEnableBackwardsCompatibility = 1u << 12; // 0x1000
const unsigned long kD3dxShaderForceVsSoftwareNoOpt = 1u << 6;          // 0x40
const unsigned long kD3dxShaderForcePsSoftwareNoOpt = 1u << 7;          // 0x80

} // namespace

// DXErr descriptions for the HRESULTs returned by the effect and draw paths.
const char* MmeDxErrDescription(unsigned long hr)
{
    switch (hr) {
    case S_OK: return "The function completed successfully";
    case S_FALSE: return "Call successful, but returned FALSE";
    case E_ACCESSDENIED: return "Access is denied";
    case E_OUTOFMEMORY: return "Ran out of memory";
    case E_INVALIDARG: return "An invalid parameter was passed to the returning function";
    case E_NOTIMPL: return "The function called is not supported at this time";
    case E_NOINTERFACE: return "The requested COM interface is not available";
    case E_POINTER: return "Invalid pointer";
    case E_ABORT: return "Operation aborted";
    case E_FAIL: return "An undetermined error occurred";
    case E_UNEXPECTED: return "Catastrophic failure";
    case D3DERR_INVALIDCALL: return "Invalid call";
    case D3DERR_NOTAVAILABLE: return "Not available";
    case D3DERR_OUTOFVIDEOMEMORY: return "Out of video memory";
    case D3DERR_WASSTILLDRAWING: return "Was still drawing";
    case D3DERR_DEVICELOST: return "Device lost";
    case D3DERR_DEVICENOTRESET: return "Device not reset";
    case D3DERR_DEVICEHUNG: return "Hardware adapter reset by OS";
    case D3DERR_DRIVERINTERNALERROR: return "Driver internal error";
    case D3DERR_INVALIDDEVICE: return "Invalid device";
    case D3DERR_NOTFOUND: return "Not found";
    case D3DERR_MOREDATA: return "More data";
    case 0x88760B59: return "Invalid data";
    default: return "n/a";
    }
}

void MmeEngineInit(IDirect3DDevice9* device, bool mipFilterAvailable)
{
    MmeEngineTerm();
    if (device && D3DXCreateEffectPool(&effectPool) == S_OK && CreateFallbackTarget(device) == S_OK)
        g_engineMipFilterOk = mipFilterAvailable;
}

IDirect3DSurface9* MmeEngineFallbackTarget()
{
    return fallbackTarget.Get();
}

void LoadedEffect::ReleaseEffect()
{
    if (sas) {
        SasUnload(sas);
        sas = nullptr;
    }
    if (effect) {
        effect->Release();
        effect = nullptr;
    }
}

LoadedEffect::~LoadedEffect()
{
    if (effect)
        MmeLogWrite(("Unload effect file: " + path + "\n\n").c_str(), 0);
    ReleaseEffect();
}

void MmeEngineTerm()
{
    MmeEngineClearCaches();
    EffectInstances().clear();
    effectPool.Reset();
    fallbackTarget.Reset();
}

void MmeEngineOnLostDevice()
{
    for (const auto& live : LiveEffects()) {
        LoadedEffect& entry = *live;
        if (entry.sas != nullptr) {
            SasReleaseDeviceResources(entry.sas);
        }
        if (entry.effect != nullptr) {
            entry.effect->OnLostDevice();
        }
    }
    MmeEngineClearCaches();
    fallbackTarget.Reset();
}

HRESULT MmeEngineOnResetDevice(IDirect3DDevice9* device)
{
    HRESULT result = S_OK;
    for (const auto& live : LiveEffects()) {
        if (live->effect) {
            HRESULT step = live->effect->OnResetDevice();
            if (step != S_OK)
                result = step;
        }
        if (live->sas && device) {
            HRESULT step = SasRecreateResources(live->sas, device);
            if (step != S_OK)
                result = step;
        }
    }
    const HRESULT target = CreateFallbackTarget(device);
    return FAILED(target) ? target : result;
}

#if defined(_M_X64)
// MikuDanceStudio extension: problems of native (SM4-SM6) effects found while
// they run - e.g. a compute pass whose output texture cannot be written - are
// written to the MME log and shown once (the effect reports each message once).
static void MmeNativeEffectMessage(const wchar_t* effectPath, const char* message)
{
    const std::string path = MmeWideToAnsi(effectPath != nullptr ? effectPath : L"");
    MmeLogWrite(("Effect runtime error: " + path + "\n" + (message != nullptr ? message : "") + "\n\n").c_str(), 0);
    std::wstring text = L"Effect runtime error:\n";
    text += effectPath != nullptr ? effectPath : L"";
    text += L"\n\n";
    if (message != nullptr) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, message, -1, nullptr, 0);
        if (n > 1) {
            std::wstring wide(static_cast<size_t>(n - 1), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, message, -1, &wide[0], n);
            text += wide;
        }
    }
    MessageBoxW(GetActiveWindow(), text.c_str(), L"MMEffect", MB_OK | MB_ICONWARNING);
}
#endif

// Effect -> file name, for MmePassTimingLabel (filled when an effect loads).
static std::map<const ID3DXEffect*, std::string>& MmeEffectFileNames()
{
    static std::map<const ID3DXEffect*, std::string> names;
    return names;
}

std::string MmePassTimingLabel(ID3DXEffect* effect, int passIndex)
{
    std::string label = "effect";
    if (effect == nullptr) {
        return label;
    }
    const auto found = MmeEffectFileNames().find(effect);
    if (found != MmeEffectFileNames().end()) {
        label = found->second;
    }
    D3DXHANDLE technique = effect->GetCurrentTechnique();
    D3DXTECHNIQUE_DESC td = {};
    if (technique != nullptr && SUCCEEDED(effect->GetTechniqueDesc(technique, &td))) {
        label += "  ";
        label += td.Name != nullptr ? td.Name : "?";
        D3DXHANDLE pass = effect->GetPass(technique, static_cast<UINT>(passIndex));
        D3DXPASS_DESC pd = {};
        label += "/";
        label += pass != nullptr && SUCCEEDED(effect->GetPassDesc(pass, &pd)) && pd.Name != nullptr
                     ? pd.Name : "?";
    }
    return label;
}

static std::uint64_t MmeOwnFileStamp(const std::string& path)
{
    HANDLE file = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    FILETIME time{};
    const BOOL valid = GetFileTime(file, nullptr, nullptr, &time);
    CloseHandle(file);
    if (!valid)
        return 0;
    return (std::uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

// Files named by #include "..." / <...> in an effect (relative to the file
// that includes them).  Parsed again only when that file itself changes.
static void MmeCollectIncludes(const std::string& pathAnsi, int depth,
                               std::set<std::string>* seen, std::vector<std::string>* out)
{
    struct Cached { std::uint64_t stamp; std::vector<std::string> includes; };
    static std::map<std::string, Cached> s_cache;
    if (depth > 8 || !seen->insert(pathAnsi).second) {
        return;
    }
    const std::uint64_t stamp = MmeOwnFileStamp(pathAnsi);
    Cached& c = s_cache[pathAnsi];
    if (c.stamp != stamp) {
        c.stamp = stamp;
        c.includes.clear();
        FILE* f = nullptr;
        if (stamp != 0 && fopen_s(&f, pathAnsi.c_str(), "rb") == 0 && f != nullptr) {
            std::string text;
            char buffer[4096];
            size_t n;
            while ((n = fread(buffer, 1, sizeof(buffer), f)) > 0 && text.size() < (8u << 20)) {
                text.append(buffer, n);
            }
            fclose(f);
            const size_t slash = pathAnsi.find_last_of("\\/");
            const std::string dir = slash == std::string::npos ? std::string() : pathAnsi.substr(0, slash + 1);
            size_t pos = 0;
            while ((pos = text.find("#include", pos)) != std::string::npos) {
                pos += 8;
                size_t k = pos;
                while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) {
                    ++k;
                }
                if (k >= text.size() || (text[k] != '"' && text[k] != '<')) {
                    continue;
                }
                const char close = text[k] == '"' ? '"' : '>';
                const size_t end = text.find(close, k + 1);
                if (end == std::string::npos || text.find('\n', k) < end) {
                    continue;
                }
                std::string name = text.substr(k + 1, end - k - 1);
                const bool absolute = name.size() > 1 && (name[1] == ':' || name[0] == '\\' || name[0] == '/');
                c.includes.push_back(absolute ? name : dir + name);
            }
        }
    }
    for (size_t i = 0; i < c.includes.size(); ++i) {
        out->push_back(c.includes[i]);
        MmeCollectIncludes(c.includes[i], depth + 1, seen, out);
    }
}

std::uint64_t MmeEngineQueryFileStamp(const std::string& pathAnsi)
{
    // MikuDanceStudio: the stamp also covers the files the effect #includes,
    // so editing an included .fxsub / .fxh / .hlsli reloads the effect too.
    std::uint64_t stamp = MmeOwnFileStamp(pathAnsi);
    if (stamp == 0) {
        return 0;   // the effect file itself is unreadable
    }
    std::set<std::string> seen;
    std::vector<std::string> includes;
    MmeCollectIncludes(pathAnsi, 0, &seen, &includes);
    for (size_t i = 0; i < includes.size(); ++i) {
        stamp = stamp * 31u ^ MmeOwnFileStamp(includes[i]);
    }
    return stamp != 0 ? stamp : 1;
}

namespace {
bool ParseEffect(LoadedEffect& entry, IDirect3DDevice9* device, EffectViewport viewport)
{
    ScopedChdir directory(entry.path);
    entry.sas = SasParse(entry.effect, entry.path, device, &entry.errorText, viewport);
    if (!entry.sas || SasHadErrors(entry.sas)) {
        if (entry.sas)
            entry.errorText += SasGetLog(entry.sas);
        if (entry.errorText.empty())
            entry.errorText = "Error: failed to parse the effect.\n";
        entry.ReleaseEffect();
        return false;
    }
    const char* log = SasGetLog(entry.sas);
    if (log && *log)
        MmeLogWrite(log, 0);
    return true;
}

void CompileEffect(LoadedEffect& entry, IDirect3DDevice9* device)
{
    D3DXMACRO defines[8] = {{"_INDEX", "PSIZE15"}};
    int defineCount = 1;
    if (g_engineMipFilterOk)
        defines[defineCount++] = {"MME_MIPMAP", ""};
#if defined(_M_X64)
    // MikuDanceStudio extension: derived vertex inputs of the native DX11 /
    // DX12 renderers.  Undefined elsewhere, so effects can test with #ifdef.
    if (mikudancestudio::d3d9rhi::GetRhiDevice(device) != nullptr) {
        static constexpr D3DXMACRO inputs[] = {{"_EDGESCALE", "PSIZE14"},
                                               {"_SMOOTHNORMAL", "NORMAL1"},
                                               {"_PREVPOSITION", "POSITION1"},
                                               {"_BONETANGENT", "TANGENT1"}};
        for (const auto& input : inputs)
            defines[defineCount++] = input;
    }
#endif

    // D3DX9_43 accepts wide paths. The x86 compiler uses the ANSI entry point.
    DWORD flags = sizeof(void*) == 8 ? kD3dxShaderEnableBackwardsCompatibility : 0;
    if (g_debugMode)
        flags |= kD3dxShaderForceVsSoftwareNoOpt | kD3dxShaderForcePsSoftwareNoOpt;

    char absolute[_MAX_PATH];
    const char* path = _fullpath(absolute, entry.path.c_str(), sizeof absolute);
    if (!path)
        path = entry.path.c_str();
    ScopedChdir directory(path);
    Microsoft::WRL::ComPtr<ID3DXBuffer> errors;
#if defined(_M_X64)
    const std::wstring widePath = MmeAnsiToWide(path);
    HRESULT hr;
    if (mikudancestudio::effect::IsShaderModel6EffectFile(widePath.c_str())) {
        // MikuDanceStudio extension: D3DX cannot compile Shader Model 6.  SM6
        // effects get an ID3DXEffect backed by FxEffect (DXC, native DX12).
        mikudancestudio::effect::SetEffectMessageSink(&MmeNativeEffectMessage);
        hr = mikudancestudio::effect::CreateShaderModel6Effect(
            device, widePath.c_str(), defines, &entry.effect, &entry.errorText, effectPool.Get());
    } else {
        hr = D3DXCreateEffectFromFileW(device, widePath.c_str(), defines, nullptr, flags,
                                       effectPool.Get(), &entry.effect, &errors);
    }
#else
    HRESULT hr = D3DXCreateEffectFromFileA(device, path, defines, nullptr, flags,
                                           effectPool.Get(), &entry.effect, &errors);
#endif
    if (FAILED(hr)) {
        if (errors && errors->GetBufferSize() && errors->GetBufferPointer())
            entry.errorText = static_cast<const char*>(errors->GetBufferPointer());
        if (entry.errorText.empty()) {
            const char* description = MmeDxErrDescription(hr);
            char message[128];
            sprintf_s(message, "DirectX Error: %s [%08X]\n", description ? description : "",
                      static_cast<unsigned>(hr));
            entry.errorText = message;
        }
        entry.ReleaseEffect();
    }
#if defined(_M_X64)
    // GPU timing window (DX11/DX12): name the D3D9 shaders of every pass
    // "file.fx  Technique/Pass" so the timing sections show the effect pass.
    if (SUCCEEDED(hr) && entry.effect) {
        const std::string::size_type slash = entry.path.find_last_of("\\/");
        const std::string fileName = slash == std::string::npos ? entry.path : entry.path.substr(slash + 1);
        MmeEffectFileNames()[entry.effect] = fileName;
        D3DXEFFECT_DESC effectDesc = {};
        if (SUCCEEDED(entry.effect->GetDesc(&effectDesc))) {
            for (UINT t = 0; t < effectDesc.Techniques; ++t) {
                D3DXHANDLE technique = entry.effect->GetTechnique(t);
                D3DXTECHNIQUE_DESC techniqueDesc = {};
                if (technique == nullptr || FAILED(entry.effect->GetTechniqueDesc(technique, &techniqueDesc)))
                    continue;
                for (UINT p = 0; p < techniqueDesc.Passes; ++p) {
                    D3DXHANDLE pass = entry.effect->GetPass(technique, p);
                    D3DXPASS_DESC passDesc = {};
                    if (pass == nullptr || FAILED(entry.effect->GetPassDesc(pass, &passDesc)))
                        continue;
                    const std::string label = fileName + "  " +
                                              (techniqueDesc.Name != nullptr ? techniqueDesc.Name : "?") + "/" +
                                              (passDesc.Name != nullptr ? passDesc.Name : "?");
                    if (passDesc.pVertexShaderFunction != nullptr)
                        mikudancestudio::d3d9rhi::RegisterShaderLabel(device, passDesc.pVertexShaderFunction, label.c_str());
                    if (passDesc.pPixelShaderFunction != nullptr)
                        mikudancestudio::d3d9rhi::RegisterShaderLabel(device, passDesc.pPixelShaderFunction, label.c_str());
                }
            }
        }
    }
#endif
}

std::shared_ptr<LoadedEffect> LoadCachedEffectFile(IDirect3DDevice9* device,
                                                  const std::string& path, EffectViewport viewport)
{
    auto& cache = EffectCacheRef();
    const auto stamp = MmeEngineQueryFileStamp(path);
    auto found = cache.find(path);
    if (found != cache.end()) {
        if (auto cached = found->second.lock(); cached && cached->fileStamp == stamp)
            return cached;
    }

    auto entry = std::make_shared<LoadedEffect>();
    entry->path = path;
    entry->fileStamp = stamp;
    if (entry->fileStamp) {
        MmeLogWrite(("Loading effect file: " + path).c_str(), 0);
        CompileEffect(*entry, device);
        if (entry->effect && ParseEffect(*entry, device, viewport))
            EffectInstances().push_back(entry);
    }
    cache[path] = entry;
    return entry;
}
} // namespace

std::shared_ptr<LoadedEffect> MmeEngineLoadEffectFile(IDirect3DDevice9* device,
                                                     const std::string& pathAnsi,
                                                     int materialCount, EffectViewport viewport)
{
    auto loaded = LoadCachedEffectFile(device, pathAnsi, viewport);
    if (!loaded || !loaded->effect) {
        return loaded;
    }
    const auto key = std::make_pair(materialCount, g_skipValidation);
    auto validation = loaded->techniqueValidation.find(key);
    if (validation == loaded->techniqueValidation.end()) {
        validation = loaded->techniqueValidation.emplace(
            key, SasValidateTechniqueSelections(loaded->sas, materialCount)).first;
    }
    if (validation->second.empty()) {
        return loaded;
    }

    // A technique can fail for this material range and still serve other models.
    auto failure = std::make_shared<LoadedEffect>();
    failure->path = pathAnsi;
    failure->fileStamp = loaded->fileStamp;
    failure->errorText = validation->second;
    return failure;
}

std::shared_ptr<LoadedEffect> MmeEngineCreateEffectInstance(
    IDirect3DDevice9* device, const std::shared_ptr<LoadedEffect>& source, EffectViewport viewport)
{
    if (!source || !source->effect) return nullptr;
    if (!source->assigned) {
        source->assigned = true;
        return source;
    }
    auto instance = std::make_shared<LoadedEffect>();
    instance->source = source;
    instance->path = source->path;
    instance->fileStamp = source->fileStamp;
    if (FAILED(source->effect->CloneEffect(device, &instance->effect)) ||
        !instance->effect || !ParseEffect(*instance, device, viewport))
        return nullptr;
    EffectInstances().push_back(instance);
    return instance;
}

void MmeEngineUnloadEffectFile(const std::string& pathAnsi,
                               const std::shared_ptr<LoadedEffect>& expected)
{
    auto& cache = EffectCacheRef();
    auto found = cache.find(pathAnsi);
    if (found != cache.end() && found->second.lock() == expected) {
        cache.erase(found);
    }
}

void MmeEngineRetireUnusedEffects()
{
    auto& cache = EffectCacheRef();
    for (auto it = cache.begin(); it != cache.end();) {
        if (it->second.expired())
            it = cache.erase(it);
        else
            ++it;
    }
    auto& instances = EffectInstances();
    instances.erase(std::remove_if(instances.begin(), instances.end(),
                                   [](const auto& instance) { return instance.expired(); }),
                    instances.end());
    auto& textures = TextureCacheRef();
    for (auto it = textures.begin(); it != textures.end();) {
        if (it->second.expired())
            it = textures.erase(it);
        else
            ++it;
    }
}

void MmeEngineClearCaches()
{
    EffectCacheRef().clear();
    TextureCacheRef().clear();
}

FileTexture MmeEngineFindCachedTexture(const TextureFileKey& key)
{
    auto& cache = TextureCacheRef();
    const auto it = cache.find(key);
    return it == cache.end() ? nullptr : it->second.lock();
}

FileTexture MmeEngineCacheTexture(const TextureFileKey& key, IDirect3DBaseTexture9* texture)
{
    FileTexture owned(texture, [](IDirect3DBaseTexture9* value) { value->Release(); });
    TextureCacheRef().insert_or_assign(key, owned);
    return owned;
}

} // namespace mme

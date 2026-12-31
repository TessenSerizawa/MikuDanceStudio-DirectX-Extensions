#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdio>
#include <locale.h>
#include <wrl/client.h>
#include <cstdint>
#include <initializer_list>

#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/d3dx_api.hpp"
#include "mikudancestudio/image_resources.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "capture.hpp"
#include "device_lifecycle.hpp"
#include "shadow_resources.hpp"

namespace mikudancestudio {
namespace {

BOOL CALLBACK EnumMonitorsMax(HMONITOR, HDC, LPRECT rect, LPARAM lParam) {
    auto* renderer = reinterpret_cast<D3DRenderer*>(lParam);
    const std::int32_t w = rect->right - rect->left;
    const std::int32_t h = rect->bottom - rect->top;
    if (renderer->screenWidth < w)
        renderer->screenWidth = w;
    if (renderer->screenHeight < h)
        renderer->screenHeight = h;
    return TRUE;
}

#ifdef MIKUDANCESTUDIO_DIAG
void DumpCreateDeviceFailure(const D3DPRESENT_PARAMETERS& pp, const HRESULT* attempts,
                             int attemptCount) {
    char directory[MAX_PATH]{};
    const DWORD length =
        GetEnvironmentVariableA("MIKUDANCESTUDIO_VB_DUMP_DIR", directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return;
    CreateDirectoryA(directory, nullptr);
    char path[MAX_PATH]{};
    std::snprintf(path, sizeof(path), "%s\\d3d_create.error.txt", directory);
    FILE* stream = nullptr;
    if (fopen_s(&stream, path, "wb") != 0 || stream == nullptr)
        return;
    std::fprintf(stream,
                 "BackBuffer=%ux%u format=%u depth=%u swap=%u msaa=%u quality=%u "
                 "flags=%u interval=%u\r\n",
                 pp.BackBufferWidth, pp.BackBufferHeight,
                 static_cast<unsigned>(pp.BackBufferFormat),
                 static_cast<unsigned>(pp.AutoDepthStencilFormat),
                 static_cast<unsigned>(pp.SwapEffect), static_cast<unsigned>(pp.MultiSampleType),
                 pp.MultiSampleQuality, pp.Flags, pp.PresentationInterval);
    for (int index = 0; index < attemptCount; ++index)
        std::fprintf(stream, "attempt[%d]=0x%08X\r\n", index,
                     static_cast<unsigned>(attempts[index]));
    std::fclose(stream);
}

void DumpEffectStatus(int vsMajor, int psMajor, int maxTexW, int maxTexH, D3DRenderer* renderer) {
    char directory[MAX_PATH]{};
    const DWORD length =
        GetEnvironmentVariableA("MIKUDANCESTUDIO_STATE_DUMP_DIR", directory, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return;
    CreateDirectoryA(directory, nullptr);
    char path[MAX_PATH]{};
    std::snprintf(path, sizeof(path), "%s\\effect_create.status.txt", directory);
    FILE* stream = nullptr;
    if (fopen_s(&stream, path, "wb") != 0 || stream == nullptr)
        return;
    std::fprintf(stream,
                 "d3dx=%d vs=%d ps=%d max=%dx%d capable=%u rt=%p surface=%p "
                 "depth=%p effect=%p\r\n",
                 1, vsMajor, psMajor, maxTexW, maxTexH, renderer->standardEffectAvailable,
                 renderer->shadowMapTexture, renderer->shadowSurface, renderer->shadowDepthSurface,
                 renderer->effect);
    std::fclose(stream);
}
#else
inline void DumpCreateDeviceFailure(const D3DPRESENT_PARAMETERS&, const HRESULT*, int) {
}
inline void DumpEffectStatus(int, int, int, int, D3DRenderer*) {
}
#endif

void ConfigurePresentation(D3DRenderer& renderer, IDirect3D9& d3d) {
    auto& pp = renderer.presentParameters;
    pp = {};
    renderer.backbufferFormat = D3DFMT_A8R8G8B8;
    if (d3d.CheckDeviceType(RenderBackendD3D9Adapter(), D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DFMT_A8R8G8B8,
                            TRUE) != D3D_OK)
        renderer.backbufferFormat = D3DFMT_X8R8G8B8;

    pp.BackBufferWidth = renderer.screenWidth;
    pp.BackBufferHeight = renderer.screenHeight;
    pp.BackBufferFormat = renderer.backbufferFormat;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = renderer.hwnd;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    // File > Render settings > Vertical sync
    pp.PresentationInterval =
        RenderBackendVSync() ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    const auto supportsDepth = [&](D3DFORMAT depth) {
        return d3d.CheckDepthStencilMatch(RenderBackendD3D9Adapter(), D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                                          pp.BackBufferFormat, depth) == D3D_OK;
    };
    renderer.stencilAvailable = supportsDepth(D3DFMT_D24S8);
    if (renderer.stencilAvailable)
        pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    else
        pp.AutoDepthStencilFormat = supportsDepth(D3DFMT_D24X8) ? D3DFMT_D24X8 : D3DFMT_D16;

    // File > Render settings > Anti-aliasing: highest sample count allowed (0 = off).
    const unsigned msaaLimit = RenderBackendMsaaLimit();
    for (auto samples : {D3DMULTISAMPLE_8_SAMPLES, D3DMULTISAMPLE_4_SAMPLES,
                         D3DMULTISAMPLE_2_SAMPLES, D3DMULTISAMPLE_NONMASKABLE}) {
        if (msaaLimit == 0)
            break;
        if (samples != D3DMULTISAMPLE_NONMASKABLE && static_cast<unsigned>(samples) > msaaLimit)
            continue;
        DWORD qualityLevels = 0;
        const HRESULT color = d3d.CheckDeviceMultiSampleType(
            RenderBackendD3D9Adapter(), D3DDEVTYPE_HAL, pp.BackBufferFormat, TRUE, samples, &qualityLevels);
        const HRESULT depth = d3d.CheckDeviceMultiSampleType(RenderBackendD3D9Adapter(), D3DDEVTYPE_HAL,
                                                             pp.AutoDepthStencilFormat, TRUE,
                                                             samples, &qualityLevels);
        if (SUCCEEDED(color) && SUCCEEDED(depth) && qualityLevels > 0) {
            pp.MultiSampleType = samples;
            pp.MultiSampleQuality = qualityLevels - 1;
            break;
        }
    }
    renderer.multisampleAvailable = pp.MultiSampleType != D3DMULTISAMPLE_NONE;
    if (!renderer.multisampleAvailable)
        pp.SwapEffect = D3DSWAPEFFECT_COPY;
}

bool CreateRenderDevice(D3DRenderer& renderer, IDirect3D9& d3d) {
    auto& pp = renderer.presentParameters;
    HRESULT attempts[8];
    int attemptCount = 0;
    const auto tryDevice = [&](D3DDEVTYPE type, DWORD vertexProcessing) {
        const HRESULT hr = d3d.CreateDevice(RenderBackendD3D9Adapter(), type, renderer.hwnd,
                                            vertexProcessing, &pp, &renderer.device);
        attempts[attemptCount++] = hr;
        return SUCCEEDED(hr);
    };

    if (tryDevice(D3DDEVTYPE_HAL, D3DCREATE_HARDWARE_VERTEXPROCESSING))
        return true;
    pp.BackBufferFormat = renderer.backbufferFormat = D3DFMT_X8R8G8B8;
    if (tryDevice(D3DDEVTYPE_HAL, D3DCREATE_HARDWARE_VERTEXPROCESSING))
        return true;

    pp.SwapEffect = D3DSWAPEFFECT_COPY;
    pp.MultiSampleType = D3DMULTISAMPLE_NONE;
    pp.MultiSampleQuality = 0;
    pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    renderer.multisampleAvailable = 0;
    for (auto format : {D3DFMT_A8R8G8B8, D3DFMT_X8R8G8B8}) {
        pp.BackBufferFormat = renderer.backbufferFormat = format;
        if (tryDevice(D3DDEVTYPE_HAL, D3DCREATE_HARDWARE_VERTEXPROCESSING))
            return true;
    }

    // MMD tries HAL hardware vertex processing once more before switching to software.
    for (auto type : {D3DDEVTYPE_HAL, D3DDEVTYPE_REF}) {
        if (tryDevice(type, D3DCREATE_HARDWARE_VERTEXPROCESSING) ||
            tryDevice(type, D3DCREATE_SOFTWARE_VERTEXPROCESSING))
            return true;
    }
    DumpCreateDeviceFailure(pp, attempts, attemptCount);
    return false;
}

bool InitShadowEffect(D3DRenderer& renderer, HMODULE module, bool shaderModel3) {
    if (!EnsureShadowTexture(renderer))
        return false;

    renderer.LoadPngResource(module, image::kFirstToon, renderer.shadowFallbackTexture);
    if (!EnsureShadowSurfaces(renderer))
        return false;

    const auto effectResource = MAKEINTRESOURCEA(shaderModel3 ? 118 : 117);
    if (d3dx::Api::createEffectFromResA(renderer.device, module, effectResource, nullptr, nullptr,
                                        0, nullptr, &renderer.effect, nullptr) != D3D_OK)
        return false;

    renderer.shaderModel3 = shaderModel3;
    if (!shaderModel3) {
        D3DSURFACE_DESC description{};
        renderer.shadowMapTexture->GetLevelDesc(0, &description);
        const bool r32f = description.Format == D3DFMT_R32F;
        renderer.effect->SetInt("SKII1", r32f ? 600 : 500);
        renderer.shaderModel3 = r32f;
    }
    return true;
}

} // namespace

bool D3DRenderer::LoadPngResource(HMODULE module, int id, IDirect3DTexture9*& texture) const {
    const auto info = FindResourceA(module, MAKEINTRESOURCEA(id), "PNG");
    if (!info)
        return false;
    const auto resource = LoadResource(module, info);
    const auto* data = resource ? LockResource(resource) : nullptr;
    const auto size = SizeofResource(module, info);
    if (!data || !size)
        return false;

    constexpr UINT useDefault = UINT(-1);
    return SUCCEEDED(d3dx::Api::fromMemEx(device, data, size, useDefault, useDefault, 1, 0,
                                          D3DFMT_UNKNOWN, D3DPOOL_MANAGED, useDefault, useDefault,
                                          0, nullptr, nullptr, &texture));
}

bool EnsureShadowTexture(D3DRenderer& renderer) {
    if (renderer.shadowMapTexture)
        return true;
    return SUCCEEDED(d3dx::Api::createTexture(
        renderer.device, renderer.renderTargetWidth, renderer.renderTargetHeight, 1,
        D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &renderer.shadowMapTexture));
}

bool EnsureShadowSurfaces(D3DRenderer& renderer) {
    if (!renderer.shadowSurface &&
        FAILED(renderer.shadowMapTexture->GetSurfaceLevel(0, &renderer.shadowSurface)))
        return false;
    if (renderer.shadowDepthSurface)
        return true;
    return SUCCEEDED(renderer.device->CreateDepthStencilSurface(
        renderer.renderTargetWidth, renderer.renderTargetHeight, D3DFMT_D24X8, D3DMULTISAMPLE_NONE,
        0, FALSE, &renderer.shadowDepthSurface, nullptr));
}

void RendererInit(D3DRenderer* renderer) {
    renderer->stencilAvailable = 1;
    renderer->maxAnisotropy = 1;
    renderer->anisotropicFiltering = 1;
    renderer->localeTable[0] = _create_locale(LC_ALL, "");
    renderer->localeTable[1] = _create_locale(LC_ALL, ".OCP");
    renderer->localeTable[2] = _create_locale(LC_ALL, ".ACP");
    renderer->localeTable[3] = _create_locale(LC_ALL, "JPN");
    renderer->stereoEnabled = InitializeStereoDriver();
}

bool InitD3D(MMDApp* app, HWND hwnd, bool english, HMODULE hModule) {
    auto* renderer = app->Renderer();
    if (!renderer || renderer->d3d9 || renderer->device)
        return false;

    renderer->hwnd = hwnd;
    EnumDisplayMonitors(nullptr, nullptr, EnumMonitorsMax, reinterpret_cast<LPARAM>(renderer));

    Microsoft::WRL::ComPtr<IDirect3D9> d3d;
    // Plain DX9 calls Direct3DCreate9(D3D_SDK_VERSION); the other backends route the
    // same D3D9 API onto Direct3D 11 / 12.
    d3d.Attach(CreateDirect3D9ForSelectedBackend());
    if (!d3d) {
        MessageBoxA(hwnd,
                    english
                        ? "DirectX9 is not installed in your PC!!\nPlease install it if you want."
                        : "DirectX\x82\xCC\x83\x6F\x81\x5B\x83\x57\x83\x87"
                          "\x83\x93\x39\x82\xAA\x83\x43\x83\x93\x83\x58"
                          "\x83\x67\x81\x5B\x83\x8B\x82\xB3\x82\xEA\x82"
                          "\xC4\x82\xA2\x82\xDC\x82\xB9\x82\xF1\x0A\x8D"
                          "\xC5\x90\x56\x82\xCC\x44\x69\x72\x65\x63\x74"
                          "\x58\x82\xF0\x83\x70\x83\x73\x83\x52\x83\x93"
                          "\x82\xC9\x83\x43\x83\x93\x83\x58\x83\x67\x81"
                          "\x5B\x83\x8B\x82\xB5\x82\xC4\x89\xBA\x82\xB3"
                          "\x82\xA2",
                    "Direct3D::Init", MB_OK);
        return false;
    }

    ConfigurePresentation(*renderer, *d3d.Get());
    if (!CreateRenderDevice(*renderer, *d3d.Get())) {
        MessageBoxA(hwnd, "CreateDevice Failed!", "Direct3D::Init", MB_OK);
        return false;
    }
    renderer->d3d9 = d3d.Detach();
    auto* device = renderer->device;
    RenderBackendSetDevice(device); // File > Render settings > information
    D3DCAPS9 caps{};
    const HRESULT capsResult = device->GetDeviceCaps(&caps);
    renderer->maxAnisotropy = SUCCEEDED(capsResult) ? static_cast<int>(caps.MaxAnisotropy) : 1;
    renderer->maxTextureWidth = static_cast<int>(caps.MaxTextureWidth);
    renderer->maxTextureHeight = static_cast<int>(caps.MaxTextureHeight);

    const int vsMajor = D3DSHADER_VERSION_MAJOR(caps.VertexShaderVersion);
    const int psMajor = D3DSHADER_VERSION_MAJOR(caps.PixelShaderVersion);
    if (vsMajor >= 2 && psMajor >= 2) {
        renderer->renderTargetWidth = std::min(renderer->maxTextureWidth, 2048);
        renderer->renderTargetHeight = std::min(renderer->maxTextureHeight, 2048);
        renderer->standardEffectAvailable =
            InitShadowEffect(*renderer, hModule, vsMajor >= 3 && psMajor >= 3);
        if (!renderer->standardEffectAvailable) {
            ReleaseResource(renderer->effect);
            ReleaseShadowResources(*renderer);
            ReleaseResource(renderer->shadowFallbackTexture);
        }
    }
    DumpEffectStatus(vsMajor, psMajor, renderer->maxTextureWidth, renderer->maxTextureHeight,
                     renderer);

    renderer->aspectRatio =
        static_cast<float>(static_cast<double>(renderer->screenWidth) / renderer->screenHeight);
    D3DXMATRIX projection;
    D3DXMatrixPerspectiveFovLH(&projection, 0.7853982f, renderer->aspectRatio, 1.0f, 10000.0f);
    device->SetTransform(D3DTS_PROJECTION, &projection);
    InitRenderStates(app);
    renderer->viewScale = 1.0f;
    capture::BackBuffer(*renderer);
    device->GetDepthStencilSurface(&renderer->depthStencilSurface);
    capture::PrepareTarget(*renderer);

    if (ActiveRenderBackend() != RenderBackend::D3D9)
        renderer->stereoEnabled = 0; // NVIDIA 3D Vision drives the D3D9 driver only
    if (renderer->stereoEnabled)
        renderer->stereoEnabled = CreateStereoHandle(*renderer);
    mme::OnDeviceCreated(app, hwnd);
    return true;
}

} // namespace mikudancestudio

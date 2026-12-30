// IDirect3D9 on the RHI and the public interop functions (see d3d9rhi.hpp).
#include <atomic>
#include "d3d9rhi_internal.hpp"

#include <cstring>

namespace mikudancestudio::d3d9rhi {

HRESULT Direct3D9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3D9)) {
        *object = static_cast<IDirect3D9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

ULONG Direct3D9::AddRef() {
    return ++refs_;
}

ULONG Direct3D9::Release() {
    const ULONG count = --refs_;
    if (count == 0)
        delete this;
    return count;
}

HRESULT Direct3D9::RegisterSoftwareDevice(void*) {
    return D3DERR_NOTAVAILABLE;
}

UINT Direct3D9::GetAdapterCount() {
    return 1;
}

HRESULT Direct3D9::GetAdapterIdentifier(UINT adapter, DWORD, D3DADAPTER_IDENTIFIER9* id) {
    if (adapter != 0 || id == nullptr)
        return D3DERR_INVALIDCALL;
    std::memset(id, 0, sizeof(*id));
    std::strcpy(id->Driver, backend_ == rhi::Backend::D3D12 ? "d3d12.dll" : "d3d11.dll");
    std::strcpy(id->Description, backend_ == rhi::Backend::D3D12
                                     ? "MikuDanceStudio D3D9 on Direct3D 12"
                                     : "MikuDanceStudio D3D9 on Direct3D 11");
    std::strcpy(id->DeviceName, "\\\\.\\DISPLAY1");
    id->WHQLLevel = 1;
    return D3D_OK;
}

UINT Direct3D9::GetAdapterModeCount(UINT adapter, D3DFORMAT format) {
    if (adapter != 0 || (format != D3DFMT_X8R8G8B8 && format != D3DFMT_A8R8G8B8))
        return 0;
    UINT count = 0;
    DEVMODEA mode{};
    mode.dmSize = sizeof(mode);
    while (EnumDisplaySettingsA(nullptr, count, &mode))
        ++count;
    return count;
}

HRESULT Direct3D9::EnumAdapterModes(UINT adapter, D3DFORMAT format, UINT index, D3DDISPLAYMODE* out) {
    if (adapter != 0 || out == nullptr)
        return D3DERR_INVALIDCALL;
    DEVMODEA mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsA(nullptr, index, &mode))
        return D3DERR_INVALIDCALL;
    out->Width = mode.dmPelsWidth;
    out->Height = mode.dmPelsHeight;
    out->RefreshRate = mode.dmDisplayFrequency;
    out->Format = format;
    return D3D_OK;
}

HRESULT Direct3D9::GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE* out) {
    if (adapter != 0 || out == nullptr)
        return D3DERR_INVALIDCALL;
    DEVMODEA mode{};
    mode.dmSize = sizeof(mode);
    EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &mode);
    out->Width = mode.dmPelsWidth;
    out->Height = mode.dmPelsHeight;
    out->RefreshRate = mode.dmDisplayFrequency;
    out->Format = D3DFMT_X8R8G8B8;
    return D3D_OK;
}

HRESULT Direct3D9::CheckDeviceType(UINT adapter, D3DDEVTYPE type, D3DFORMAT, D3DFORMAT backBuffer,
                                   BOOL) {
    if (adapter != 0 || type != D3DDEVTYPE_HAL)
        return D3DERR_NOTAVAILABLE;
    return backBuffer == D3DFMT_X8R8G8B8 || backBuffer == D3DFMT_A8R8G8B8 ||
                   backBuffer == D3DFMT_UNKNOWN
               ? D3D_OK
               : D3DERR_NOTAVAILABLE;
}

HRESULT Direct3D9::CheckDeviceFormat(UINT adapter, D3DDEVTYPE type, D3DFORMAT, DWORD usage,
                                     D3DRESOURCETYPE resource, D3DFORMAT format) {
    if (adapter != 0 || type != D3DDEVTYPE_HAL)
        return D3DERR_NOTAVAILABLE;
    const bool volume = resource == D3DRTYPE_VOLUMETEXTURE || resource == D3DRTYPE_VOLUME;
    if (volume && (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0)
        return D3DERR_NOTAVAILABLE; // volumes are sample-only
    if (resource == D3DRTYPE_CUBETEXTURE && (usage & D3DUSAGE_DEPTHSTENCIL) != 0)
        return D3DERR_NOTAVAILABLE;
    if (resource == D3DRTYPE_INDEXBUFFER || resource == D3DRTYPE_VERTEXBUFFER)
        return D3D_OK;
    FormatInfo info;
    if (!LookupFormat(format, &info))
        return D3DERR_NOTAVAILABLE;
    if ((usage & D3DUSAGE_DEPTHSTENCIL) && !info.depth)
        return D3DERR_NOTAVAILABLE;
    if (info.depth && (usage & D3DUSAGE_DEPTHSTENCIL) == 0 && resource == D3DRTYPE_TEXTURE)
        return D3DERR_NOTAVAILABLE; // no shadow-map depth textures (INTZ etc.)
    if (usage & D3DUSAGE_RENDERTARGET) {
        if (info.compressed || info.depth)
            return D3DERR_NOTAVAILABLE;
        // Only formats that keep their layout can be rendered to.
        if (info.convert && format != D3DFMT_X8R8G8B8 && format != D3DFMT_X8B8G8R8)
            return D3DERR_NOTAVAILABLE;
    }
    if (usage & D3DUSAGE_AUTOGENMIPMAP) {
        // Mips are generated on the GPU by drawing, which needs a renderable,
        // uncompressed 2D / cube format with its layout kept.
        if (volume || info.compressed || info.depth ||
            (info.convert && format != D3DFMT_X8R8G8B8 && format != D3DFMT_X8B8G8R8))
            return D3DOK_NOAUTOGEN;
    }
    return D3D_OK;
}

rhi::Device* Direct3D9::Probe() {
    if (probe_ == nullptr) {
        std::string error;
        probe_ = rhi::CreateDevice(backend_, options_, &error);
        if (probe_ == nullptr)
            rhi::DebugLog("d3d9rhi: capability probe failed: " + error);
    }
    return probe_.get();
}

HRESULT Direct3D9::CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE, D3DFORMAT format, BOOL,
                                              D3DMULTISAMPLE_TYPE samples, DWORD* quality) {
    if (adapter != 0)
        return D3DERR_INVALIDCALL;
    if (samples == D3DMULTISAMPLE_NONE) {
        if (quality != nullptr)
            *quality = 1;
        return D3D_OK;
    }
    FormatInfo info;
    rhi::Device* device = Probe();
    if (device == nullptr || !LookupFormat(format, &info))
        return D3DERR_NOTAVAILABLE;
    const UINT max = device->MaxSampleCount(info.rhiFormat);
    if (samples == D3DMULTISAMPLE_NONMASKABLE) {
        // Quality q selects 2 << q samples (see SampleCountOf).
        DWORD levels = 0;
        for (UINT count = 2; count <= max && levels < 3; count *= 2)
            ++levels;
        if (levels == 0)
            return D3DERR_NOTAVAILABLE;
        if (quality != nullptr)
            *quality = levels;
        return D3D_OK;
    }
    const UINT count = SampleCountOf(samples, 0);
    // Only power-of-two counts are guaranteed by D3D11/12 drivers.
    if (count > max || (count & (count - 1)) != 0)
        return D3DERR_NOTAVAILABLE;
    if (quality != nullptr)
        *quality = 1;
    return D3D_OK;
}

HRESULT Direct3D9::CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE, D3DFORMAT, D3DFORMAT,
                                          D3DFORMAT depthStencil) {
    FormatInfo info;
    if (adapter != 0 || !LookupFormat(depthStencil, &info) || !info.depth)
        return D3DERR_NOTAVAILABLE;
    return D3D_OK;
}

HRESULT Direct3D9::CheckDeviceFormatConversion(UINT, D3DDEVTYPE, D3DFORMAT source, D3DFORMAT target) {
    FormatInfo a, b;
    return LookupFormat(source, &a) && LookupFormat(target, &b) ? D3D_OK : D3DERR_NOTAVAILABLE;
}

void Direct3D9::FillCaps(D3DCAPS9* c) {
    std::memset(c, 0, sizeof(*c));
    c->DeviceType = D3DDEVTYPE_HAL;
    c->AdapterOrdinal = 0;
    c->Caps2 = D3DCAPS2_DYNAMICTEXTURES | D3DCAPS2_FULLSCREENGAMMA | D3DCAPS2_CANAUTOGENMIPMAP;
    c->Caps3 = D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD | D3DCAPS3_COPY_TO_VIDMEM |
               D3DCAPS3_COPY_TO_SYSTEMMEM;
    c->PresentationIntervals = D3DPRESENT_INTERVAL_IMMEDIATE | D3DPRESENT_INTERVAL_ONE;
    c->CursorCaps = D3DCURSORCAPS_COLOR;
    c->DevCaps = D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_EXECUTEVIDEOMEMORY |
                 D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                 D3DDEVCAPS_TEXTURESYSTEMMEMORY | D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                 D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_CANRENDERAFTERFLIP |
                 D3DDEVCAPS_TEXTURENONLOCALVIDMEM | D3DDEVCAPS_DRAWPRIMITIVES2 |
                 D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                 D3DDEVCAPS_CANBLTSYSTONONLOCAL | D3DDEVCAPS_HWRASTERIZATION | D3DDEVCAPS_PUREDEVICE;
    c->PrimitiveMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW |
                           D3DPMISCCAPS_CULLCCW | D3DPMISCCAPS_COLORWRITEENABLE |
                           D3DPMISCCAPS_CLIPTLVERTS | D3DPMISCCAPS_TSSARGTEMP |
                           D3DPMISCCAPS_BLENDOP | D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
                           D3DPMISCCAPS_SEPARATEALPHABLEND | D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS |
                           D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING | D3DPMISCCAPS_PERSTAGECONSTANT;
    c->RasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_MIPMAPLODBIAS |
                    D3DPRASTERCAPS_ANISOTROPY | D3DPRASTERCAPS_SCISSORTEST |
                    D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS | D3DPRASTERCAPS_DEPTHBIAS;
    c->ZCmpCaps = c->AlphaCmpCaps = 0xFF;
    c->SrcBlendCaps = c->DestBlendCaps = 0x3FFF;
    c->ShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                   D3DPSHADECAPS_ALPHAGOURAUDBLEND;
    c->TextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA |
                     D3DPTEXTURECAPS_PROJECTED | D3DPTEXTURECAPS_MIPMAP |
                     D3DPTEXTURECAPS_CUBEMAP | D3DPTEXTURECAPS_MIPCUBEMAP |
                     D3DPTEXTURECAPS_VOLUMEMAP | D3DPTEXTURECAPS_MIPVOLUMEMAP;
    c->TextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                           D3DPTFILTERCAPS_MINFANISOTROPIC | D3DPTFILTERCAPS_MIPFPOINT |
                           D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MAGFPOINT |
                           D3DPTFILTERCAPS_MAGFLINEAR | D3DPTFILTERCAPS_MAGFANISOTROPIC;
    c->StretchRectFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                               D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
    c->VertexTextureFilterCaps = D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                                 D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR;
    c->TextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
                            D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                            D3DPTADDRESSCAPS_INDEPENDENTUV | D3DPTADDRESSCAPS_MIRRORONCE;
    c->LineCaps = D3DLINECAPS_TEXTURE | D3DLINECAPS_ZTEST | D3DLINECAPS_BLEND |
                  D3DLINECAPS_ALPHACMP;
    c->MaxTextureWidth = c->MaxTextureHeight = 8192;
    c->MaxVolumeExtent = 2048;
    c->CubeTextureFilterCaps = c->VolumeTextureFilterCaps = c->TextureFilterCaps;
    c->MaxTextureRepeat = 8192;
    c->MaxTextureAspectRatio = 8192;
    c->MaxAnisotropy = 16;
    c->MaxVertexW = 1e10f;
    c->GuardBandLeft = c->GuardBandTop = -1e8f;
    c->GuardBandRight = c->GuardBandBottom = 1e8f;
    c->StencilCaps = 0x1FF;
    c->FVFCaps = 8 | D3DFVFCAPS_PSIZE;
    c->TextureOpCaps = 0x03FFFFFF & ~(D3DTEXOPCAPS_BUMPENVMAP | D3DTEXOPCAPS_BUMPENVMAPLUMINANCE |
                                      D3DTEXOPCAPS_PREMODULATE);
    c->MaxTextureBlendStages = 8;
    c->MaxSimultaneousTextures = 8;
    c->VertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 |
                              D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_POSITIONALLIGHTS |
                              D3DVTXPCAPS_LOCALVIEWER | D3DVTXPCAPS_TEXGEN_SPHEREMAP;
    c->MaxActiveLights = 8;
    c->MaxUserClipPlanes = 0;
    c->MaxVertexBlendMatrices = 0;
    c->MaxVertexBlendMatrixIndex = 0;
    c->MaxPointSize = 1.0f;
    c->MaxPrimitiveCount = 0xFFFFFF;
    c->MaxVertexIndex = 0xFFFFFF;
    c->MaxStreams = kMaxStreams;
    c->MaxStreamStride = 508;
    c->VertexShaderVersion = D3DVS_VERSION(3, 0);
    c->MaxVertexShaderConst = 256;
    c->PixelShaderVersion = D3DPS_VERSION(3, 0);
    c->PixelShader1xMaxValue = 65504.0f;
    c->DevCaps2 = D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES;
    c->DeclTypes = D3DDTCAPS_UBYTE4 | D3DDTCAPS_UBYTE4N | D3DDTCAPS_SHORT2N | D3DDTCAPS_SHORT4N |
                   D3DDTCAPS_USHORT2N | D3DDTCAPS_USHORT4N | D3DDTCAPS_FLOAT16_2 |
                   D3DDTCAPS_FLOAT16_4;
    c->NumSimultaneousRTs = 4;
    c->VS20Caps.Caps = D3DVS20CAPS_PREDICATION;
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps = 32;
    c->VS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.Caps = D3DPS20CAPS_ARBITRARYSWIZZLE | D3DPS20CAPS_GRADIENTINSTRUCTIONS |
                       D3DPS20CAPS_PREDICATION | D3DPS20CAPS_NODEPENDENTREADLIMIT |
                       D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT;
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps = 32;
    c->PS20Caps.StaticFlowControlDepth = 4;
    c->PS20Caps.NumInstructionSlots = 512;
    c->MaxVShaderInstructionsExecuted = 65535;
    c->MaxPShaderInstructionsExecuted = 65535;
    c->MaxVertexShader30InstructionSlots = 32768;
    c->MaxPixelShader30InstructionSlots = 32768;
}

HRESULT Direct3D9::GetDeviceCaps(UINT adapter, D3DDEVTYPE type, D3DCAPS9* caps) {
    if (adapter != 0 || caps == nullptr || type != D3DDEVTYPE_HAL)
        return D3DERR_INVALIDCALL;
    FillCaps(caps);
    return D3D_OK;
}

HMONITOR Direct3D9::GetAdapterMonitor(UINT) {
    POINT origin{0, 0};
    return MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
}

HRESULT Direct3D9::CreateDevice(UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior,
                                D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** device) {
    if (adapter != 0 || pp == nullptr || device == nullptr)
        return D3DERR_INVALIDCALL;
    if (type != D3DDEVTYPE_HAL)
        return D3DERR_NOTAVAILABLE;
    *device = nullptr;
    std::string error;
    // Reuse the device created for capability queries, if any.
    auto rhiDevice = probe_ != nullptr ? std::move(probe_) : rhi::CreateDevice(backend_, options_, &error);
    if (rhiDevice == nullptr) {
        OutputDebugStringA(("[MikuDanceStudio][d3d9rhi] " + error + "\n").c_str());
        return D3DERR_NOTAVAILABLE;
    }
    auto* d = new Device9(this, std::move(rhiDevice), focus, *pp, behavior, type);
    if (!d->Initialize(&error)) {
        OutputDebugStringA(("[MikuDanceStudio][d3d9rhi] " + error + "\n").c_str());
        d->Release();
        return D3DERR_NOTAVAILABLE;
    }
    // MikuMikuDance reads back the adjusted parameters.
    D3DPRESENT_PARAMETERS actual{};
    d->GetPresentParameters(&actual);
    pp->MultiSampleType = actual.MultiSampleType;
    pp->MultiSampleQuality = actual.MultiSampleQuality;
    *device = d;
    return D3D_OK;
}

// ---- public API ------------------------------------------------------------------------

IDirect3D9* CreateDirect3D9OnRhi(rhi::Backend backend, const rhi::DeviceOptions& options,
                                 std::string* error) {
    // Probe the backend once so a missing runtime is reported up front.
    std::string probeError;
    auto probe = rhi::CreateDevice(backend, options, &probeError);
    if (probe == nullptr) {
        if (error != nullptr)
            *error = probeError;
        return nullptr;
    }
    return new Direct3D9(backend, options);
}

namespace {
Device9* EmulatedDevice(IDirect3DDevice9* device) {
    void* object = nullptr;
    if (device == nullptr || FAILED(device->QueryInterface(kIidEmulatedDevice, &object)))
        return nullptr;
    return static_cast<Device9*>(object);
}
} // namespace

rhi::Device* GetRhiDevice(IDirect3DDevice9* device) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr ? &d->Rhi() : nullptr;
}

rhi::Texture* GetRhiTexture(IDirect3DBaseTexture9* texture) {
    void* object = nullptr;
    if (texture == nullptr || FAILED(texture->QueryInterface(kIidEmulatedTexture, &object)))
        return nullptr;
    return static_cast<TextureContainer9*>(object)->RhiTexture();
}

rhi::Texture* GetRhiSurfaceTexture(IDirect3DSurface9* surface) {
    void* object = nullptr;
    if (surface == nullptr || FAILED(surface->QueryInterface(kIidEmulatedSurface, &object)))
        return nullptr;
    return static_cast<Surface9*>(object)->RhiTexture();
}

rhi::Context* PrepareNativeDraw(IDirect3DDevice9* device) {
    Device9* d = EmulatedDevice(device);
    if (d == nullptr || !d->BindForNative())
        return nullptr;
    return &d->Context();
}

bool SetNativePass(IDirect3DDevice9* device, NativePass* pass) {
    Device9* d = EmulatedDevice(device);
    if (d == nullptr)
        return false;
    d->SetNativePass(pass);
    return true;
}

bool SetVertexFrames(IDirect3DDevice9* device, IDirect3DVertexBuffer9* vertices, UINT vertexCount,
                     std::shared_ptr<const VertexFrames> frames) {
    if (EmulatedDevice(device) == nullptr || vertices == nullptr)
        return false;
    auto* buffer = static_cast<VertexBuffer9*>(vertices);
    buffer->frames = std::move(frames);
    buffer->frameVertices = vertexCount;
    buffer->boneRest.clear();
    buffer->smoothRest.clear();
    buffer->derived.reset();
    return true;
}

bool SkinVertices(IDirect3DDevice9* device, IDirect3DVertexBuffer9* main, IDirect3DVertexBuffer9* edge,
                  const SkinningInput& input) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr && d->SkinVertices(main, edge, input);
}

bool SetPreTessellation(IDirect3DDevice9* device, IDirect3DIndexBuffer9* indices,
                        IDirect3DVertexBuffer9* mainVertices, IDirect3DVertexBuffer9* edgeVertices,
                        UINT vertexCount, const PreTessellationRange* ranges, std::size_t count,
                        bool pnTriangles) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr && d->SetPreTessellation(indices, mainVertices, edgeVertices, vertexCount,
                                                 ranges, count, pnTriangles);
}

std::size_t ShaderFunctionLength(const DWORD* function) {
    if (function == nullptr)
        return 0;
    const int major = static_cast<int>((function[0] >> 8) & 0xFF);
    std::size_t i = 1;
    for (std::size_t guard = 0; guard < (1u << 20); ++guard) {
        const DWORD token = function[i];
        if (token == 0x0000FFFF)
            return i + 1;
        if ((token & 0xFFFF) == 0xFFFE) {
            i += 1 + ((token >> 16) & 0x7FFF);
        } else if (major >= 2) {
            i += 1 + ((token >> 24) & 0xF);
        } else {
            ++i;
            while ((function[i] & 0x80000000u) != 0)
                ++i;
        }
    }
    return 0;
}

void RegisterShaderLabel(IDirect3DDevice9* device, const DWORD* function, const char* label) {
    Device9* d = EmulatedDevice(device);
    const std::size_t length = ShaderFunctionLength(function);
    if (d != nullptr && length != 0 && label != nullptr)
        d->RegisterShaderLabel(HashShaderFunction(function, length), label);
}

bool SetGpuTimingEnabled(IDirect3DDevice9* device, bool enabled) {
    Device9* d = EmulatedDevice(device);
    if (d == nullptr)
        return false;
    d->SetTimingEnabled(enabled);
    return true;
}

bool GetGpuTimings(IDirect3DDevice9* device, std::vector<rhi::GpuTiming>* out) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr && out != nullptr && d->LatestTimings(out);
}

namespace {
std::atomic<std::uint64_t> g_textureGeneration{1};
std::atomic<DeviceLostHandler> g_deviceLostHandler{nullptr};
}

void SetDeviceLostHandler(DeviceLostHandler handler) {
    g_deviceLostHandler.store(handler);
}

void NotifyDeviceLost(const std::string& report) {
    rhi::DebugLog("d3d9rhi: GPU device removed: " + report);
    if (DeviceLostHandler handler = g_deviceLostHandler.load())
        handler(report.c_str());
}

bool EnableUnorderedAccess(IDirect3DBaseTexture9* texture) {
    void* object = nullptr;
    if (texture == nullptr || FAILED(texture->QueryInterface(kIidEmulatedTexture, &object)))
        return false;
    auto* container = static_cast<TextureContainer9*>(object);
    rhi::Texture* before = container->RhiTexture();
    const bool ok = container->EnableUnorderedAccess();
    if (container->RhiTexture() != before)
        g_textureGeneration.fetch_add(1);
    return ok;
}

std::uint64_t TextureGeneration() {
    return g_textureGeneration.load();
}

bool CaptureBackBuffer(IDirect3DDevice9* device, std::vector<float>* rgba, std::uint32_t* width,
                       std::uint32_t* height) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr && rgba != nullptr && width != nullptr && height != nullptr &&
           d->CaptureBackBuffer(rgba, width, height);
}

bool RunCompute(IDirect3DDevice9* device, const char* label, IDirect3DBaseTexture9* const* written,
                std::size_t count,
                const std::function<bool(rhi::Context&, const rhi::HostSlots&)>& record) {
    Device9* d = EmulatedDevice(device);
    return d != nullptr && d->RunCompute(label, written, count, record);
}

void EndNativeDraw(IDirect3DDevice9* device) {
    if (Device9* d = EmulatedDevice(device))
        d->InvalidateBindings();
}

} // namespace mikudancestudio::d3d9rhi

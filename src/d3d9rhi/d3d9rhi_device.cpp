// ===========================================================================
// IDirect3DDevice9 on the RHI (see include/mikudancestudio/d3d9rhi/d3d9rhi.hpp)
// ===========================================================================
#include "d3d9rhi_internal.hpp"
#include "tangent_space.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace mikudancestudio::d3d9rhi {
namespace {

// Vertex inputs supplied from derived data when the declaration lacks them
// (order of DerivedAttribute).
struct DerivedInput {
    const char* semantic;
    BYTE usage, index;
    UINT floats;
};
constexpr DerivedInput kDerivedInputs[kDerivedCount] = {
    {"TANGENT", D3DDECLUSAGE_TANGENT, 0, 4},
    {"PSIZE", D3DDECLUSAGE_PSIZE, 15, 1},       // MME's _INDEX
    {"PSIZE", D3DDECLUSAGE_PSIZE, 14, 1},       // _EDGESCALE
    {"NORMAL", D3DDECLUSAGE_NORMAL, 1, 3},      // _SMOOTHNORMAL
    {"POSITION", D3DDECLUSAGE_POSITION, 1, 3},  // _PREVPOSITION
    {"TANGENT", D3DDECLUSAGE_TANGENT, 1, 4},    // _BONETANGENT
};

// ---- math -------------------------------------------------------------------
D3DMATRIX Identity() {
    D3DMATRIX m{};
    m._11 = m._22 = m._33 = m._44 = 1.0f;
    return m;
}

D3DMATRIX Multiply(const D3DMATRIX& a, const D3DMATRIX& b) {
    D3DMATRIX r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            float v = 0;
            for (int k = 0; k < 4; ++k)
                v += a.m[i][k] * b.m[k][j];
            r.m[i][j] = v;
        }
    return r;
}

// Rows of (M3x3^-1)^T, the normal matrix for row-vector transforms.
// General 4x4 inverse (cofactors); false when singular.
bool Invert(const D3DMATRIX& matrix, D3DMATRIX* out) {
    const float* m = &matrix._11;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] +
             m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] -
             m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] +
             m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] -
              m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] -
             m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] +
             m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] -
             m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] +
              m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] +
             m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] -
             m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] +
              m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] -
              m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
             m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
              m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0)
        return false;
    float* o = &out->_11;
    for (int i = 0; i < 16; ++i)
        o[i] = inv[i] / det;
    return true;
}

void NormalMatrix(const D3DMATRIX& m, rhi::Float4 out[3]) {
    const float a = m._11, b = m._12, c = m._13, d = m._21, e = m._22, f = m._23, g = m._31,
                h = m._32, i = m._33;
    const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    const float s = std::fabs(det) > 1e-20f ? 1.0f / det : 0.0f;
    // inverse = adj^T / det; its transpose = cofactor matrix / det
    out[0] = {A * s, B * s, C * s, 0};
    out[1] = {-(b * i - c * h) * s, (a * i - c * g) * s, -(a * h - b * g) * s, 0};
    out[2] = {(b * f - c * e) * s, -(a * f - c * d) * s, (a * e - b * d) * s, 0};
}

rhi::Float4 ColorValue(const D3DCOLORVALUE& c) {
    return {c.r, c.g, c.b, c.a};
}

rhi::Float4 Color(D3DCOLOR c) {
    return {((c >> 16) & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, (c & 0xFF) / 255.0f,
            ((c >> 24) & 0xFF) / 255.0f};
}

float AsFloat(DWORD v) {
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

int TransformSlot(D3DTRANSFORMSTATETYPE t) {
    const int v = static_cast<int>(t);
    if (v == D3DTS_VIEW || v == D3DTS_PROJECTION || (v >= D3DTS_TEXTURE0 && v <= D3DTS_TEXTURE7))
        return v;
    if (v == 256) // D3DTS_WORLD
        return 24;
    return -1;
}

UINT VertexCount(D3DPRIMITIVETYPE type, UINT primitives) {
    switch (type) {
    case D3DPT_POINTLIST:
        return primitives;
    case D3DPT_LINELIST:
        return primitives * 2;
    case D3DPT_LINESTRIP:
        return primitives + 1;
    case D3DPT_TRIANGLELIST:
        return primitives * 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN:
        return primitives + 2;
    default:
        return 0;
    }
}

rhi::Topology ToTopology(D3DPRIMITIVETYPE type) {
    switch (type) {
    case D3DPT_POINTLIST:
        return rhi::Topology::PointList;
    case D3DPT_LINELIST:
        return rhi::Topology::LineList;
    case D3DPT_LINESTRIP:
        return rhi::Topology::LineStrip;
    case D3DPT_TRIANGLESTRIP:
        return rhi::Topology::TriangleStrip;
    default:
        return rhi::Topology::TriangleList; // lists and converted fans
    }
}

rhi::SamplerDesc SamplerFromState(const DWORD* s) {
    rhi::SamplerDesc d;
    const auto filter = [](DWORD f) {
        return f == D3DTEXF_ANISOTROPIC ? rhi::Filter::Anisotropic
               : f >= D3DTEXF_LINEAR    ? rhi::Filter::Linear
                                        : rhi::Filter::Point;
    };
    d.addressU = static_cast<rhi::Address>(std::clamp<DWORD>(s[D3DSAMP_ADDRESSU], 1, 5));
    d.addressV = static_cast<rhi::Address>(std::clamp<DWORD>(s[D3DSAMP_ADDRESSV], 1, 5));
    d.addressW = static_cast<rhi::Address>(std::clamp<DWORD>(s[D3DSAMP_ADDRESSW], 1, 5));
    d.magFilter = filter(s[D3DSAMP_MAGFILTER]);
    d.minFilter = filter(s[D3DSAMP_MINFILTER]);
    d.mipmaps = s[D3DSAMP_MIPFILTER] != D3DTEXF_NONE;
    d.mipFilter = filter(s[D3DSAMP_MIPFILTER]);
    d.maxAnisotropy = std::max<DWORD>(1, s[D3DSAMP_MAXANISOTROPY]);
    d.mipLodBias = AsFloat(s[D3DSAMP_MIPMAPLODBIAS]);
    const rhi::Float4 border = Color(s[D3DSAMP_BORDERCOLOR]);
    d.borderColor[0] = border.x;
    d.borderColor[1] = border.y;
    d.borderColor[2] = border.z;
    d.borderColor[3] = border.w;
    return d;
}

TextureContainer9* ContainerOf(IDirect3DBaseTexture9* base) {
    if (base == nullptr)
        return nullptr;
    void* object = nullptr;
    if (FAILED(base->QueryInterface(kIidEmulatedTexture, &object)) || object == nullptr)
        return nullptr;
    return static_cast<TextureContainer9*>(object);
}

rhi::Texture* TextureOf(IDirect3DBaseTexture9* base) {
    TextureContainer9* container = ContainerOf(base);
    return container != nullptr ? container->RhiTexture() : nullptr;
}

Surface9* SurfaceOf(IDirect3DSurface9* surface) {
    if (surface == nullptr)
        return nullptr;
    void* object = nullptr;
    if (FAILED(surface->QueryInterface(kIidEmulatedSurface, &object)))
        return nullptr;
    return static_cast<Surface9*>(object);
}

const char kBlitVs[] = R"(
cbuffer C : register(b0) { float4 c[304]; };
struct O { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
O main(uint id : SV_VertexID) {
    float2 t = float2(id & 1, id >> 1);
    O o;
    o.pos = float4(t.x * 2 - 1, 1 - t.y * 2, 0, 1);
    o.uv = lerp(c[0].xy, c[0].zw, t);
    return o;
})";
const char kBlitPs[] = R"(
Texture2D t0 : register(t0);
SamplerState s0 : register(s0);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t0.Sample(s0, uv); })";
// Present in HDR mode: sRGB-encoded back buffer -> linear scRGB scaled to the
// SDR reference white (c[0].x = nits / 80); values above 1 stay above 1.
const char kBlitHdrPs[] = R"(
cbuffer C : register(b0) { float4 c[304]; };
Texture2D t0 : register(t0);
SamplerState s0 : register(s0);
float3 ToLinear(float3 v) {
    float3 a = abs(v);
    float3 l = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return sign(v) * l;
}
float3 ToSrgb(float3 l) {
    l = max(l, 0);
    return l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1 / 2.4) - 0.055;
}
float3 Aces(float3 x) { // Narkowicz' fit of the ACES filmic curve
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
// Values up to `knee` pass, the rest approaches `ceiling` (per brightest channel).
float3 Soft(float3 v, float knee, float ceiling) {
    float m = max(max(v.r, v.g), v.b);
    if (m <= knee)
        return v;
    float range = max(ceiling - knee, 1e-4);
    float mapped = knee + range * (1 - exp(-(m - knee) / range));
    return v * (mapped / m);
}
// c[0]: x = SDR white (scRGB units), y = peak (scRGB units), z = mode
// (0 none, 1 soft, 2 ACES), w = 1 for HDR (scRGB) output, 0 for 10-bit SDR.
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float3 v = t0.Sample(s0, uv).rgb;
    float paper = c[0].x, peak = c[0].y, mode = c[0].z;
    if (c[0].w > 0.5) {
        float3 l = ToLinear(v) * paper;
        if (mode > 1.5)
            l = Aces(max(l, 0) / peak) * peak;
        else if (mode > 0.5)
            l = Soft(l, paper, peak);
        return float4(l, 1);
    }
    if (mode > 1.5)
        v = ToSrgb(Aces(ToLinear(v)));
    else if (mode > 0.5)
        v = Soft(v, 0.8, 1.0);
    return float4(v, 1);
})";
const char kClearVs[] = R"(
cbuffer C : register(b0) { float4 c[304]; };
float4 main(uint id : SV_VertexID) : SV_Position {
    float2 t = float2(id & 1, id >> 1);
    return float4(t.x * 2 - 1, 1 - t.y * 2, c[1].x, 1);
})";
const char kClearPs[] = R"(
cbuffer C : register(b0) { float4 c[304]; };
float4 main() : SV_Target { return c[0]; })";

} // namespace

// ---- construction --------------------------------------------------------------

Device9::Device9(Direct3D9* parent, std::unique_ptr<rhi::Device> device, HWND window,
                 const D3DPRESENT_PARAMETERS& pp, DWORD behavior, D3DDEVTYPE type)
    : parent_(parent), rhi_(std::move(device)), window_(window), pp_(pp), behavior_(behavior),
      type_(type) {
    parent_->AddRef();
    Direct3D9::FillCaps(&caps_);
}

Device9::~Device9() {
    if (rhi_ != nullptr)
        rhi_->WaitIdle();
    swapChains_.clear();
    pipelines_.clear();
    ffpShaders_.clear();
    blitVs_.reset();
    blitPs_.reset();
    blitHdrPs_.reset();
    clearVs_.reset();
    clearPs_.reset();
    upVertices_.reset();
    upIndices_.reset();
    proxyDepths_.clear();
    blitScratch_.clear();
    lineGs_.reset();
    // Their shaders release GPU objects through the device: not after it.
    skinner_ = Skinner();
    preTessellator_ = PreTessellator();
    rhi_.reset();
    parent_->Release();
}

namespace {
void StartShaderWarmUp(); // see "shader warm-up" below
} // namespace

bool Device9::Initialize(std::string* error) {
    StartShaderWarmUp();
    {
        char mode[16] = {};
        GetEnvironmentVariableA("MIKUDANCESTUDIO_OUTPUT", mode, sizeof(mode));
        outputMode_ = _stricmp(mode, "hdr") == 0 ? OutputMode::Hdr
                      : _stricmp(mode, "10") == 0 ? OutputMode::Sdr10
                                                  : OutputMode::Sdr8;
        char nits[16] = {};
        if (GetEnvironmentVariableA("MIKUDANCESTUDIO_HDR_NITS", nits, sizeof(nits)) > 0) {
            const float value = static_cast<float>(std::atof(nits));
            if (value >= 80.0f && value <= 1000.0f)
                hdrScale_ = value / 80.0f;
        }
        char tonemap[16] = {};
        GetEnvironmentVariableA("MIKUDANCESTUDIO_TONEMAP", tonemap, sizeof(tonemap));
        tonemap_ = _stricmp(tonemap, "aces") == 0 ? 2 : _stricmp(tonemap, "soft") == 0 ? 1 : 0;
        char peak[16] = {};
        if (GetEnvironmentVariableA("MIKUDANCESTUDIO_HDR_PEAK", peak, sizeof(peak)) > 0) {
            const float value = static_cast<float>(std::atof(peak));
            if (value >= 100.0f && value <= 10000.0f)
                hdrPeakNits_ = value;
        }
    }
    if (pp_.BackBufferFormat == D3DFMT_UNKNOWN)
        pp_.BackBufferFormat = D3DFMT_X8R8G8B8;
    HWND target = pp_.hDeviceWindow != nullptr ? pp_.hDeviceWindow : window_;
    if (pp_.BackBufferWidth == 0 || pp_.BackBufferHeight == 0) {
        RECT client{};
        GetClientRect(target, &client);
        pp_.BackBufferWidth = std::max<LONG>(1, client.right - client.left);
        pp_.BackBufferHeight = std::max<LONG>(1, client.bottom - client.top);
    }
    // Keep the requested multisampling when the backend can do it for both
    // the back buffer and the auto depth buffer; otherwise drop to none.
    if (pp_.MultiSampleType != D3DMULTISAMPLE_NONE) {
        FormatInfo color, depth;
        const UINT samples = SampleCountOf(pp_.MultiSampleType, pp_.MultiSampleQuality);
        const bool colorOk = LookupFormat(pp_.BackBufferFormat, &color) &&
                             rhi_->MaxSampleCount(color.rhiFormat) >= samples;
        const bool depthOk = !pp_.EnableAutoDepthStencil ||
                             (LookupFormat(pp_.AutoDepthStencilFormat, &depth) &&
                              rhi_->MaxSampleCount(depth.rhiFormat) >= samples);
        if (!colorOk || !depthOk) {
            rhi::DebugLog("d3d9rhi: requested multisampling is unavailable, using none");
            pp_.MultiSampleType = D3DMULTISAMPLE_NONE;
            pp_.MultiSampleQuality = 0;
        }
    } else {
        pp_.MultiSampleQuality = 0;
    }
    if (!CreateBackBuffer(error))
        return false;
    // Internal shaders survive Reset (cached pipelines reference them).
    if (blitVs_ == nullptr)
        blitVs_.reset(InternalShader(kBlitVs, rhi::ShaderStage::Vertex));
    if (blitPs_ == nullptr)
        blitPs_.reset(InternalShader(kBlitPs, rhi::ShaderStage::Pixel));
    if (clearVs_ == nullptr)
        clearVs_.reset(InternalShader(kClearVs, rhi::ShaderStage::Vertex));
    if (outputMode_ != OutputMode::Sdr8 && blitHdrPs_ == nullptr)
        blitHdrPs_.reset(InternalShader(kBlitHdrPs, rhi::ShaderStage::Pixel));
    if (clearPs_ == nullptr)
        clearPs_.reset(InternalShader(kClearPs, rhi::ShaderStage::Pixel));
    if (!blitVs_ || !blitPs_ || !clearVs_ || !clearPs_) {
        if (error != nullptr)
            *error = "internal shaders failed to compile (d3dcompiler_47.dll missing?)";
        return false;
    }
    SetDefaultState();
    return true;
}

bool Device9::CreateBackBuffer(std::string* error) {
    FormatInfo info;
    if (!LookupFormat(pp_.BackBufferFormat, &info)) {
        if (error != nullptr)
            *error = "unsupported back buffer format";
        return false;
    }
    const UINT samples = SampleCountOf(pp_.MultiSampleType, pp_.MultiSampleQuality);
    auto* back = new Surface9(this, Surface9::Kind::BackBuffer, pp_.BackBufferWidth,
                              pp_.BackBufferHeight, pp_.BackBufferFormat, D3DPOOL_DEFAULT,
                              D3DUSAGE_RENDERTARGET, (pp_.Flags & D3DPRESENTFLAG_LOCKABLE_BACKBUFFER) != 0,
                              samples, pp_.MultiSampleType, pp_.MultiSampleQuality);
    backBuffer_.Attach(back);
    // 10-bit / HDR output: the back buffer is stored as RGBA16_Float so what
    // effects write keeps more than 8 bits (and values above 1.0 for HDR);
    // the app still sees its D3D9 format (read-back converts).
    if (outputMode_ != OutputMode::Sdr8)
        back->SetStorageFormat(rhi::Format::RGBA16_Float);
    if (back->RhiTexture() == nullptr) {
        if (error != nullptr)
            *error = "back buffer creation failed";
        return false;
    }
    autoDepth_.Reset(nullptr);
    if (pp_.EnableAutoDepthStencil) {
        auto* depth = new Surface9(this, Surface9::Kind::DepthStencil, pp_.BackBufferWidth,
                                   pp_.BackBufferHeight, pp_.AutoDepthStencilFormat,
                                   D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL, false, samples,
                                   pp_.MultiSampleType, pp_.MultiSampleQuality);
        autoDepth_.Attach(depth);
    }
    for (auto& rt : renderTargets_)
        rt.Reset(nullptr);
    renderTargets_[0] = backBuffer_;
    depthStencil_ = autoDepth_;
    bindingsValid_ = false;
    return true;
}

// ---- shader warm-up -----------------------------------------------------------
// Internal and fixed-function shaders are generated at their first use.  Their
// sources are remembered in the shader cache folder (d3d9rhi_warm.dat, kept
// when the cache is cleared), and at start-up a worker thread compiles them
// into the disk cache, so the first frames after a cache wipe or a compiler
// update do not stall on FXC.
namespace {

struct WarmList {
    std::mutex mutex;
    std::unordered_set<std::uint64_t> known;
    std::wstring path;
    // Shaders remembered before the worker has read the file wait here, so
    // that shaders already in it are not appended again.
    bool loaded = false;
    std::vector<std::pair<char, std::string>> waiting;
};

WarmList& Warm() {
    static WarmList list;
    return list;
}

bool ShaderCacheDisabled() {
    char value[8] = {};
    return GetEnvironmentVariableA("MIKUDANCESTUDIO_SHADER_CACHE", value, sizeof(value)) > 0 &&
           value[0] == '0';
}

std::wstring WarmListPath() {
    wchar_t base[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH) == 0)
        return std::wstring();
    std::wstring path = std::wstring(base) + L"\\MikuDanceStudio";
    CreateDirectoryW(path.c_str(), nullptr);
    path += L"\\ShaderCache";
    CreateDirectoryW(path.c_str(), nullptr);
    return path + L"\\d3d9rhi_warm.dat";
}

std::uint64_t WarmHash(char stage, const char* source, std::size_t length) {
    std::uint64_t hash = 1469598103934665603ull ^ static_cast<unsigned char>(stage);
    for (std::size_t i = 0; i < length; ++i) {
        hash ^= static_cast<unsigned char>(source[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

rhi::ShaderCompileRequest InternalRequest(const char* source, std::size_t length, bool vertex) {
    rhi::ShaderCompileRequest request;
    request.source = source;
    request.length = length;
    request.sourceName = "d3d9rhi_internal";
    request.entryPoint = "main";
    request.target = vertex ? "vs_5_0" : "ps_5_0";
    return request;
}

void WriteWarmRecord(FILE* file, char stage, const std::string& source) {
    const std::uint32_t size = static_cast<std::uint32_t>(source.size());
    std::fwrite(&stage, 1, 1, file);
    std::fwrite(&size, 4, 1, file);
    std::fwrite(source.data(), 1, source.size(), file);
}

// Appends a record unless it is known.  The caller holds the lock.
void AppendWarmRecord(WarmList& w, char stage, const std::string& source) {
    if (!w.known.insert(WarmHash(stage, source.data(), source.size())).second || w.known.size() > 4096)
        return;
    if (w.path.empty())
        w.path = WarmListPath();
    FILE* file = w.path.empty() ? nullptr : _wfopen(w.path.c_str(), L"ab");
    if (file == nullptr)
        return;
    WriteWarmRecord(file, stage, source);
    std::fclose(file);
}

// Records: 'V' or 'P', a 32-bit length, the source.
void RememberShader(const char* source, bool vertex) {
    if (ShaderCacheDisabled())
        return;
    const char stage = vertex ? 'V' : 'P';
    WarmList& w = Warm();
    std::lock_guard<std::mutex> lock(w.mutex);
    if (w.loaded)
        AppendWarmRecord(w, stage, source);
    else
        w.waiting.emplace_back(stage, source);
}

void StartShaderWarmUp() {
    static std::once_flag once;
    std::call_once(once, [] {
        if (ShaderCacheDisabled())
            return;
        std::thread([] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            const std::wstring path = WarmListPath();
            FILE* file = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
            std::vector<std::pair<char, std::string>> records;
            std::unordered_set<std::uint64_t> seen;
            bool duplicates = false; // written by earlier versions
            while (file != nullptr) {
                char stage = 0;
                std::uint32_t size = 0;
                if (std::fread(&stage, 1, 1, file) != 1 || std::fread(&size, 4, 1, file) != 1 ||
                    (stage != 'V' && stage != 'P') || size == 0 || size > (1u << 20))
                    break;
                std::string source(size, '\0');
                if (std::fread(&source[0], 1, size, file) != size)
                    break;
                if (seen.insert(WarmHash(stage, source.data(), source.size())).second)
                    records.emplace_back(stage, std::move(source));
                else
                    duplicates = true;
            }
            if (file != nullptr)
                std::fclose(file);
            {
                WarmList& w = Warm();
                std::lock_guard<std::mutex> lock(w.mutex);
                if (duplicates) {
                    if (FILE* rewrite = _wfopen(path.c_str(), L"wb")) {
                        for (const auto& r : records)
                            WriteWarmRecord(rewrite, r.first, r.second);
                        std::fclose(rewrite);
                    }
                }
                w.known = std::move(seen);
                w.loaded = true;
                for (const auto& r : w.waiting)
                    AppendWarmRecord(w, r.first, r.second);
                w.waiting.clear();
            }
            for (const auto& r : records) {
                rhi::ShaderCompileResult result; // fills the disk cache (or finds it there)
                rhi::CompileShaderEx(InternalRequest(r.second.data(), r.second.size(), r.first == 'V'),
                                     &result);
            }
        }).detach();
    });
}

} // namespace

rhi::Shader* Device9::InternalShader(const char* source, rhi::ShaderStage stage) {
    const rhi::ShaderCompileRequest request =
        InternalRequest(source, std::strlen(source), stage == rhi::ShaderStage::Vertex);
    rhi::ShaderCompileResult result;
    const double start = NowMs();
    const bool compiled = rhi::CompileShaderEx(request, &result);
    if (compiled)
        RememberShader(source, stage == rhi::ShaderStage::Vertex);
    stats_.compiles++;
    stats_.compileMs += NowMs() - start;
    if (!compiled) {
        rhi::DebugLog(std::string("d3d9rhi: internal ") +
                      (stage == rhi::ShaderStage::Vertex ? "vertex" : "pixel") +
                      " shader failed to compile:\n" + result.messages + "\n--- source ---\n" +
                      source);
        return nullptr;
    }
    auto shader = rhi_->CreateShader(stage, result.bytecode.data(), result.bytecode.size());
    if (shader == nullptr)
        rhi::DebugLog("d3d9rhi: CreateShader rejected internal shader bytecode");
    return shader.release();
}

void Device9::SetDefaultState() {
    Changed(kChangedAll);
    DeviceState fresh;
    state_ = fresh;
    DWORD* rs = state_.renderStates;
    rs[D3DRS_ZENABLE] = pp_.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
    rs[D3DRS_FILLMODE] = D3DFILL_SOLID;
    rs[D3DRS_SHADEMODE] = D3DSHADE_GOURAUD;
    rs[D3DRS_ZWRITEENABLE] = TRUE;
    rs[D3DRS_LASTPIXEL] = TRUE;
    rs[D3DRS_SRCBLEND] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLEND] = D3DBLEND_ZERO;
    rs[D3DRS_CULLMODE] = D3DCULL_CCW;
    rs[D3DRS_ZFUNC] = D3DCMP_LESSEQUAL;
    rs[D3DRS_ALPHAFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILFAIL] = rs[D3DRS_STENCILZFAIL] = rs[D3DRS_STENCILPASS] = D3DSTENCILOP_KEEP;
    rs[D3DRS_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_STENCILMASK] = rs[D3DRS_STENCILWRITEMASK] = 0xFFFFFFFF;
    rs[D3DRS_TEXTUREFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_LIGHTING] = TRUE;
    rs[D3DRS_COLORVERTEX] = TRUE;
    rs[D3DRS_LOCALVIEWER] = TRUE;
    rs[D3DRS_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
    rs[D3DRS_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    rs[D3DRS_AMBIENTMATERIALSOURCE] = D3DMCS_MATERIAL;
    rs[D3DRS_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    rs[D3DRS_COLORWRITEENABLE] = rs[D3DRS_COLORWRITEENABLE1] = rs[D3DRS_COLORWRITEENABLE2] =
        rs[D3DRS_COLORWRITEENABLE3] = 0xF;
    rs[D3DRS_BLENDOP] = rs[D3DRS_BLENDOPALPHA] = D3DBLENDOP_ADD;
    rs[D3DRS_SRCBLENDALPHA] = D3DBLEND_ONE;
    rs[D3DRS_DESTBLENDALPHA] = D3DBLEND_ZERO;
    rs[D3DRS_BLENDFACTOR] = 0xFFFFFFFF;
    rs[D3DRS_MULTISAMPLEANTIALIAS] = TRUE;
    rs[D3DRS_MULTISAMPLEMASK] = 0xFFFFFFFF;
    rs[D3DRS_CCW_STENCILFUNC] = D3DCMP_ALWAYS;
    rs[D3DRS_CCW_STENCILFAIL] = rs[D3DRS_CCW_STENCILZFAIL] = rs[D3DRS_CCW_STENCILPASS] =
        D3DSTENCILOP_KEEP;
    rs[D3DRS_POINTSIZE] = 0x3F800000; // 1.0f
    rs[D3DRS_POINTSIZE_MAX] = 0x42800000;
    for (auto& s : state_.samplerStates) {
        s[D3DSAMP_ADDRESSU] = s[D3DSAMP_ADDRESSV] = s[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
        s[D3DSAMP_MAGFILTER] = s[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
        s[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
        s[D3DSAMP_MAXANISOTROPY] = 1;
    }
    for (DWORD i = 0; i < 8; ++i) {
        DWORD* t = state_.textureStageStates[i];
        t[D3DTSS_COLOROP] = i == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
        t[D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        t[D3DTSS_COLORARG2] = D3DTA_CURRENT;
        t[D3DTSS_ALPHAOP] = i == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
        t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
        t[D3DTSS_COLORARG0] = t[D3DTSS_ALPHAARG0] = t[D3DTSS_RESULTARG] = D3DTA_CURRENT;
        t[D3DTSS_TEXCOORDINDEX] = i;
        t[D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
    }
    for (auto& m : state_.transforms)
        m = Identity();
    Surface9* rt = renderTargets_[0].Get();
    Changed(kChangedAll);
    state_.viewport = {0, 0, rt != nullptr ? rt->Width() : pp_.BackBufferWidth,
                       rt != nullptr ? rt->Height() : pp_.BackBufferHeight, 0.0f, 1.0f};
    state_.scissor = {0, 0, static_cast<LONG>(state_.viewport.Width),
                      static_cast<LONG>(state_.viewport.Height)};
    constantsValid_[0] = constantsValid_[1] = false;
    bindingsValid_ = false;
}

// ---- lifetime ------------------------------------------------------------------

HRESULT Device9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == kIidEmulatedDevice) {
        *object = this; // no AddRef: private interop id
        return S_OK;
    }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DDevice9)) {
        *object = static_cast<IDirect3DDevice9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

ULONG Device9::AddRef() {
    return ++refs_;
}

ULONG Device9::Release() {
    const ULONG count = --refs_;
    if (count == 0) {
        released_ = true;
        ReleaseInternalObjects();
        if (liveResources_ == 0)
            delete this;
    }
    return count;
}

void Device9::ReleaseInternalObjects() {
    releasingInternal_ = true;
    if (recording_ != nullptr) {
        recording_->Release();
        recording_ = nullptr;
    }
    state_ = DeviceState{};
    for (auto& rt : renderTargets_)
        rt.Reset(nullptr);
    depthStencil_.Reset(nullptr);
    backBuffer_.Reset(nullptr);
    autoDepth_.Reset(nullptr);
    fvfDeclarations_.clear();
    releasingInternal_ = false;
}

void Device9::ForgetShader(const rhi::Shader* shader) {
    for (auto it = pipelines_.begin(); it != pipelines_.end();) {
        const rhi::Pipeline* p = it->second.get();
        // Failed pipelines (null) do not say which shaders they were for; drop
        // them too, or a new shader at the same address would inherit the failure.
        if (p == nullptr || p->Desc().vertexShader == shader || p->Desc().pixelShader == shader)
            it = pipelines_.erase(it);
        else
            ++it;
    }
}

void Device9::ResourceDestroyed() {
    // A later texture may reuse the address: compare bindings afresh.
    texturesValid_ = false;
    const ULONG remaining = --liveResources_;
    if (remaining == 0 && released_ && !releasingInternal_)
        delete this;
}

// ---- simple queries --------------------------------------------------------------

HRESULT Device9::TestCooperativeLevel() {
    return D3D_OK;
}
UINT Device9::GetAvailableTextureMem() {
    return 0x7FF00000u;
}
HRESULT Device9::EvictManagedResources() {
    return D3D_OK;
}
HRESULT Device9::GetDirect3D(IDirect3D9** d3d) {
    if (d3d == nullptr)
        return D3DERR_INVALIDCALL;
    *d3d = parent_;
    parent_->AddRef();
    return D3D_OK;
}
HRESULT Device9::GetDeviceCaps(D3DCAPS9* caps) {
    if (caps == nullptr)
        return D3DERR_INVALIDCALL;
    *caps = caps_;
    return D3D_OK;
}
HRESULT Device9::GetDisplayMode(UINT, D3DDISPLAYMODE* mode) {
    return parent_->GetAdapterDisplayMode(0, mode);
}
HRESULT Device9::GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* params) {
    if (params == nullptr)
        return D3DERR_INVALIDCALL;
    params->AdapterOrdinal = 0;
    params->DeviceType = type_;
    params->hFocusWindow = window_;
    params->BehaviorFlags = behavior_;
    return D3D_OK;
}
HRESULT Device9::SetCursorProperties(UINT, UINT, IDirect3DSurface9*) {
    return D3D_OK;
}
void Device9::SetCursorPosition(int, int, DWORD) {}
BOOL Device9::ShowCursor(BOOL) {
    return TRUE;
}
HRESULT Device9::CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**) {
    return D3DERR_NOTAVAILABLE;
}
HRESULT Device9::GetSwapChain(UINT, IDirect3DSwapChain9** swapChain) {
    if (swapChain != nullptr)
        *swapChain = nullptr;
    return D3DERR_NOTAVAILABLE;
}
UINT Device9::GetNumberOfSwapChains() {
    return 1;
}
HRESULT Device9::GetRasterStatus(UINT, D3DRASTER_STATUS* status) {
    if (status == nullptr)
        return D3DERR_INVALIDCALL;
    status->InVBlank = FALSE;
    status->ScanLine = 0;
    return D3D_OK;
}
HRESULT Device9::SetDialogBoxMode(BOOL) {
    return D3D_OK;
}
void Device9::SetGammaRamp(UINT, DWORD, const D3DGAMMARAMP*) {}
void Device9::GetGammaRamp(UINT, D3DGAMMARAMP* ramp) {
    if (ramp == nullptr)
        return;
    for (int i = 0; i < 256; ++i)
        ramp->red[i] = ramp->green[i] = ramp->blue[i] = static_cast<WORD>(i * 257);
}

HRESULT Device9::Reset(D3DPRESENT_PARAMETERS* pp) {
    if (pp == nullptr)
        return D3DERR_INVALIDCALL;
    rhi_->WaitIdle();
    pp_ = *pp;
    std::string error;
    if (!Initialize(&error))
        return D3DERR_DEVICELOST;
    proxyDepths_.clear();
    blitScratch_.clear();
    pp->BackBufferWidth = pp_.BackBufferWidth;
    pp->BackBufferHeight = pp_.BackBufferHeight;
    pp->MultiSampleType = pp_.MultiSampleType;
    pp->MultiSampleQuality = pp_.MultiSampleQuality;
    return D3D_OK;
}

// ---- resource creation -------------------------------------------------------------

namespace {
// Also catches negative sizes, as from a damaged or upside-down video.
bool PossibleSize(UINT width, UINT height) {
    return width != 0 && height != 0 && width <= 16384 && height <= 16384;
}
} // namespace

HRESULT Device9::CreateTexture(UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format,
                               D3DPOOL pool, IDirect3DTexture9** texture, HANDLE*) {
    if (!PossibleSize(width, height))
        return D3DERR_INVALIDCALL;
    if (texture == nullptr || width == 0 || height == 0)
        return D3DERR_INVALIDCALL;
    FormatInfo info;
    if (!LookupFormat(format, &info))
        return D3DERR_INVALIDCALL;
    if (info.depth && (usage & D3DUSAGE_DEPTHSTENCIL) == 0)
        return D3DERR_INVALIDCALL;
    auto* t = new Texture9(this, width, height, levels, usage, info, pool);
    if (!t->Initialize()) {
        t->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *texture = t;
    return D3D_OK;
}

HRESULT Device9::CreateVolumeTexture(UINT width, UINT height, UINT depth, UINT levels, DWORD usage,
                                     D3DFORMAT format, D3DPOOL pool,
                                     IDirect3DVolumeTexture9** texture, HANDLE*) {
    FormatInfo info;
    if (texture == nullptr || width == 0 || height == 0 || depth == 0 ||
        !LookupFormat(format, &info) || info.depth ||
        (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL)) != 0)
        return D3DERR_INVALIDCALL;
    auto* t = new VolumeTexture9(this, width, height, depth, levels, usage, info, pool);
    if (!t->Initialize()) {
        t->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *texture = t;
    return D3D_OK;
}

HRESULT Device9::CreateCubeTexture(UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
                                   D3DPOOL pool, IDirect3DCubeTexture9** texture, HANDLE*) {
    FormatInfo info;
    if (texture == nullptr || edge == 0 || !LookupFormat(format, &info) || info.depth ||
        (usage & D3DUSAGE_DEPTHSTENCIL) != 0)
        return D3DERR_INVALIDCALL;
    auto* t = new CubeTexture9(this, edge, levels, usage, info, pool);
    if (!t->Initialize()) {
        t->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *texture = t;
    return D3D_OK;
}

void Device9::GenerateMips(TextureContainer9* texture) {
    if (texture == nullptr || texture->RhiTexture() == nullptr ||
        texture->RhiTexture()->Desc().mipLevels <= 1)
        return;
    FlushResources();
    auto& ctx = Context();
    // The texture may still be bound as a target from the last draw.
    ctx.SetRenderTargets(nullptr, 0, nullptr);
    ctx.GenerateMips(texture->RhiTexture());
    texture->ClearMipsDirty();
    // The backend's mip pass replaced targets, pipeline and bindings.
    bindingsValid_ = false;
    boundViewportValid_ = false;
    texturesValid_ = false;
    std::fill(std::begin(boundTextures_), std::end(boundTextures_), nullptr);
    constantsValid_[0] = constantsValid_[1] = false;
}

void Device9::TimeSection(const std::string& label) {
    if (label == timingKey_)
        return;
    timingKey_ = label;
    Context().BeginTiming(label.c_str());
}

void Device9::SetTimingEnabled(bool enabled) {
    timingEnabled_ = enabled;
    timingKey_.clear();
    Context().SetTimingEnabled(enabled);
}

void Device9::ResolveAutoGenMips() {
    if (TextureContainer9::PendingMipTextures() == 0)
        return;
    for (auto& slot : state_.textures) {
        TextureContainer9* container = ContainerOf(slot.Get());
        if (container != nullptr && container->MipsDirty())
            GenerateMips(container);
    }
}

HRESULT Device9::CreateVertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
                                    IDirect3DVertexBuffer9** buffer, HANDLE*) {
    if (buffer == nullptr || length == 0)
        return D3DERR_INVALIDCALL;
    auto* b = new VertexBuffer9(this, length, usage, pool, false);
    b->fvf = fvf;
    if (!b->Initialize()) {
        b->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *buffer = b;
    return D3D_OK;
}

HRESULT Device9::CreateIndexBuffer(UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
                                   IDirect3DIndexBuffer9** buffer, HANDLE*) {
    if (buffer == nullptr || length == 0 ||
        (format != D3DFMT_INDEX16 && format != D3DFMT_INDEX32))
        return D3DERR_INVALIDCALL;
    auto* b = new IndexBuffer9(this, length, usage, pool, true);
    b->indexFormat = format;
    if (!b->Initialize()) {
        b->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *buffer = b;
    return D3D_OK;
}

HRESULT Device9::CreateRenderTarget(UINT width, UINT height, D3DFORMAT format,
                                    D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL lockable,
                                    IDirect3DSurface9** surface, HANDLE*) {
    if (!PossibleSize(width, height))
        return D3DERR_INVALIDCALL;
    FormatInfo info;
    if (surface == nullptr || !LookupFormat(format, &info) || info.depth || info.compressed)
        return D3DERR_INVALIDCALL;
    const UINT samples = SampleCountOf(multisample, quality);
    if (samples > rhi_->MaxSampleCount(info.rhiFormat))
        return D3DERR_NOTAVAILABLE;
    auto* s = new Surface9(this, Surface9::Kind::RenderTarget, width, height, format,
                           D3DPOOL_DEFAULT, D3DUSAGE_RENDERTARGET, lockable != FALSE, samples,
                           multisample, quality);
    if (s->RhiTexture() == nullptr) {
        s->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *surface = s;
    return D3D_OK;
}

HRESULT Device9::CreateDepthStencilSurface(UINT width, UINT height, D3DFORMAT format,
                                           D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL,
                                           IDirect3DSurface9** surface, HANDLE*) {
    if (!PossibleSize(width, height))
        return D3DERR_INVALIDCALL;
    FormatInfo info;
    if (surface == nullptr || !LookupFormat(format, &info) || !info.depth)
        return D3DERR_INVALIDCALL;
    const UINT samples = SampleCountOf(multisample, quality);
    if (samples > rhi_->MaxSampleCount(info.rhiFormat))
        return D3DERR_NOTAVAILABLE;
    auto* s = new Surface9(this, Surface9::Kind::DepthStencil, width, height, format,
                           D3DPOOL_DEFAULT, D3DUSAGE_DEPTHSTENCIL, false, samples, multisample, quality);
    if (s->RhiTexture() == nullptr) {
        s->Release();
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    *surface = s;
    return D3D_OK;
}

HRESULT Device9::CreateOffscreenPlainSurface(UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
                                             IDirect3DSurface9** surface, HANDLE*) {
    if (!PossibleSize(width, height))
        return D3DERR_INVALIDCALL;
    FormatInfo info;
    if (surface == nullptr || !LookupFormat(format, &info) || info.depth)
        return D3DERR_INVALIDCALL;
    *surface = new Surface9(this, Surface9::Kind::OffscreenPlain, width, height, format, pool, 0,
                            true);
    return D3D_OK;
}

HRESULT Device9::CreateVertexDeclaration(const D3DVERTEXELEMENT9* elements,
                                         IDirect3DVertexDeclaration9** declaration) {
    if (elements == nullptr || declaration == nullptr)
        return D3DERR_INVALIDCALL;
    *declaration = new VertexDeclaration9(this, elements);
    return D3D_OK;
}

HRESULT Device9::CreateVertexShader(const DWORD* function, IDirect3DVertexShader9** shader) {
    if (function == nullptr || shader == nullptr || (function[0] >> 16) != 0xFFFE)
        return D3DERR_INVALIDCALL;
    auto* s = new VertexShader9(this, function);
    std::string error;
    if (!s->Initialize(&error)) // keep the object: draws with it are skipped
        rhi::DebugLog("d3d9rhi: vertex shader translation: " + error);
    *shader = s;
    return D3D_OK;
}

HRESULT Device9::CreatePixelShader(const DWORD* function, IDirect3DPixelShader9** shader) {
    if (function == nullptr || shader == nullptr || (function[0] >> 16) != 0xFFFF)
        return D3DERR_INVALIDCALL;
    auto* s = new PixelShader9(this, function);
    std::string error;
    if (!s->Initialize(&error))
        rhi::DebugLog("d3d9rhi: pixel shader translation: " + error);
    *shader = s;
    return D3D_OK;
}

HRESULT Device9::CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** query) {
    switch (type) {
    case D3DQUERYTYPE_EVENT:
    case D3DQUERYTYPE_OCCLUSION:
    case D3DQUERYTYPE_TIMESTAMP:
    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
    case D3DQUERYTYPE_TIMESTAMPFREQ:
        break;
    default:
        return D3DERR_NOTAVAILABLE;
    }
    if (query == nullptr)
        return D3D_OK; // support check
    *query = new Query9(this, type);
    return D3D_OK;
}

// ---- state -----------------------------------------------------------------------

DeviceState& Device9::Target(std::uint32_t changes) {
    if (recording_ != nullptr)
        return recording_->state;
    Changed(changes);
    return state_;
}

namespace {
// The render states UploadConstants reads.
bool FeedsConstants(DWORD state) {
    switch (state) {
    case D3DRS_ALPHATESTENABLE:
    case D3DRS_ALPHAFUNC:
    case D3DRS_ALPHAREF:
    case D3DRS_FOGSTART:
    case D3DRS_FOGEND:
    case D3DRS_FOGCOLOR:
    case D3DRS_FOGDENSITY:
    case D3DRS_FOGENABLE:
    case D3DRS_FOGTABLEMODE:
    case D3DRS_FOGVERTEXMODE:
    case D3DRS_RANGEFOGENABLE:
    case D3DRS_CLIPPLANEENABLE:
    case D3DRS_AMBIENT:
    case D3DRS_TEXTUREFACTOR:
        return true;
    default:
        return false;
    }
}
// The world matrix only matters to the vertices.
std::uint32_t TransformChanges(int slot) {
    return slot == 24 ? kChangedVertexConstants : kChangedConstants;
}
} // namespace

HRESULT Device9::SetRenderState(D3DRENDERSTATETYPE state, DWORD value) {
    if (static_cast<unsigned>(state) >= 256)
        return D3DERR_INVALIDCALL;
    // Setting what is set already is common and costs a draw nothing.
    if (recording_ != nullptr || state_.renderStates[state] != value)
        Target(FeedsConstants(state) ? kChangedConstants : 0).renderStates[state] = value;
    if (StateMask* m = Mask())
        m->renderStates[state] = true;
    return D3D_OK;
}

HRESULT Device9::GetRenderState(D3DRENDERSTATETYPE state, DWORD* value) {
    if (value == nullptr || static_cast<unsigned>(state) >= 256)
        return D3DERR_INVALIDCALL;
    *value = state_.renderStates[state];
    return D3D_OK;
}

namespace {
int SamplerSlot(DWORD sampler) {
    if (sampler < 16)
        return static_cast<int>(sampler);
    if (sampler >= D3DVERTEXTEXTURESAMPLER0 && sampler <= D3DVERTEXTEXTURESAMPLER3)
        return 16 + static_cast<int>(sampler - D3DVERTEXTEXTURESAMPLER0);
    return -1;
}
} // namespace

HRESULT Device9::SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD value) {
    const int slot = SamplerSlot(sampler);
    if (slot < 0 || static_cast<unsigned>(type) >= 14)
        return D3DERR_INVALIDCALL;
    if (recording_ != nullptr || state_.samplerStates[slot][type] != value)
        Target(kChangedSamplers).samplerStates[slot][type] = value;
    if (StateMask* m = Mask())
        m->samplerStates[slot * 14 + type] = true;
    return D3D_OK;
}

HRESULT Device9::GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type, DWORD* value) {
    const int slot = SamplerSlot(sampler);
    if (value == nullptr || slot < 0 || static_cast<unsigned>(type) >= 14)
        return D3DERR_INVALIDCALL;
    *value = state_.samplerStates[slot][type];
    return D3D_OK;
}

HRESULT Device9::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) {
    if (stage >= 8 || static_cast<unsigned>(type) >= 33)
        return D3DERR_INVALIDCALL;
    if (recording_ != nullptr || state_.textureStageStates[stage][type] != value)
        Target(kChangedConstants).textureStageStates[stage][type] = value;
    if (StateMask* m = Mask())
        m->textureStageStates[stage * 33 + type] = true;
    return D3D_OK;
}

HRESULT Device9::GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD* value) {
    if (value == nullptr || stage >= 8 || static_cast<unsigned>(type) >= 33)
        return D3DERR_INVALIDCALL;
    *value = state_.textureStageStates[stage][type];
    return D3D_OK;
}

HRESULT Device9::SetTexture(DWORD stage, IDirect3DBaseTexture9* texture) {
    const int slot = SamplerSlot(stage);
    if (slot < 0)
        return D3DERR_INVALIDCALL;
    if (recording_ != nullptr || state_.textures[slot].Get() != texture)
        Target(0).textures[slot].Reset(texture);
    if (StateMask* m = Mask())
        m->textures[slot] = true;
    return D3D_OK;
}

HRESULT Device9::GetTexture(DWORD stage, IDirect3DBaseTexture9** texture) {
    const int slot = SamplerSlot(stage);
    if (texture == nullptr || slot < 0)
        return D3DERR_INVALIDCALL;
    *texture = state_.textures[slot].Get();
    if (*texture != nullptr)
        (*texture)->AddRef();
    return D3D_OK;
}

HRESULT Device9::SetTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* matrix) {
    const int slot = TransformSlot(state);
    if (matrix == nullptr)
        return D3DERR_INVALIDCALL;
    if (slot < 0)
        return D3D_OK; // world matrices 1..255 (vertex blending) are not emulated
    if (recording_ != nullptr ||
        std::memcmp(&state_.transforms[slot], matrix, sizeof(*matrix)) != 0)
        Target(TransformChanges(slot)).transforms[slot] = *matrix;
    if (StateMask* m = Mask())
        m->transforms[slot] = true;
    return D3D_OK;
}

HRESULT Device9::GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX* matrix) {
    const int slot = TransformSlot(state);
    if (matrix == nullptr)
        return D3DERR_INVALIDCALL;
    *matrix = slot >= 0 ? state_.transforms[slot] : Identity();
    return D3D_OK;
}

HRESULT Device9::MultiplyTransform(D3DTRANSFORMSTATETYPE state, const D3DMATRIX* matrix) {
    const int slot = TransformSlot(state);
    if (matrix == nullptr || slot < 0)
        return D3DERR_INVALIDCALL;
    const D3DMATRIX result = Multiply(*matrix, Target(0).transforms[slot]);
    return SetTransform(state, &result);
}

HRESULT Device9::SetViewport(const D3DVIEWPORT9* viewport) {
    if (viewport == nullptr)
        return D3DERR_INVALIDCALL;
    if (recording_ != nullptr || std::memcmp(&state_.viewport, viewport, sizeof(*viewport)) != 0)
        Target(kChangedConstants).viewport = *viewport;
    if (StateMask* m = Mask())
        m->viewport = true;
    return D3D_OK;
}

HRESULT Device9::GetViewport(D3DVIEWPORT9* viewport) {
    if (viewport == nullptr)
        return D3DERR_INVALIDCALL;
    *viewport = state_.viewport;
    return D3D_OK;
}

HRESULT Device9::SetMaterial(const D3DMATERIAL9* material) {
    if (material == nullptr)
        return D3DERR_INVALIDCALL;
    if (recording_ != nullptr || std::memcmp(&state_.material, material, sizeof(*material)) != 0)
        Target(kChangedVertexConstants).material = *material;
    if (StateMask* m = Mask())
        m->material = true;
    return D3D_OK;
}

HRESULT Device9::GetMaterial(D3DMATERIAL9* material) {
    if (material == nullptr)
        return D3DERR_INVALIDCALL;
    *material = state_.material;
    return D3D_OK;
}

HRESULT Device9::SetLight(DWORD index, const D3DLIGHT9* light) {
    if (light == nullptr)
        return D3DERR_INVALIDCALL;
    Target(kChangedVertexConstants).lights[index].light = *light;
    if (StateMask* m = Mask())
        m->lights.push_back(index);
    return D3D_OK;
}

HRESULT Device9::GetLight(DWORD index, D3DLIGHT9* light) {
    auto it = state_.lights.find(index);
    if (light == nullptr || it == state_.lights.end())
        return D3DERR_INVALIDCALL;
    *light = it->second.light;
    return D3D_OK;
}

HRESULT Device9::LightEnable(DWORD index, BOOL enable) {
    auto& entry = Target(kChangedVertexConstants).lights[index];
    if (entry.light.Type == 0) { // D3D9 creates a default directional light
        entry.light.Type = D3DLIGHT_DIRECTIONAL;
        entry.light.Diffuse = {1, 1, 1, 0};
        entry.light.Direction = {0, 0, 1};
    }
    entry.enabled = enable != FALSE;
    if (StateMask* m = Mask())
        m->lights.push_back(index);
    return D3D_OK;
}

HRESULT Device9::GetLightEnable(DWORD index, BOOL* enable) {
    auto it = state_.lights.find(index);
    if (enable == nullptr || it == state_.lights.end())
        return D3DERR_INVALIDCALL;
    *enable = it->second.enabled ? 128 : FALSE; // D3D9 returns 128 for TRUE
    return D3D_OK;
}

HRESULT Device9::SetClipPlane(DWORD index, const float* plane) {
    if (plane == nullptr || index >= 6)
        return D3DERR_INVALIDCALL;
    std::memcpy(Target(kChangedConstants).clipPlanes[index], plane, sizeof(float) * 4);
    return D3D_OK;
}

HRESULT Device9::GetClipPlane(DWORD index, float* plane) {
    if (plane == nullptr || index >= 6)
        return D3DERR_INVALIDCALL;
    std::memcpy(plane, state_.clipPlanes[index], sizeof(float) * 4);
    return D3D_OK;
}

HRESULT Device9::SetClipStatus(const D3DCLIPSTATUS9*) {
    return D3D_OK;
}
HRESULT Device9::GetClipStatus(D3DCLIPSTATUS9* status) {
    if (status != nullptr)
        std::memset(status, 0, sizeof(*status));
    return D3D_OK;
}
HRESULT Device9::ValidateDevice(DWORD* passes) {
    if (passes != nullptr)
        *passes = 1;
    return D3D_OK;
}
HRESULT Device9::SetPaletteEntries(UINT, const PALETTEENTRY*) {
    return D3D_OK;
}
HRESULT Device9::GetPaletteEntries(UINT, PALETTEENTRY*) {
    return D3DERR_INVALIDCALL;
}
HRESULT Device9::SetCurrentTexturePalette(UINT) {
    return D3D_OK;
}
HRESULT Device9::GetCurrentTexturePalette(UINT* palette) {
    if (palette != nullptr)
        *palette = 0;
    return D3D_OK;
}

HRESULT Device9::SetScissorRect(const RECT* rect) {
    if (rect == nullptr)
        return D3DERR_INVALIDCALL;
    Target(0).scissor = *rect;
    if (StateMask* m = Mask())
        m->scissor = true;
    return D3D_OK;
}

HRESULT Device9::GetScissorRect(RECT* rect) {
    if (rect == nullptr)
        return D3DERR_INVALIDCALL;
    *rect = state_.scissor;
    return D3D_OK;
}

HRESULT Device9::SetSoftwareVertexProcessing(BOOL) {
    return D3D_OK;
}
BOOL Device9::GetSoftwareVertexProcessing() {
    return FALSE;
}
HRESULT Device9::SetNPatchMode(float) {
    return D3D_OK;
}
float Device9::GetNPatchMode() {
    return 0.0f;
}

HRESULT Device9::SetVertexDeclaration(IDirect3DVertexDeclaration9* declaration) {
    auto* const own = static_cast<VertexDeclaration9*>(declaration);
    Target(0).declaration.Reset(own);
    Target(0).fvf = own != nullptr ? own->fvf : 0;
    if (StateMask* m = Mask())
        m->declaration = m->fvf = true;
    return D3D_OK;
}

HRESULT Device9::GetVertexDeclaration(IDirect3DVertexDeclaration9** declaration) {
    if (declaration == nullptr)
        return D3DERR_INVALIDCALL;
    *declaration = state_.declaration.Get();
    if (*declaration != nullptr)
        (*declaration)->AddRef();
    return D3D_OK;
}

HRESULT Device9::SetFVF(DWORD fvf) {
    if (fvf == 0)
        return D3D_OK;
    auto found = fvfDeclarations_.find(fvf);
    if (found == fvfDeclarations_.end()) {
        Ref<VertexDeclaration9> decl;
        decl.Attach(new VertexDeclaration9(this, FvfToDeclaration(fvf).data()));
        decl->fvf = fvf;
        found = fvfDeclarations_.emplace(fvf, decl).first;
    }
    Target(0).declaration = found->second;
    Target(0).fvf = fvf;
    if (StateMask* m = Mask())
        m->declaration = m->fvf = true;
    return D3D_OK;
}

HRESULT Device9::GetFVF(DWORD* fvf) {
    if (fvf == nullptr)
        return D3DERR_INVALIDCALL;
    *fvf = state_.fvf;
    return D3D_OK;
}

HRESULT Device9::SetVertexShader(IDirect3DVertexShader9* shader) {
    if (recording_ != nullptr || state_.vertexShader.Get() != shader)
        Target(kChangedConstants).vertexShader.Reset(static_cast<VertexShader9*>(shader));
    if (StateMask* m = Mask())
        m->vertexShader = true;
    return D3D_OK;
}

HRESULT Device9::GetVertexShader(IDirect3DVertexShader9** shader) {
    if (shader == nullptr)
        return D3DERR_INVALIDCALL;
    *shader = state_.vertexShader.Get();
    if (*shader != nullptr)
        (*shader)->AddRef();
    return D3D_OK;
}

HRESULT Device9::SetPixelShader(IDirect3DPixelShader9* shader) {
    if (recording_ != nullptr || state_.pixelShader.Get() != shader)
        Target(kChangedConstants).pixelShader.Reset(static_cast<PixelShader9*>(shader));
    if (StateMask* m = Mask())
        m->pixelShader = true;
    return D3D_OK;
}

HRESULT Device9::GetPixelShader(IDirect3DPixelShader9** shader) {
    if (shader == nullptr)
        return D3DERR_INVALIDCALL;
    *shader = state_.pixelShader.Get();
    if (*shader != nullptr)
        (*shader)->AddRef();
    return D3D_OK;
}

#define MDS_SET_CONST(member, maskMember, limit, type, width, changes)                             \
    if (data == nullptr || start + count > (limit))                                                \
        return D3DERR_INVALIDCALL;                                                                 \
    if (recording_ != nullptr ||                                                                   \
        std::memcmp(&state_.member[start], data, sizeof(type) * (width) * count) != 0)             \
        std::memcpy(&Target(changes).member[start], data, sizeof(type) * (width) * count);         \
    if (StateMask* m = Mask())                                                                     \
        for (UINT i = 0; i < count; ++i)                                                           \
            m->maskMember[start + i] = true;                                                       \
    return D3D_OK
#define MDS_GET_CONST(member, limit, type, width)                                                 \
    if (data == nullptr || start + count > (limit))                                                \
        return D3DERR_INVALIDCALL;                                                                 \
    std::memcpy(data, &state_.member[start], sizeof(type) * (width) * count);                     \
    return D3D_OK

HRESULT Device9::SetVertexShaderConstantF(UINT start, const float* data, UINT count) {
    MDS_SET_CONST(vsConstF, vsConstF, 256u, float, 4, kChangedVertexConstants);
}
HRESULT Device9::GetVertexShaderConstantF(UINT start, float* data, UINT count) {
    MDS_GET_CONST(vsConstF, 256u, float, 4);
}
HRESULT Device9::SetVertexShaderConstantI(UINT start, const int* data, UINT count) {
    MDS_SET_CONST(vsConstI, vsConstI, 16u, int, 4, kChangedVertexConstants);
}
HRESULT Device9::GetVertexShaderConstantI(UINT start, int* data, UINT count) {
    MDS_GET_CONST(vsConstI, 16u, int, 4);
}
HRESULT Device9::SetVertexShaderConstantB(UINT start, const BOOL* data, UINT count) {
    MDS_SET_CONST(vsConstB, vsConstB, 16u, BOOL, 1, kChangedVertexConstants);
}
HRESULT Device9::GetVertexShaderConstantB(UINT start, BOOL* data, UINT count) {
    MDS_GET_CONST(vsConstB, 16u, BOOL, 1);
}
HRESULT Device9::SetPixelShaderConstantF(UINT start, const float* data, UINT count) {
    MDS_SET_CONST(psConstF, psConstF, 224u, float, 4, kChangedPixelConstants);
}
HRESULT Device9::GetPixelShaderConstantF(UINT start, float* data, UINT count) {
    MDS_GET_CONST(psConstF, 224u, float, 4);
}
HRESULT Device9::SetPixelShaderConstantI(UINT start, const int* data, UINT count) {
    MDS_SET_CONST(psConstI, psConstI, 16u, int, 4, kChangedPixelConstants);
}
HRESULT Device9::GetPixelShaderConstantI(UINT start, int* data, UINT count) {
    MDS_GET_CONST(psConstI, 16u, int, 4);
}
HRESULT Device9::SetPixelShaderConstantB(UINT start, const BOOL* data, UINT count) {
    MDS_SET_CONST(psConstB, psConstB, 16u, BOOL, 1, kChangedPixelConstants);
}
HRESULT Device9::GetPixelShaderConstantB(UINT start, BOOL* data, UINT count) {
    MDS_GET_CONST(psConstB, 16u, BOOL, 1);
}

HRESULT Device9::SetStreamSource(UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset,
                                 UINT stride) {
    if (stream >= kMaxStreams)
        return D3DERR_INVALIDCALL;
    auto& s = Target(0).streams[stream];
    s.buffer.Reset(static_cast<VertexBuffer9*>(buffer));
    s.offset = offset;
    s.stride = stride;
    if (StateMask* m = Mask())
        m->streams[stream] = true;
    return D3D_OK;
}

HRESULT Device9::GetStreamSource(UINT stream, IDirect3DVertexBuffer9** buffer, UINT* offset,
                                 UINT* stride) {
    if (stream >= kMaxStreams || buffer == nullptr || offset == nullptr || stride == nullptr)
        return D3DERR_INVALIDCALL;
    const auto& s = state_.streams[stream];
    *buffer = s.buffer.Get();
    if (*buffer != nullptr)
        (*buffer)->AddRef();
    *offset = s.offset;
    *stride = s.stride;
    return D3D_OK;
}

HRESULT Device9::SetStreamSourceFreq(UINT stream, UINT divider) {
    if (stream >= kMaxStreams)
        return D3DERR_INVALIDCALL;
    Target(0).streams[stream].frequency = divider; // see InstanceCount / PrepareDraw
    return D3D_OK;
}

HRESULT Device9::GetStreamSourceFreq(UINT stream, UINT* divider) {
    if (stream >= kMaxStreams || divider == nullptr)
        return D3DERR_INVALIDCALL;
    *divider = state_.streams[stream].frequency;
    return D3D_OK;
}

HRESULT Device9::SetIndices(IDirect3DIndexBuffer9* indices) {
    Target(0).indices.Reset(static_cast<IndexBuffer9*>(indices));
    if (StateMask* m = Mask())
        m->indices = true;
    return D3D_OK;
}

HRESULT Device9::GetIndices(IDirect3DIndexBuffer9** indices) {
    if (indices == nullptr)
        return D3DERR_INVALIDCALL;
    *indices = state_.indices.Get();
    if (*indices != nullptr)
        (*indices)->AddRef();
    return D3D_OK;
}

// ---- state blocks ------------------------------------------------------------------

namespace {
// Copies what `mask` owns.  Returns what the copies changed (kChanged*).
std::uint32_t CopyState(const DeviceState& src, const StateMask& mask, DeviceState* dst) {
    const StateMask::Lists& m = mask.Entries();
    std::uint32_t changes = 0;
    for (const std::uint16_t i : m.renderStates)
        if (dst->renderStates[i] != src.renderStates[i]) {
            dst->renderStates[i] = src.renderStates[i];
            changes |= FeedsConstants(i) ? kChangedConstants : 0u;
        }
    for (const std::uint16_t i : m.samplerStates)
        if (dst->samplerStates[i / 14][i % 14] != src.samplerStates[i / 14][i % 14]) {
            dst->samplerStates[i / 14][i % 14] = src.samplerStates[i / 14][i % 14];
            changes |= kChangedSamplers;
        }
    for (const std::uint16_t i : m.textureStageStates)
        if (dst->textureStageStates[i / 33][i % 33] != src.textureStageStates[i / 33][i % 33]) {
            dst->textureStageStates[i / 33][i % 33] = src.textureStageStates[i / 33][i % 33];
            changes |= kChangedConstants;
        }
    const auto copy = [&](void* to, const void* from, std::size_t bytes, std::uint32_t change) {
        if (std::memcmp(to, from, bytes) != 0) {
            std::memcpy(to, from, bytes);
            changes |= change;
        }
    };
    for (const std::uint16_t i : m.transforms)
        copy(&dst->transforms[i], &src.transforms[i], sizeof(D3DMATRIX), TransformChanges(i));
    const auto refer = [&](auto& to, const auto& from, std::uint32_t change) {
        if (to.Get() != from.Get()) {
            to = from;
            changes |= change;
        }
    };
    for (const std::uint16_t i : m.textures)
        refer(dst->textures[i], src.textures[i], 0);
    if (mask.vertexShader)
        refer(dst->vertexShader, src.vertexShader, kChangedConstants);
    if (mask.pixelShader)
        refer(dst->pixelShader, src.pixelShader, kChangedConstants);
    if (mask.declaration)
        refer(dst->declaration, src.declaration, 0);
    if (mask.fvf)
        dst->fvf = src.fvf;
    for (const auto& run : m.vsConstF) // first register, count
        copy(dst->vsConstF[run.first], src.vsConstF[run.first], std::size_t(run.second) * 16,
             kChangedVertexConstants);
    for (const auto& run : m.psConstF)
        copy(dst->psConstF[run.first], src.psConstF[run.first], std::size_t(run.second) * 16,
             kChangedPixelConstants);
    for (const std::uint16_t i : m.vsConstI)
        copy(dst->vsConstI[i], src.vsConstI[i], 16, kChangedVertexConstants);
    for (const std::uint16_t i : m.psConstI)
        copy(dst->psConstI[i], src.psConstI[i], 16, kChangedPixelConstants);
    for (const std::uint16_t i : m.vsConstB)
        copy(&dst->vsConstB[i], &src.vsConstB[i], sizeof(BOOL), kChangedVertexConstants);
    for (const std::uint16_t i : m.psConstB)
        copy(&dst->psConstB[i], &src.psConstB[i], sizeof(BOOL), kChangedPixelConstants);
    for (const std::uint16_t i : m.streams) {
        refer(dst->streams[i].buffer, src.streams[i].buffer, 0);
        dst->streams[i].offset = src.streams[i].offset;
        dst->streams[i].stride = src.streams[i].stride;
        dst->streams[i].frequency = src.streams[i].frequency;
    }
    if (mask.indices)
        refer(dst->indices, src.indices, 0);
    if (mask.viewport)
        copy(&dst->viewport, &src.viewport, sizeof(src.viewport), kChangedConstants);
    if (mask.scissor)
        dst->scissor = src.scissor;
    if (mask.material)
        copy(&dst->material, &src.material, sizeof(src.material), kChangedVertexConstants);
    for (const DWORD l : mask.lights) {
        auto it = src.lights.find(l);
        if (it != src.lights.end()) {
            dst->lights[l] = it->second;
            changes |= kChangedVertexConstants;
        }
    }
    return changes;
}
} // namespace

void Device9::Capture(DeviceState* dst, const StateMask* mask) { CopyState(state_, *mask, dst); }

// Writes the live state even while recording (matches D3D9 closely enough).
void Device9::Apply(const DeviceState& src, const StateMask& m) {
    Changed(CopyState(src, m, &state_));
}

HRESULT Device9::CreateStateBlock(D3DSTATEBLOCKTYPE, IDirect3DStateBlock9** block) {
    if (block == nullptr)
        return D3DERR_INVALIDCALL;
    auto* b = new StateBlock9(this);
    b->mask.SetAll();
    for (const auto& light : state_.lights)
        b->mask.lights.push_back(light.first);
    b->Capture();
    *block = b;
    return D3D_OK;
}

HRESULT Device9::BeginStateBlock() {
    if (recording_ != nullptr)
        return D3DERR_INVALIDCALL;
    recording_ = new StateBlock9(this);
    return D3D_OK;
}

HRESULT Device9::EndStateBlock(IDirect3DStateBlock9** block) {
    if (recording_ == nullptr || block == nullptr)
        return D3DERR_INVALIDCALL;
    *block = recording_;
    recording_ = nullptr;
    return D3D_OK;
}

// ---- render targets ---------------------------------------------------------------

HRESULT Device9::SetRenderTarget(DWORD index, IDirect3DSurface9* surface) {
    if (index >= 4 || (index == 0 && surface == nullptr))
        return D3DERR_INVALIDCALL;
    Surface9* s = SurfaceOf(surface);
    if (surface != nullptr && (s == nullptr || s->RhiTexture() == nullptr))
        return D3DERR_INVALIDCALL;
    renderTargets_[index].Reset(s);
    if (index == 0) {
        // D3D9 resets the viewport and scissor rect to the new target.
        Changed(kChangedAll);
        state_.viewport = {0, 0, s->Width(), s->Height(), 0.0f, 1.0f};
        state_.scissor = {0, 0, static_cast<LONG>(s->Width()), static_cast<LONG>(s->Height())};
    }
    bindingsValid_ = false;
    return D3D_OK;
}

HRESULT Device9::GetRenderTarget(DWORD index, IDirect3DSurface9** surface) {
    if (index >= 4 || surface == nullptr)
        return D3DERR_INVALIDCALL;
    *surface = renderTargets_[index].Get();
    if (*surface == nullptr)
        return D3DERR_NOTFOUND;
    (*surface)->AddRef();
    return D3D_OK;
}

HRESULT Device9::SetDepthStencilSurface(IDirect3DSurface9* surface) {
    Surface9* s = SurfaceOf(surface);
    if (surface != nullptr && s == nullptr)
        return D3DERR_INVALIDCALL;
    depthStencil_.Reset(s);
    bindingsValid_ = false;
    return D3D_OK;
}

HRESULT Device9::GetDepthStencilSurface(IDirect3DSurface9** surface) {
    if (surface == nullptr)
        return D3DERR_INVALIDCALL;
    *surface = depthStencil_.Get();
    if (*surface == nullptr)
        return D3DERR_NOTFOUND;
    (*surface)->AddRef();
    return D3D_OK;
}

HRESULT Device9::GetBackBuffer(UINT, UINT index, D3DBACKBUFFER_TYPE, IDirect3DSurface9** surface) {
    if (surface == nullptr || index != 0)
        return D3DERR_INVALIDCALL;
    *surface = backBuffer_.Get();
    (*surface)->AddRef();
    return D3D_OK;
}

HRESULT Device9::BeginScene() {
    if (inScene_)
        return D3DERR_INVALIDCALL;
    inScene_ = true;
    return D3D_OK;
}

HRESULT Device9::EndScene() {
    if (!inScene_)
        return D3DERR_INVALIDCALL;
    inScene_ = false;
    return D3D_OK;
}

// D3D11/12 need equal render target and depth sizes; D3D9 allows a larger
// depth buffer.  A proxy depth buffer of the target size stands in then.
rhi::Texture* Device9::DepthFor(std::uint32_t width, std::uint32_t height, std::uint32_t samples) {
    Surface9* depth = depthStencil_.Get();
    if (depth == nullptr || depth->RhiTexture() == nullptr)
        return nullptr;
    rhi::Texture* texture = depth->RhiTexture();
    samples = (std::max)(1u, samples);
    if (texture->Desc().width == width && texture->Desc().height == height &&
        (std::max)(1u, texture->Desc().sampleCount) == samples)
        return texture;
    // D3D11/12 need the depth buffer to match the colour target exactly
    // (D3D9 allows a larger one); use a private one of the right shape.
    const auto key = std::make_tuple(depth, width, height * 32 + samples);
    auto found = proxyDepths_.find(key);
    if (found == proxyDepths_.end()) {
        rhi::TextureDesc desc = texture->Desc();
        desc.width = width;
        desc.height = height;
        desc.sampleCount = samples;
        found = proxyDepths_.emplace(key, rhi_->CreateTexture(desc, nullptr, 0)).first;
    }
    return found->second.get();
}

bool Device9::BindTargets() {
    rhi::Texture* colors[4] = {};
    rhi::RenderTargetRef refs[4] = {};
    std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < 4; ++i) {
        Surface9* s = renderTargets_[i].Get();
        if (s == nullptr)
            break;
        colors[i] = s->RhiTexture();
        refs[i] = s->TargetRef(); // cube face / mip level when the surface is one
        s->MarkGpuWritten();
        count = i + 1;
    }
    if (count == 0 || colors[0] == nullptr)
        return false;
    // Size of the target surface (a mip level is smaller than its texture).
    const UINT width = renderTargets_[0]->Width();
    const UINT height = renderTargets_[0]->Height();
    rhi::Texture* depth = DepthFor(width, height, colors[0]->Desc().sampleCount);
    auto& ctx = Context();
    bool refsChanged = false;
    for (std::uint32_t i = 0; i < 4; ++i)
        refsChanged |= refs[i].slice != boundRefs_[i].slice || refs[i].mip != boundRefs_[i].mip;
    if (!bindingsValid_ || refsChanged || std::memcmp(colors, boundColors_, sizeof(colors)) != 0 ||
        depth != boundDepth_) {
        ctx.SetRenderTargetRefs(refs, count, depth);
        std::memcpy(boundRefs_, refs, sizeof(refs));
        boundWidth_ = width;
        boundHeight_ = height;
        std::memcpy(boundColors_, colors, sizeof(colors));
        boundDepth_ = depth;
        boundTargetCount_ = count;
        bindingsValid_ = true;
        boundViewportValid_ = false;
        std::fill(std::begin(boundTextures_), std::end(boundTextures_), nullptr);
        texturesValid_ = false;
    }
    const D3DVIEWPORT9& v = state_.viewport;
    if (!boundViewportValid_ || std::memcmp(&v, &boundViewport_, sizeof(v)) != 0 ||
        std::memcmp(&state_.scissor, &boundScissor_, sizeof(RECT)) != 0) {
        rhi::Viewport vp;
        vp.x = static_cast<float>(v.X);
        vp.y = static_cast<float>(v.Y);
        vp.width = static_cast<float>(v.Width);
        vp.height = static_cast<float>(v.Height);
        vp.minDepth = v.MinZ;
        vp.maxDepth = v.MaxZ;
        ctx.SetViewport(vp);
        ctx.SetScissor(state_.scissor);
        boundViewport_ = v;
        boundScissor_ = state_.scissor;
        boundViewportValid_ = true;
    }
    return true;
}

// ---- drawing -------------------------------------------------------------------------

VertexDeclaration9* Device9::CurrentDeclaration() {
    return state_.declaration.Get();
}

void Device9::FlushResources() {
    auto& ctx = Context();
    for (auto& s : state_.streams) {
        if (s.buffer)
            s.buffer->Flush(ctx);
    }
    if (state_.indices)
        state_.indices->Flush(ctx);
}

rhi::Shader* Device9::FfpVertexShader(const FfpVertexKey& key) {
    if (rhi::Shader* recent = lastFfpVertex_.Find(key))
        return recent;
    const std::string id = "v" + key.Serialize();
    auto found = ffpShaders_.find(id);
    if (found != ffpShaders_.end())
        return lastFfpVertex_.Add(key, found->second.get());
    std::unique_ptr<rhi::Shader> shader(
        InternalShader(BuildFfpVertexHlsl(key).c_str(), rhi::ShaderStage::Vertex));
    auto* raw = shader.get();
    ffpShaders_.emplace(id, std::move(shader));
    return lastFfpVertex_.Add(key, raw);
}

rhi::Shader* Device9::FfpPixelShader(const FfpPixelKey& key) {
    if (rhi::Shader* recent = lastFfpPixel_.Find(key))
        return recent;
    const std::string id = "p" + key.Serialize();
    auto found = ffpShaders_.find(id);
    if (found != ffpShaders_.end())
        return lastFfpPixel_.Add(key, found->second.get());
    std::unique_ptr<rhi::Shader> shader(
        InternalShader(BuildFfpPixelHlsl(key).c_str(), rhi::ShaderStage::Pixel));
    auto* raw = shader.get();
    ffpShaders_.emplace(id, std::move(shader));
    return lastFfpPixel_.Add(key, raw);
}

// With multisampling DX11 / DX12 draw lines as rectangles 1.4 pixels wide, D3D9
// one pixel wide.  Widens the line in homogeneous coordinates, so parts behind
// the camera are still clipped correctly.
rhi::Shader* Device9::LineShader(D3DPRIMITIVETYPE type) {
    if ((type != D3DPT_LINELIST && type != D3DPT_LINESTRIP) || lineGsFailed_ ||
        state_.renderStates[D3DRS_MULTISAMPLEANTIALIAS] == 0 || boundTargetCount_ == 0 ||
        boundColors_[0] == nullptr || boundColors_[0]->Desc().sampleCount <= 1)
        return nullptr;
    if (lineGs_ == nullptr) {
        const std::string source =
            std::string("cbuffer MdsConstants : register(b0) { float4 c[304]; };\n") + VaryingStructHlsl() +
            "[maxvertexcount(4)]\n"
            "void main(line MDS_VARYING v[2], inout TriangleStream<MDS_VARYING> stream) {\n"
            "    float2 texel = abs(c[" + std::to_string(kConstHalfPixel) + "].xy);\n" // 1 / viewport size
            "    float3 a = float3(v[0].pos.xy / texel, v[0].pos.w);\n"
            "    float3 b = float3(v[1].pos.xy / texel, v[1].pos.w);\n"
            "    float2 n = cross(a, b).xy;\n" // normal of the line on the screen
            "    float size = length(n);\n"
            "    if (!(size > 0)) return;\n"
            "    float2 side = n / size * texel;\n" // half a pixel
            "    for (int i = 0; i < 4; ++i) {\n"
            "        MDS_VARYING o = v[i / 2];\n"
            "        o.pos.xy += ((i & 1) != 0 ? side : -side) * o.pos.w;\n"
            "        stream.Append(o);\n"
            "    }\n"
            "}\n";
        rhi::ShaderCompileRequest request = InternalRequest(source.data(), source.size(), false);
        request.target = "gs_5_0";
        rhi::ShaderCompileResult result;
        if (rhi::CompileShaderEx(request, &result))
            lineGs_ = rhi_->CreateShader(rhi::ShaderStage::Geometry, result.bytecode.data(), result.bytecode.size());
        if (lineGs_ == nullptr) {
            lineGsFailed_ = true; // lines stay a little thick
            rhi::DebugLog("d3d9rhi: line shader unavailable: " + result.messages);
        }
    }
    return lineGs_.get();
}

rhi::PipelineDesc Device9::HostPipelineDesc(rhi::Topology topology) const {
    const DWORD* rs = state_.renderStates;
    rhi::PipelineDesc d;
    d.topology = topology;
    d.blend.enable = rs[D3DRS_ALPHABLENDENABLE] != 0;
    d.blend.src = static_cast<rhi::Blend>(std::clamp<DWORD>(rs[D3DRS_SRCBLEND], 1, 15));
    d.blend.dst = static_cast<rhi::Blend>(std::clamp<DWORD>(rs[D3DRS_DESTBLEND], 1, 15));
    d.blend.op = static_cast<rhi::BlendOp>(std::clamp<DWORD>(rs[D3DRS_BLENDOP], 1, 5));
    d.blend.separateAlpha = rs[D3DRS_SEPARATEALPHABLENDENABLE] != 0;
    d.blend.srcAlpha = static_cast<rhi::Blend>(std::clamp<DWORD>(rs[D3DRS_SRCBLENDALPHA], 1, 15));
    d.blend.dstAlpha = static_cast<rhi::Blend>(std::clamp<DWORD>(rs[D3DRS_DESTBLENDALPHA], 1, 15));
    d.blend.opAlpha = static_cast<rhi::BlendOp>(std::clamp<DWORD>(rs[D3DRS_BLENDOPALPHA], 1, 5));
    // D3DBLEND_BOTHSRCALPHA (12) / BOTHINVSRCALPHA (13) are D3D9-only shorthands.
    if (rs[D3DRS_SRCBLEND] == 12) {
        d.blend.src = rhi::Blend::SrcAlpha;
        d.blend.dst = rhi::Blend::InvSrcAlpha;
    } else if (rs[D3DRS_SRCBLEND] == 13) {
        d.blend.src = rhi::Blend::InvSrcAlpha;
        d.blend.dst = rhi::Blend::SrcAlpha;
    }
    d.blend.writeMask = static_cast<std::uint8_t>(rs[D3DRS_COLORWRITEENABLE] & 0xF);
    d.raster.cull = static_cast<rhi::Cull>(std::clamp<DWORD>(rs[D3DRS_CULLMODE], 1, 3));
    d.raster.fill = rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? rhi::Fill::Wireframe : rhi::Fill::Solid;
    const float bias = AsFloat(rs[D3DRS_DEPTHBIAS]);
    d.raster.depthBias = static_cast<std::int32_t>(bias * (boundDepth_ != nullptr &&
                                                           boundDepth_->Desc().format == rhi::Format::D16_UNorm
                                                               ? 65535.0f
                                                               : 16777215.0f));
    d.raster.slopeScaledDepthBias = AsFloat(rs[D3DRS_SLOPESCALEDEPTHBIAS]);
    d.raster.scissor = rs[D3DRS_SCISSORTESTENABLE] != 0;
    auto& ds = d.depthStencil;
    ds.depthEnable = rs[D3DRS_ZENABLE] != D3DZB_FALSE;
    ds.depthWrite = rs[D3DRS_ZWRITEENABLE] != 0;
    ds.depthFunc = static_cast<rhi::Compare>(std::clamp<DWORD>(rs[D3DRS_ZFUNC], 1, 8));
    ds.stencilEnable = rs[D3DRS_STENCILENABLE] != 0;
    ds.stencilFunc = static_cast<rhi::Compare>(std::clamp<DWORD>(rs[D3DRS_STENCILFUNC], 1, 8));
    ds.stencilPass = static_cast<rhi::StencilOp>(std::clamp<DWORD>(rs[D3DRS_STENCILPASS], 1, 8));
    ds.stencilFail = static_cast<rhi::StencilOp>(std::clamp<DWORD>(rs[D3DRS_STENCILFAIL], 1, 8));
    ds.stencilDepthFail = static_cast<rhi::StencilOp>(std::clamp<DWORD>(rs[D3DRS_STENCILZFAIL], 1, 8));
    ds.stencilReadMask = static_cast<std::uint8_t>(rs[D3DRS_STENCILMASK]);
    ds.stencilWriteMask = static_cast<std::uint8_t>(rs[D3DRS_STENCILWRITEMASK]);
    d.renderTargetCount = boundTargetCount_;
    for (std::uint32_t i = 0; i < boundTargetCount_; ++i)
        d.renderTargetFormats[i] =
            boundColors_[i] != nullptr ? boundColors_[i]->Desc().format : rhi::Format::Unknown;
    d.depthStencilFormat = boundDepth_ != nullptr ? boundDepth_->Desc().format : rhi::Format::Unknown;
    d.sampleCount = boundTargetCount_ > 0 && boundColors_[0] != nullptr
                        ? (std::max)(1u, boundColors_[0]->Desc().sampleCount)
                        : 1u;
    // D3D9 ignores this state on a target without multisampling; DX11 / DX12
    // would draw lines there as rectangles, which are thicker.
    d.raster.multisample = rs[D3DRS_MULTISAMPLEANTIALIAS] != 0 && d.sampleCount > 1;
    return d;
}

rhi::Pipeline* Device9::ResolvePipeline(rhi::Shader* vs, rhi::Shader* ps,
                                        const std::vector<rhi::VertexElement>& layout,
                                        std::uint64_t layoutId, rhi::Topology topology,
                                        rhi::Shader* lineShader) {
    const DWORD* rs = state_.renderStates;
    // Everything that ends up in the pipeline, hashed field by field.
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(reinterpret_cast<std::uintptr_t>(vs));
    mix(reinterpret_cast<std::uintptr_t>(ps));
    mix(reinterpret_cast<std::uintptr_t>(lineShader));
    mix(layoutId);
    mix(static_cast<std::uint64_t>(topology));
    static const D3DRENDERSTATETYPE kStates[] = {
        D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_BLENDOP,
        D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_SRCBLENDALPHA, D3DRS_DESTBLENDALPHA,
        D3DRS_BLENDOPALPHA, D3DRS_COLORWRITEENABLE, D3DRS_CULLMODE, D3DRS_FILLMODE,
        D3DRS_DEPTHBIAS, D3DRS_SLOPESCALEDEPTHBIAS, D3DRS_SCISSORTESTENABLE, D3DRS_ZENABLE,
        D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC,
        D3DRS_STENCILPASS, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL, D3DRS_STENCILMASK,
        D3DRS_STENCILWRITEMASK, D3DRS_MULTISAMPLEANTIALIAS};
    for (auto s : kStates)
        mix(rs[s]);
    for (std::uint32_t i = 0; i < boundTargetCount_; ++i)
        mix(boundColors_[i] != nullptr ? static_cast<std::uint64_t>(boundColors_[i]->Desc().format) : 0);
    mix(boundTargetCount_);
    mix(boundDepth_ != nullptr ? static_cast<std::uint64_t>(boundDepth_->Desc().format) + 100 : 0);
    mix(boundTargetCount_ > 0 && boundColors_[0] != nullptr ? boundColors_[0]->Desc().sampleCount : 1);

    auto found = pipelines_.find(h);
    if (found != pipelines_.end())
        return found->second.get();

    rhi::PipelineDesc d = HostPipelineDesc(topology);
    d.vertexShader = vs;
    d.pixelShader = ps;
    d.inputLayout = layout;
    if (lineShader != nullptr) {
        d.geometryShader = lineShader;
        // States that only apply to triangles.
        d.raster.cull = rhi::Cull::None;
        d.raster.fill = rhi::Fill::Solid;
        d.raster.depthBias = 0;
        d.raster.slopeScaledDepthBias = 0;
    }
    stats_.pipelines++;
    auto pipeline = rhi_->CreatePipeline(d);
    auto* raw = pipeline.get();
    pipelines_.emplace(h, std::move(pipeline)); // failures are cached as nullptr
    return raw;
}

void Device9::UploadConstants(bool ffpVertex, bool ffpPixel) {
    const int ffp = (ffpVertex ? 1 : 0) | (ffpPixel ? 2 : 0);
    // Only the stages whose registers may have changed since the last draw.
    const bool stale[2] = {
        !constantsValid_[0] || uploadedFfp_ != ffp || (changes_ & kChangedVertexConstants) != 0,
        !constantsValid_[1] || uploadedFfp_ != ffp || (changes_ & kChangedPixelConstants) != 0};
    changes_ &= ~std::uint32_t(kChangedConstants);
    uploadedFfp_ = ffp;
    if (!stale[0] && !stale[1])
        return;
    rhi::Float4 regs[rhi::kMaxConstantRegisters];
    const D3DVIEWPORT9& v = state_.viewport;
    const rhi::Float4 halfPixel = {v.Width > 0 ? 1.0f / v.Width : 0.0f,
                                   v.Height > 0 ? -1.0f / v.Height : 0.0f, 0, 0};
    const DWORD* rs = state_.renderStates;
    const rhi::Float4 alphaTest = {rs[D3DRS_ALPHATESTENABLE] ? 1.0f : 0.0f,
                                   static_cast<float>(rs[D3DRS_ALPHAFUNC]),
                                   (rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f, 0};
    // Fog and user clip planes (both stages; see sm3_translator.hpp).
    rhi::Float4 fixedRegs[16] = {}; // c288..c303
    {
        const float start = AsFloat(rs[D3DRS_FOGSTART]), end = AsFloat(rs[D3DRS_FOGEND]);
        const bool perspective = state_.transforms[D3DTS_PROJECTION]._34 != 0;
        const D3DCOLOR fc = rs[D3DRS_FOGCOLOR];
        fixedRegs[0] = {((fc >> 16) & 0xFF) / 255.0f, ((fc >> 8) & 0xFF) / 255.0f,
                        (fc & 0xFF) / 255.0f, 1.0f};
        fixedRegs[1] = {start, end, AsFloat(rs[D3DRS_FOGDENSITY]),
                        end != start ? 1.0f / (end - start) : 0.0f};
        fixedRegs[2] = {rs[D3DRS_FOGENABLE] ? 1.0f : 0.0f,
                        static_cast<float>(rs[D3DRS_FOGTABLEMODE] & 3),
                        perspective ? 1.0f : 0.0f,
                        static_cast<float>(rs[D3DRS_FOGVERTEXMODE] & 3)};
        fixedRegs[3] = {rs[D3DRS_RANGEFOGENABLE] ? 1.0f : 0.0f, 0, 0, 0};
        const DWORD enabled = rs[D3DRS_CLIPPLANEENABLE];
        // Fixed function: planes are in world space; move them to clip space
        // (p_clip = inverse(View * Projection) * p_world).
        D3DMATRIX toClip{};
        const bool worldPlanes =
            ffpVertex && enabled != 0 &&
            Invert(Multiply(state_.transforms[D3DTS_VIEW], state_.transforms[D3DTS_PROJECTION]),
                   &toClip);
        for (int i = 0; i < 6; ++i) {
            if ((enabled & (1u << i)) == 0)
                continue;
            const float* p = state_.clipPlanes[i];
            if (worldPlanes) {
                const float* m = &toClip._11;
                fixedRegs[4 + i] = {m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3] * p[3],
                                    m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7] * p[3],
                                    m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11] * p[3],
                                    m[12] * p[0] + m[13] * p[1] + m[14] * p[2] + m[15] * p[3]};
            } else if (!ffpVertex) {
                fixedRegs[4 + i] = {p[0], p[1], p[2], p[3]};
            }
        }
        // ps_1_x bump environment (texbem / texbeml / bem), stages 0..3.
        float lscale[4], loffset[4];
        for (int s = 0; s < 4; ++s) {
            const DWORD* ts = state_.textureStageStates[s];
            fixedRegs[10 + s] = {AsFloat(ts[D3DTSS_BUMPENVMAT00]), AsFloat(ts[D3DTSS_BUMPENVMAT01]),
                                 AsFloat(ts[D3DTSS_BUMPENVMAT10]), AsFloat(ts[D3DTSS_BUMPENVMAT11])};
            lscale[s] = AsFloat(ts[D3DTSS_BUMPENVLSCALE]);
            loffset[s] = AsFloat(ts[D3DTSS_BUMPENVLOFFSET]);
        }
        fixedRegs[14] = {lscale[0], lscale[1], lscale[2], lscale[3]};
        fixedRegs[15] = {loffset[0], loffset[1], loffset[2], loffset[3]};
    }
    auto& ctx = Context();
    const auto commit = [&](int stage) {
        std::memcpy(&regs[kConstFogColor], fixedRegs, sizeof(fixedRegs));
        const auto shaderStage = stage == 0 ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Pixel;
        auto* last = lastConstants_[stage];
        if (!constantsValid_[stage]) {
            std::memcpy(last, regs, sizeof(regs));
            constantsValid_[stage] = true;
            ctx.SetConstants(shaderStage, 0, regs, rhi::kMaxConstantRegisters);
            return;
        }
        // Send only the span of registers that differs from the last upload.
        std::uint32_t first = 0;
        while (first < rhi::kMaxConstantRegisters &&
               std::memcmp(&regs[first], &last[first], sizeof(rhi::Float4)) == 0)
            ++first;
        if (first == rhi::kMaxConstantRegisters)
            return;
        std::uint32_t end = rhi::kMaxConstantRegisters;
        while (end > first && std::memcmp(&regs[end - 1], &last[end - 1], sizeof(rhi::Float4)) == 0)
            --end;
        std::memcpy(&last[first], &regs[first], (end - first) * sizeof(rhi::Float4));
        ctx.SetConstants(shaderStage, first, &regs[first], end - first);
    };
    const auto ints = [&](const int (*src)[4], const BOOL* bools) {
        for (int i = 0; i < 16; ++i)
            std::memcpy(&regs[kConstIntBase + i], src[i], 16);
        for (int i = 0; i < 16; ++i) {
            const std::uint32_t b = bools[i] ? 1u : 0u;
            std::memcpy(reinterpret_cast<std::uint32_t*>(&regs[kConstBoolBase + i / 4]) + (i % 4), &b, 4);
        }
    };
    const auto overlay = [&](const TranslatedShader& t) {
        for (const auto& d : t.floatDefs)
            if (d.reg < 256)
                std::memcpy(&regs[d.reg], d.value, 16);
        for (const auto& d : t.intDefs)
            if (d.reg < 16)
                std::memcpy(&regs[kConstIntBase + d.reg], d.value, 16);
        for (const auto& d : t.boolDefs)
            if (d.reg < 16) {
                const std::uint32_t b = d.value ? 1u : 0u;
                std::memcpy(reinterpret_cast<std::uint32_t*>(&regs[kConstBoolBase + d.reg / 4]) +
                                (d.reg % 4),
                            &b, 4);
            }
    };

    // ---- vertex stage ----
    std::memset(regs, 0, sizeof(regs));
    if (!stale[0]) {
    } else if (!ffpVertex) {
        std::memcpy(regs, state_.vsConstF, sizeof(state_.vsConstF));
        ints(state_.vsConstI, state_.vsConstB);
        overlay(state_.vertexShader->Translated());
    } else {
        const D3DMATRIX& world = state_.transforms[24];
        const D3DMATRIX& view = state_.transforms[D3DTS_VIEW];
        const D3DMATRIX& proj = state_.transforms[D3DTS_PROJECTION];
        const D3DMATRIX wv = Multiply(world, view);
        const D3DMATRIX wvp = Multiply(wv, proj);
        std::memcpy(&regs[kFfpWorldView], &wv, 64);
        std::memcpy(&regs[kFfpWorldViewProj], &wvp, 64);
        NormalMatrix(wv, &regs[kFfpNormalMatrix]);
        const D3DMATERIAL9& mat = state_.material;
        regs[kFfpMaterial] = ColorValue(mat.Diffuse);
        regs[kFfpMaterial + 1] = ColorValue(mat.Ambient);
        regs[kFfpMaterial + 2] = ColorValue(mat.Specular);
        regs[kFfpMaterial + 3] = ColorValue(mat.Emissive);
        regs[kFfpMaterial + 4] = {mat.Power, 0, 0, 0};
        regs[kFfpGlobalAmbient] = Color(rs[D3DRS_AMBIENT]);
        int slot = 0;
        for (const auto& entry : state_.lights) {
            if (!entry.second.enabled || slot >= 8)
                continue;
            const D3DLIGHT9& l = entry.second.light;
            const int b = kFfpLights + slot * kFfpLightStride;
            regs[b] = ColorValue(l.Diffuse);
            regs[b + 1] = ColorValue(l.Specular);
            regs[b + 2] = ColorValue(l.Ambient);
            const float p[3] = {l.Position.x, l.Position.y, l.Position.z};
            const float d[3] = {l.Direction.x, l.Direction.y, l.Direction.z};
            regs[b + 3] = {p[0] * view._11 + p[1] * view._21 + p[2] * view._31 + view._41,
                           p[0] * view._12 + p[1] * view._22 + p[2] * view._32 + view._42,
                           p[0] * view._13 + p[1] * view._23 + p[2] * view._33 + view._43, l.Range};
            regs[b + 4] = {d[0] * view._11 + d[1] * view._21 + d[2] * view._31,
                           d[0] * view._12 + d[1] * view._22 + d[2] * view._32,
                           d[0] * view._13 + d[1] * view._23 + d[2] * view._33, 0};
            regs[b + 5] = {l.Attenuation0, l.Attenuation1, l.Attenuation2, 0};
            regs[b + 6] = {std::cos(l.Theta * 0.5f), std::cos(l.Phi * 0.5f), l.Falloff, 0};
            ++slot;
        }
        for (int s = 0; s < 8; ++s)
            std::memcpy(&regs[kFfpTextureMatrix + s * 4], &state_.transforms[D3DTS_TEXTURE0 + s], 64);
        regs[kFfpViewport] = {static_cast<float>(v.X), static_cast<float>(v.Y),
                              static_cast<float>(v.Width), static_cast<float>(v.Height)};
    }
    regs[kConstHalfPixel] = halfPixel;
    regs[kConstAlphaTest] = alphaTest;
    if (stale[0])
        commit(0);
    if (!stale[1])
        return;

    // ---- pixel stage ----
    if (stale[0])
        std::memset(regs, 0, sizeof(regs));
    if (!ffpPixel) {
        std::memcpy(regs, state_.psConstF, sizeof(state_.psConstF));
        ints(state_.psConstI, state_.psConstB);
        overlay(state_.pixelShader->Translated());
    } else {
        regs[kFfpTextureFactor] = Color(rs[D3DRS_TEXTUREFACTOR]);
        for (int s = 0; s < 8; ++s)
            regs[kFfpStageConstant + s] = Color(state_.textureStageStates[s][D3DTSS_CONSTANT]);
    }
    regs[kConstHalfPixel] = halfPixel;
    regs[kConstAlphaTest] = alphaTest;
    commit(1);
}

void Device9::BindTexturesAndSamplers(bool) {
    auto& ctx = Context();
    const bool samplers = !samplersValid_ || (changes_ & kChangedSamplers) != 0;
    samplersValid_ = true;
    for (int slot = 0; slot < kMaxSamplers; ++slot) {
        const bool vertex = slot >= 16;
        const rhi::ShaderStage stage = vertex ? rhi::ShaderStage::Vertex : rhi::ShaderStage::Pixel;
        const std::uint32_t index = static_cast<std::uint32_t>(vertex ? slot - 16 : slot);
        rhi::Texture* texture = TextureOf(state_.textures[slot].Get());
        if (!texturesValid_ || boundTextures_[slot] != texture) {
            ctx.SetTexture(stage, index, texture);
            boundTextures_[slot] = texture;
        }
        if (samplers)
            ctx.SetSampler(stage, index, SamplerFromState(state_.samplerStates[slot]));
    }
    texturesValid_ = true;
    changes_ &= ~std::uint32_t(kChangedSamplers);
}

void Device9::ReportStats() {
    static const bool enabled = [] {
        char value[4] = {};
        return GetEnvironmentVariableA("MIKUDANCESTUDIO_RHI_STATS", value, sizeof(value)) > 0 &&
               value[0] == '1';
    }();
    const double now = NowMs();
    if (statsStart_ == 0)
        statsStart_ = now;
    if (now - statsStart_ < 2000.0)
        return;
    if (enabled && stats_.frames > 0) {
        const double f = static_cast<double>(stats_.frames);
        char line[512];
        std::snprintf(line, sizeof(line),
                      "stats: %.1f fps | per frame: %.0f draws (%.0f skipped), prepare %.2f ms, "
                      "present wait %.2f ms, buffer upload %.0f KB, texture upload %.0f KB, "
                      "readbacks %.1f (%.2f ms) | in %.1f s: %llu shader compiles (%.0f ms), "
                      "%llu pipelines",
                      f * 1000.0 / (now - statsStart_), stats_.draws / f, stats_.skipped / f,
                      stats_.drawMs / f, stats_.presentMs / f, stats_.bufferBytes / f / 1024.0,
                      stats_.textureBytes / f / 1024.0, stats_.readbacks / f, stats_.readbackMs / f,
                      (now - statsStart_) / 1000.0, static_cast<unsigned long long>(stats_.compiles),
                      stats_.compileMs, static_cast<unsigned long long>(stats_.pipelines));
        rhi::DebugLog(line);
    }
    stats_ = EmulationStats{};
    statsStart_ = now;
}

namespace {
// `values` holds `floats` per source vertex (more is ignored).
std::vector<float> ExpandCopies(const TangentMesh& mesh, const std::vector<float>& values, std::size_t floats) {
    std::vector<float> out;
    if (values.size() < std::size_t(mesh.sourceVertices) * floats)
        return out;
    out.resize(mesh.VertexCount() * floats);
    for (std::size_t i = 0; i < mesh.VertexCount(); ++i)
        std::memcpy(&out[i * floats], &values[mesh.origin[i] * floats], floats * sizeof(float));
    return out;
}

void ExpandVertices(const TangentMesh& mesh, const std::uint8_t* vertices, std::size_t stride,
                    std::vector<std::uint8_t>* out) {
    out->resize(mesh.VertexCount() * stride);
    for (std::size_t i = 0; i < mesh.VertexCount(); ++i)
        std::memcpy(out->data() + i * stride, vertices + mesh.origin[i] * stride, stride);
}

// The mesh of `source` in the rest pose, with the UVs it has now.
bool RestSource(const VertexFrames* frames, const TangentSource& source, std::vector<float>* storage,
                TangentSource* rest) {
    if (frames == nullptr)
        return false;
    std::vector<float> pose(source.vertexCount * 6);
    if (!frames->Rest(pose.data()))
        return false;
    storage->resize(source.vertexCount * 8);
    for (std::size_t i = 0; i < source.vertexCount; ++i) {
        std::memcpy(storage->data() + i * 8, pose.data() + i * 6, 24);
        std::memcpy(storage->data() + i * 8 + 6, source.vertices + i * source.stride + source.texcoordOffset, 8);
    }
    *rest = source;
    rest->vertices = reinterpret_cast<const std::uint8_t*>(storage->data());
    rest->stride = 32;
    rest->positionOffset = 0;
    rest->normalOffset = 12;
    rest->texcoordOffset = 24;
    return true;
}
} // namespace

// Where stream 0 keeps the data the derived attributes are computed from.
bool Device9::VertexSource(const VertexDeclaration9& decl, TangentSource* source, int* found,
                           bool contents) const {
    const StreamState& stream = state_.streams[0];
    if (!stream.buffer || stream.stride == 0 || stream.offset >= stream.buffer->Length())
        return false;
    const auto& vertices = contents ? stream.buffer->Data() : stream.buffer->LastData();
    *found = 0;
    for (const auto& e : decl.Elements()) {
        if (e.Stream != 0 || e.UsageIndex != 0)
            continue;
        const bool float3 = e.Type == D3DDECLTYPE_FLOAT3 || e.Type == D3DDECLTYPE_FLOAT4;
        if (e.Usage == D3DDECLUSAGE_POSITION && float3 && e.Offset + 12u <= stream.stride) {
            source->positionOffset = e.Offset;
            *found |= 1;
        } else if (e.Usage == D3DDECLUSAGE_NORMAL && float3 && e.Offset + 12u <= stream.stride) {
            source->normalOffset = e.Offset;
            *found |= 2;
        } else if (e.Usage == D3DDECLUSAGE_TEXCOORD && (float3 || e.Type == D3DDECLTYPE_FLOAT2) &&
                   e.Offset + 8u <= stream.stride) {
            source->texcoordOffset = e.Offset;
            *found |= 4;
        }
    }
    source->stride = stream.stride;
    source->vertices = vertices.data() + stream.offset;
    source->vertexCount = (vertices.size() - stream.offset) / stream.stride;
    return source->vertexCount != 0;
}

// The skinning of the bound model, when `source` is its whole vertex buffer.
const VertexFrames* Device9::FramesOf(const TangentSource& source) const {
    const StreamState& stream = state_.streams[0];
    const VertexBuffer9* vertices = stream.buffer.Get();
    return vertices != nullptr && vertices->frames && stream.offset == 0 && source.baseVertex == 0 &&
                   source.vertexCount == vertices->frameVertices
               ? vertices->frames.get()
               : nullptr;
}

// False when a UV morph turned triangles over since the frames were built.
bool Device9::TangentsFit(TangentState& state, const TangentSource& source, std::uint64_t revision) {
    if (state.uvRevision == revision)
        return true;
    state.uvRevision = revision;
    const TangentMesh::Uvs uvs = state.mesh.CompareUvs(source);
    if (uvs != TangentMesh::Uvs::Same)
        state.rest.clear(); // the tangents follow the UVs
    return uvs != TangentMesh::Uvs::Turned;
}

// The frames of the bound mesh.  `source` carries the index list.
TangentState* Device9::TangentsFor(const TangentSource& source, std::uint64_t layout) {
    IndexBuffer9* indices = state_.indices.Get();
    VertexBuffer9* vertices = state_.streams[0].buffer.Get();
    // A tessellated mesh was built from its copies: keep using those.
    if (PreTessState* tess = indices->preTess.get();
        tess != nullptr && tess->frames && vertices == tess->main.Get() && source.baseVertex == 0 &&
        source.vertexCount == tess->originalVertices)
        return tess->frames.get();
    std::uint64_t key = 1469598103934665603ull;
    for (const std::uint64_t v : {indices->revision, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(vertices)),
                                  layout, static_cast<std::uint64_t>(source.vertexCount),
                                  static_cast<std::uint64_t>(source.baseVertex)})
        key = (key ^ v) * 1099511628211ull;
    if (!indices->tangents || indices->tangents->key != key ||
        !TangentsFit(*indices->tangents, source, vertices->revision)) {
        auto state = std::make_shared<TangentState>();
        state->key = key;
        state->serial = ++tangentSerial_;
        state->uvRevision = vertices->revision;
        std::vector<float> storage;
        TangentSource rest;
        state->mesh.Build(RestSource(FramesOf(source), source, &storage, &rest) ? rest : source);
        indices->tangents = std::move(state);
    }
    return indices->tangents.get();
}

bool Device9::WantsTangent(const VertexDeclaration9& decl) const {
    if (decl.Has(D3DDECLUSAGE_TANGENT, 0))
        return false;
    if (nativePass_ != nullptr)
        return nativePass_->InputType("TANGENT", 0) >= 0;
    if (!state_.vertexShader)
        return false;
    for (const auto& in : state_.vertexShader->Translated().inputs)
        if (in.usage == D3DDECLUSAGE_TANGENT && in.usageIndex == 0)
            return true;
    return false;
}

// The vertex copies the current draw needs, with their buffers up to date.
TangentState* Device9::SplitFor(D3DPRIMITIVETYPE type, INT baseVertex, UINT startIndex) {
    const StreamState& stream = state_.streams[0];
    if (type != D3DPT_TRIANGLELIST || baseVertex != 0 || startIndex % 3 != 0 || upActive_ ||
        InstanceCount() > 0 || !stream.buffer || stream.offset != 0)
        return nullptr;
    VertexDeclaration9* decl = CurrentDeclaration();
    if (decl == nullptr || !WantsTangent(*decl))
        return nullptr;
    for (const auto& e : decl->Elements())
        if (e.Stream != 0)
            return nullptr; // other streams have no copies
    TangentSource source;
    int found = 0;
    if (!VertexSource(*decl, &source, &found) || found != 7)
        return nullptr;
    const auto& data = state_.indices->Data();
    source.index32 = state_.indices->indexFormat == D3DFMT_INDEX32;
    source.indices = data.data();
    source.indexCount = data.size() / (source.index32 ? 4 : 2);
    std::uint64_t layout = 1469598103934665603ull;
    for (const std::uint64_t v : {std::uint64_t(source.stride), std::uint64_t(stream.offset),
                                  std::uint64_t(source.positionOffset), std::uint64_t(source.normalOffset),
                                  std::uint64_t(source.texcoordOffset)})
        layout = (layout ^ v) * 1099511628211ull;
    TangentState* state = TangentsFor(source, layout);
    if (state == nullptr || !state->mesh.Splits())
        return nullptr;
    if (!state->indices) {
        const std::size_t bytes = state->mesh.indices.size() * 4;
        state->indices = rhi_->CreateBuffer({bytes, rhi::BindIndex, rhi::Usage::Default}, nullptr);
        if (!state->indices)
            return nullptr;
        Context().UpdateBuffer(state->indices.get(), state->mesh.indices.data(), bytes);
    }
    const std::uint64_t vertexKey = stream.buffer->revision + 1;
    if (!state->vertices || state->vertexKey != vertexKey) {
        const std::size_t bytes = state->mesh.VertexCount() * source.stride;
        ExpandVertices(state->mesh, source.vertices, source.stride, &state->vertexData);
        if (!state->vertices) {
            state->vertices = rhi_->CreateBuffer({bytes, rhi::BindVertex, rhi::Usage::Dynamic}, nullptr);
            if (!state->vertices)
                return nullptr;
        }
        Context().UpdateBuffer(state->vertices.get(), state->vertexData.data(), bytes);
        stats_.bufferBytes += bytes;
        state->vertexKey = vertexKey;
    }
    return state;
}

HRESULT Device9::DrawSplit(TangentState& state, UINT startIndex, UINT primitiveCount) {
    if (std::size_t(startIndex) + std::size_t(primitiveCount) * 3 > state.mesh.indices.size())
        return D3DERR_INVALIDCALL;
    splitDraw_ = &state;
    triangleListDraw_ = true;
    drawBaseVertex_ = 0;
    if (RebuildsIndices(D3DPT_TRIANGLELIST)) { // adjacency for the geometry shader
        const std::vector<std::uint32_t> source(state.mesh.indices.begin() + startIndex,
                                                state.mesh.indices.begin() + startIndex + primitiveCount * 3);
        std::vector<std::uint32_t> list;
        BuildIndexList(D3DPT_TRIANGLELIST, source, state.vertexData.data(), state.vertexData.size(),
                       state_.streams[0].stride, 0, &list);
        if (PrepareDraw(D3DPT_TRIANGLELIST))
            DrawList(list);
    } else if (PrepareDraw(D3DPT_TRIANGLELIST)) {
        Context().DrawIndexed(primitiveCount * 3, startIndex, 0);
    }
    triangleListDraw_ = false;
    splitDraw_ = nullptr;
    return D3D_OK;
}

// A list built on the CPU, through the transient index buffer.
void Device9::DrawList(const std::vector<std::uint32_t>& list) {
    const std::size_t bytes = list.size() * 4;
    if (upIndices_ == nullptr || upIndexCapacity_ < bytes) {
        upIndexCapacity_ = std::max<std::size_t>(bytes, 64 * 1024);
        upIndices_ = rhi_->CreateBuffer({upIndexCapacity_, rhi::BindIndex, rhi::Usage::Dynamic}, nullptr);
    }
    auto& ctx = Context();
    ctx.UpdateBuffer(upIndices_.get(), list.data(), bytes);
    ctx.SetIndexBuffer(upIndices_.get(), rhi::Format::R32_UInt, 0);
    ctx.DrawIndexed(static_cast<std::uint32_t>(list.size()), 0, 0);
}

// TANGENT0 of the current pose: the rest pose's tangents turned by the bones
// when the skinning is known, otherwise computed from the vertices.
void Device9::PoseTangents(TangentState& state, const TangentSource& source, std::vector<float>* out) {
    if (const VertexFrames* frames = FramesOf(source)) {
        if (state.rest.empty()) {
            std::vector<float> storage;
            TangentSource rest;
            if (RestSource(frames, source, &storage, &rest))
                state.mesh.Compute(rest, &state.rest);
        }
        out->resize(state.rest.size());
        if (!state.rest.empty() &&
            frames->Rotate(state.rest.data(), state.mesh.origin.data(), state.mesh.origin.size(), out->data())) {
            AlignToNormals(source, state.mesh.origin.data(), out);
            return;
        }
    }
    state.mesh.Compute(source, out);
}

// TANGENT1: the direction of the bones along the surface; w is how much of it
// lies in the surface.  Meshes without bones take their vertical axis.
void Device9::BoneTangents(const TangentSource& source, std::vector<float>* out) {
    const VertexFrames* frames = FramesOf(source);
    const auto project = [](const TangentSource& s, const std::vector<float>& axes, std::vector<float>* tangents) {
        tangents->resize(s.vertexCount * 4);
        ParallelFor(static_cast<int>(s.vertexCount), [&](int i) {
            float n[3], *t = tangents->data() + std::size_t(i) * 4;
            std::memcpy(n, s.vertices + std::size_t(i) * s.stride + s.normalOffset, 12);
            const float* axis = axes.data() + std::size_t(i) * 3;
            const auto length = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
            const float nl = length(n), al = length(axis);
            float along = 0;
            for (int k = 0; k < 3; ++k) {
                t[k] = al > 1e-6f ? axis[k] / al : 0.0f;
                n[k] = nl > 0 ? n[k] / nl : 0.0f;
                along += t[k] * n[k];
            }
            for (int k = 0; k < 3; ++k)
                t[k] -= n[k] * along;
            t[3] = (std::min)(length(t), 1.0f);
        });
        AlignToNormals(s, nullptr, tangents);
    };
    if (frames != nullptr) {
        std::vector<float>& rest = state_.streams[0].buffer->boneRest;
        if (rest.empty()) {
            std::vector<float> pose(source.vertexCount * 6), axes(source.vertexCount * 3);
            if (frames->Rest(pose.data()) && frames->BoneAxes(axes.data())) {
                TangentSource s;
                s.vertices = reinterpret_cast<const std::uint8_t*>(pose.data());
                s.vertexCount = source.vertexCount;
                s.stride = 24;
                s.normalOffset = 12;
                project(s, axes, &rest);
            }
        }
        out->resize(rest.size());
        if (!rest.empty() && frames->Rotate(rest.data(), nullptr, source.vertexCount, out->data())) {
            AlignToNormals(source, nullptr, out);
            return;
        }
    }
    std::vector<float> up(source.vertexCount * 3, 0.0f);
    for (std::size_t i = 0; i < source.vertexCount; ++i)
        up[i * 3 + 1] = 1.0f;
    project(source, up, out);
}

// Normals that hold an outline together: the model's own, turned with the bones.
bool Device9::SmoothNormalsOf(const TangentSource& source, std::vector<float>* out) {
    const VertexFrames* frames = FramesOf(source);
    if (frames == nullptr)
        return false;
    std::vector<float>& rest = state_.streams[0].buffer->smoothRest;
    if (rest.size() != source.vertexCount * 4) {
        std::vector<float> normals(source.vertexCount * 3);
        if (!frames->SmoothNormals(normals.data()))
            return false;
        rest.assign(source.vertexCount * 4, 0.0f);
        for (std::size_t i = 0; i < source.vertexCount; ++i)
            std::memcpy(&rest[i * 4], &normals[i * 3], 12);
    }
    std::vector<float> turned(rest.size());
    if (!frames->Rotate(rest.data(), nullptr, source.vertexCount, turned.data()))
        return false;
    out->resize(source.vertexCount * 3);
    for (std::size_t i = 0; i < source.vertexCount; ++i) {
        const float* n = &turned[i * 4];
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int k = 0; k < 3; ++k)
            (*out)[i * 3 + k] = length > 1e-6f ? n[k] / length : n[k];
    }
    return true;
}

bool Device9::SkinVertices(IDirect3DVertexBuffer9* mainVertices, IDirect3DVertexBuffer9* edgeVertices,
                           const SkinningInput& input) {
    auto* main = static_cast<VertexBuffer9*>(mainVertices);
    auto* edge = static_cast<VertexBuffer9*>(edgeVertices);
    if (main == nullptr || edge == nullptr || main == edge || input.vertexCount == 0 || input.vertices == nullptr ||
        input.moving == nullptr || input.movingFloats < 5 || input.bones == nullptr || input.materials == nullptr ||
        input.materialCount == 0 || !input.cpu)
        return false;
    const std::uint64_t stride = (std::uint64_t(input.movingFloats) + 3) * 4;
    if (main->Length() != stride * input.vertexCount || edge->Length() != std::uint64_t(16) * input.vertexCount)
        return false;
    if (!main->skin || main->skin != edge->skin) {
        auto state = std::make_shared<SkinState>();
        VertexBuffer9* buffers[2] = {main, edge};
        for (int i = 0; i < 2; ++i) {
            if (buffers[i]->Skinned())
                buffers[i]->skin->FillCopies(false);
            if (buffers[i]->skin)
                buffers[i]->skin->copies[buffers[i]->skinPart] = nullptr;
            buffers[i]->skin = state;
            buffers[i]->skinPart = i;
            state->copies[i] = const_cast<std::uint8_t*>(buffers[i]->LastData().data());
            state->copyBytes[i] = buffers[i]->LastData().size();
        }
    }
    SkinState& state = *main->skin;
    if (state.cpuTurns > 0) {
        --state.cpuTurns;
        return false;
    }
    if (timingEnabled_)
        TimeSection("GPU skinning");
    std::uint32_t color = 0; // the CPU copy has it, whatever the pose
    std::memcpy(&color, edge->LastData().data() + 12, 4);
    std::uint64_t uploaded = 0;
    bool done = skinner_.Run(*rhi_, Context(), state, input, static_cast<std::uint32_t>(stride),
                             color, &uploaded);
    if (done && !state.checked) {
        // Once per model: a driver that gets it wrong leaves the model to the CPU.
        done = Skinner::Agrees(*rhi_, state, input, static_cast<std::uint32_t>(stride));
        state.checked = true;
    }
    stats_.bufferBytes += uploaded;
    InvalidateBindings(); // D3D11 dropped the render targets
    if (!done) {
        state.cpuTurns = 1 << 30;
        return false;
    }
    state.active = true;
    state.stale = true;
    state.cpu = input.cpu;
    main->skinLeft = edge->skinLeft = false;
    main->revision = NextId();
    edge->revision = NextId();
    return true;
}

void Device9::Derive(DerivedAttribute attribute, int type, const VertexDeclaration9& decl,
                     DerivedBinding* binding) {
    const DerivedInput& input = kDerivedInputs[attribute];
    const StreamState& stream = state_.streams[0];
    if (decl.Has(input.usage, input.index) || upActive_ || !stream.buffer || stream.stride == 0)
        return;
    TangentSource source;
    int found = 0; // 1 position, 2 normal, 4 texcoord
    const bool copied = preTessDraw_ != nullptr || splitDraw_ != nullptr;
    const bool skinnedNormals = attribute == kDerivedSmoothNormal && stream.buffer->Skinned() &&
                                stream.buffer->skinPart == 0 && stream.offset == 0 && !copied;
    const bool contents = attribute == kDerivedTangent || attribute == kDerivedPrevPosition ||
                          attribute == kDerivedBoneTangent || (attribute == kDerivedSmoothNormal && !skinnedNormals);
    if (!VertexSource(decl, &source, &found, contents))
        return;

    const int need = attribute == kDerivedTangent        ? 7
                     : attribute == kDerivedSmoothNormal ? 3
                     : attribute == kDerivedPrevPosition ? 1
                     : attribute == kDerivedBoneTangent  ? 2
                                                         : 0;
    if ((found & need) != need)
        return;
    if (skinnedNormals) { // the compute shader wrote them with the vertices
        binding->buffer[attribute] = stream.buffer->skin->smooth.buffer.get();
        binding->format[attribute] = rhi::Format::RGB32_Float;
        binding->stride[attribute] = input.floats * sizeof(float);
        return;
    }
    const bool usesTriangles = attribute == kDerivedTangent || attribute == kDerivedSmoothNormal;
    if (usesTriangles) {
        if (!triangleListDraw_ || !state_.indices)
            return;
        const auto& indices = state_.indices->Data();
        source.index32 = state_.indices->indexFormat == D3DFMT_INDEX32;
        source.indices = indices.data();
        source.indexCount = indices.size() / (source.index32 ? 4 : 2);
        source.baseVertex = drawBaseVertex_;
    }

    const auto hash = [](std::initializer_list<std::uint64_t> values) {
        std::uint64_t h = 1469598103934665603ull;
        for (std::uint64_t v : values)
            h = (h ^ v) * 1099511628211ull;
        return h;
    };
    const std::uint64_t layout = hash({source.stride, stream.offset, source.positionOffset,
                                       source.normalOffset, source.texcoordOffset});
    TangentState* tangents = nullptr;
    if (attribute == kDerivedTangent) {
        tangents = TangentsFor(source, layout);
        if (tangents == nullptr)
            return;
    }
    if (!stream.buffer->derived)
        stream.buffer->derived = std::make_unique<DerivedData>();
    DerivedData& data = *stream.buffer->derived;
    DerivedCache& cache = data.slot[attribute];
    const rhi::Format format = input.floats == 4   ? rhi::Format::RGBA32_Float
                               : input.floats == 3 ? rhi::Format::RGB32_Float
                               : attribute == kDerivedIndex && type != 0 ? rhi::Format::R32_UInt
                                                                         : rhi::Format::R32_Float;
    std::uint64_t key = 0;
    switch (attribute) {
    case kDerivedTangent:
    case kDerivedSmoothNormal:
        key = hash({layout, stream.buffer->revision, state_.indices->revision,
                    tangents != nullptr ? tangents->serial : 0,
                    static_cast<std::uint64_t>(drawBaseVertex_)});
        break;
    case kDerivedPrevPosition:
        key = hash({layout, frameNumber_});
        break;
    case kDerivedBoneTangent:
        key = hash({layout, stream.buffer->revision});
        break;
    default:
        key = hash({layout, static_cast<std::uint64_t>(format)});
        break;
    }

    const bool keep = state_.indices && (state_.indices->preTess != nullptr || state_.indices->tangents != nullptr);
    if (!cache.buffer || cache.key != key || (copied && cache.cpu.empty())) {
        std::vector<float>& out = derivedScratch_;
        if (attribute == kDerivedTangent) {
            PoseTangents(*tangents, source, &out);
        } else if (attribute == kDerivedBoneTangent) {
            BoneTangents(source, &out);
        } else if (attribute == kDerivedSmoothNormal) {
            if (!SmoothNormalsOf(source, &out))
                ComputeSmoothNormals(source, &out);
        } else if (attribute == kDerivedIndex) {
            out.resize(source.vertexCount);
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (format == rhi::Format::R32_UInt) {
                    const std::uint32_t value = static_cast<std::uint32_t>(i);
                    std::memcpy(&out[i], &value, sizeof(value));
                } else {
                    out[i] = static_cast<float>(i);
                }
            }
        } else if (attribute == kDerivedEdgeScale) {
            DWORD bytes = 0;
            stream.buffer->GetPrivateData(kVertexEdgeScaleData, nullptr, &bytes);
            const std::size_t first = stream.offset / stream.stride;
            std::vector<float> all(bytes / sizeof(float));
            if (all.empty() ||
                FAILED(stream.buffer->GetPrivateData(kVertexEdgeScaleData, all.data(), &bytes)))
                return; // not a model's buffer
            out.assign(source.vertexCount, 0.0f);
            for (std::size_t i = 0; i < out.size() && first + i < all.size(); ++i)
                out[i] = all[first + i];
        } else { // previous position
            out.resize(source.vertexCount * 3);
            for (std::size_t i = 0; i < source.vertexCount; ++i)
                std::memcpy(&out[i * 3], source.vertices + i * source.stride + source.positionOffset,
                            12);
            if (data.positionLayout != layout || data.current.size() != out.size())
                data.current = out; // first frame: no motion
            data.previous = std::move(data.current);
            data.current = out;
            data.positionLayout = layout;
            data.frame = frameNumber_;
            out = data.previous;
        }
        const std::size_t bytes = out.size() * sizeof(float);
        if (!cache.buffer || cache.capacity != bytes) {
            cache.buffer = rhi_->CreateBuffer({bytes, rhi::BindVertex, rhi::Usage::Dynamic}, nullptr);
            cache.capacity = bytes;
            if (!cache.buffer)
                return;
        }
        Context().UpdateBuffer(cache.buffer.get(), out.data(), bytes);
        stats_.bufferBytes += bytes;
        cache.key = key;
        if (keep)
            cache.cpu = out;
        else
            cache.cpu.clear();
    }
    rhi::Buffer* buffer = cache.buffer.get();
    // Values per source vertex also go to that vertex's copies.
    if (splitDraw_ != nullptr && cache.cpu.size() < splitDraw_->mesh.VertexCount() * input.floats) {
        const std::size_t bytes = splitDraw_->mesh.VertexCount() * input.floats * sizeof(float);
        const std::uint64_t splitKey = hash({cache.key, splitDraw_->serial});
        if (!cache.split || cache.splitKey != splitKey || cache.splitCapacity != bytes) {
            const std::vector<float> expanded = ExpandCopies(splitDraw_->mesh, cache.cpu, input.floats);
            if (expanded.empty())
                return;
            if (!cache.split || cache.splitCapacity != bytes) {
                cache.split = rhi_->CreateBuffer({bytes, rhi::BindVertex, rhi::Usage::Dynamic}, nullptr);
                cache.splitCapacity = bytes;
                if (!cache.split)
                    return;
            }
            Context().UpdateBuffer(cache.split.get(), expanded.data(), bytes);
            stats_.bufferBytes += bytes;
            cache.splitKey = splitKey;
        }
        buffer = cache.split.get();
    }
    if (preTessDraw_ != nullptr) {
        bool dispatched = false;
        buffer = PreTessDerived(attribute, cache, &dispatched);
        if (dispatched) { // D3D11 dropped the render targets
            bindingsValid_ = false;
            BindTargets();
        }
        if (buffer == nullptr)
            return;
    }
    binding->buffer[attribute] = buffer;
    binding->format[attribute] = format;
    binding->stride[attribute] = input.floats * sizeof(float);
}

void Device9::AppendDerived(const DerivedBinding& binding,
                            std::vector<rhi::VertexElement>* layout) const {
    for (int i = 0; i < kDerivedCount; ++i) {
        if (binding.buffer[i] == nullptr)
            continue;
        rhi::VertexElement e;
        e.semantic = kDerivedInputs[i].semantic;
        e.semanticIndex = kDerivedInputs[i].index;
        e.format = binding.format[i];
        e.offset = 0;
        e.stream = rhi::kDerivedStream + i;
        layout->push_back(e);
    }
}

// Every draw sets every derived slot, so none keeps a stale buffer.
void Device9::BindDerived(const DerivedBinding& binding) {
    for (int i = 0; i < kDerivedCount; ++i)
        Context().SetVertexBuffer(rhi::kDerivedStream + i, binding.buffer[i], binding.stride[i], 0);
}

bool Device9::PrepareDraw(D3DPRIMITIVETYPE type) {
    const double start = NowMs();
    struct Timer {
        Device9* self;
        double start;
        ~Timer() {
            self->stats_.draws++;
            self->stats_.drawMs += NowMs() - start;
        }
    } timer{this, start};
    // Each distinct reason is reported once, so a broken state does not flood the log.
    const auto skip = [this](const char* reason) {
        stats_.skipped++;
        if (reportedSkips_.insert(reason).second)
            rhi::DebugLog(std::string("d3d9rhi: draw skipped: ") + reason);
        return false;
    };
    VertexDeclaration9* decl = CurrentDeclaration();
    if (decl == nullptr)
        return skip("no vertex declaration or FVF");
    ResolveAutoGenMips(); // before targets are bound: it replaces them
    if (!BindTargets())
        return skip("no render target bound");
    FlushResources();

    if (timingEnabled_) {
        if (nativePass_ != nullptr) {
            const char* label = nativePass_->Label();
            TimeSection(label != nullptr ? label : "SM5/SM6 effect");
        } else {
            const std::string* label = nullptr;
            for (std::uint64_t hash : {state_.pixelShader ? state_.pixelShader->FunctionHash() : 0ull,
                                       state_.vertexShader ? state_.vertexShader->FunctionHash() : 0ull}) {
                auto found = hash != 0 ? shaderLabels_.find(hash) : shaderLabels_.end();
                if (label == nullptr && found != shaderLabels_.end())
                    label = &found->second;
            }
            static const std::string kFixed = "MMD (fixed function)", kShader = "MMD / other shaders";
            TimeSection(label != nullptr ? *label
                        : (!state_.vertexShader && !state_.pixelShader) ? kFixed
                                                                        : kShader);
        }
    }
    if (nativePass_ != nullptr) {
        auto& ctx = Context();
        // D3D9-bound textures / samplers first: slots the pass does not bind
        // itself keep them (MMD's self-shadow buffer at s0, MMDSamp0..2).
        BindTexturesAndSamplers(false);
        // The host has 16 slots; drop what an earlier effect pass bound above them.
        for (const auto stage : {rhi::ShaderStage::Pixel, rhi::ShaderStage::Geometry,
                                 rhi::ShaderStage::Hull, rhi::ShaderStage::Domain}) {
            if (stage != rhi::ShaderStage::Pixel && !nativePass_->UsesStage(stage))
                continue;
            for (std::uint32_t slot = rhi::kHostTextureSlots; slot < rhi::kMaxPixelTextures; ++slot)
                ctx.SetTexture(stage, slot, nullptr);
        }
        // Geometry / hull / domain shaders inherit the pixel stage's slots, so
        // `Texture2D Shadow : register(t0);` reads the same texture everywhere.
        for (const auto stage : {rhi::ShaderStage::Geometry, rhi::ShaderStage::Hull,
                                 rhi::ShaderStage::Domain}) {
            if (!nativePass_->UsesStage(stage))
                continue;
            for (std::uint32_t slot = 0; slot < rhi::kHostTextureSlots; ++slot) {
                ctx.SetTexture(stage, slot, TextureOf(state_.textures[slot].Get()));
                ctx.SetSampler(stage, slot, SamplerFromState(state_.samplerStates[slot]));
            }
        }
        // Device states the pass inherits unless it sets them itself.
        const rhi::Float4 hostBlend = Color(state_.renderStates[D3DRS_BLENDFACTOR]);
        ctx.SetBlendFactor(&hostBlend.x);
        ctx.SetStencilRef(state_.renderStates[D3DRS_STENCILREF]);
        DerivedBinding derived;
        for (int i = 0; i < kDerivedCount; ++i) {
            const int inputType =
                nativePass_->InputType(kDerivedInputs[i].semantic, kDerivedInputs[i].index);
            if (inputType >= 0)
                Derive(static_cast<DerivedAttribute>(i), inputType, *decl, &derived);
        }
        derivedLayout_ = decl->RhiElements();
        AppendDerived(derived, &derivedLayout_);
        // The pass binds its own pipeline/constants/textures.
        constantsValid_[0] = constantsValid_[1] = false;
        texturesValid_ = samplersValid_ = false;
        if (!nativePass_->Apply(ctx, HostPipelineDesc(ToTopology(type)), derivedLayout_))
            return skip("SM6 effect pass could not be applied");
        BindDerived(derived);
        for (UINT i = 0; i < kMaxStreams; ++i) {
            const auto& s = state_.streams[i];
            if (i == 0 && upActive_)
                ctx.SetVertexBuffer(0, upVertices_.get(), upStride_, 0);
            else if (i == 0 && preTessDraw_ != nullptr)
                ctx.SetVertexBuffer(0, preTessDraw_->vertices[preTessStream_].output.get(), s.stride, 0);
            else if (i == 0 && splitDraw_ != nullptr)
                ctx.SetVertexBuffer(0, splitDraw_->vertices.get(), s.stride, 0);
            else
                ctx.SetVertexBuffer(i, s.buffer ? s.buffer->RhiBuffer() : nullptr, s.stride, s.offset);
        }
        if (preTessDraw_ != nullptr)
            ctx.SetIndexBuffer(preTessDraw_->indices.get(), rhi::Format::R32_UInt, 0);
        else if (splitDraw_ != nullptr)
            ctx.SetIndexBuffer(splitDraw_->indices.get(), rhi::Format::R32_UInt, 0);
        else if (state_.indices && state_.indices->RhiBuffer() != nullptr)
            ctx.SetIndexBuffer(state_.indices->RhiBuffer(),
                               state_.indices->indexFormat == D3DFMT_INDEX32 ? rhi::Format::R32_UInt
                                                                             : rhi::Format::R16_UInt,
                               0);
        return true;
    }

    // Shaders
    rhi::Shader* vs = nullptr;
    rhi::Shader* ps = nullptr;
    DerivedBinding derived;
    const bool ffpVertex = !state_.vertexShader;
    const bool ffpPixel = !state_.pixelShader;
    if (!ffpVertex) {
        const auto& t = state_.vertexShader->Translated();
        std::vector<InputKind>& kinds = inputKinds_;
        kinds.clear();
        for (const auto& in : t.inputs) {
            if (kinds.size() <= in.reg)
                kinds.resize(in.reg + 1, InputKind::Float);
            kinds[in.reg] = decl->Has(in.usage, in.usageIndex) ? decl->KindFor(in.usage, in.usageIndex)
                                                               : InputKind::Missing;
            for (int i = 0; i < kDerivedCount && kinds[in.reg] == InputKind::Missing; ++i) {
                if (in.usage != kDerivedInputs[i].usage || in.usageIndex != kDerivedInputs[i].index)
                    continue;
                Derive(static_cast<DerivedAttribute>(i), 0, *decl, &derived);
                if (derived.buffer[i] != nullptr)
                    kinds[in.reg] = InputKind::Float;
            }
        }
        vs = state_.vertexShader->Compiled(kinds, nullptr);
    } else {
        FfpVertexKey key;
        key.positionT = decl->Has(D3DDECLUSAGE_POSITIONT, 0);
        key.hasNormal = decl->Has(D3DDECLUSAGE_NORMAL, 0);
        key.hasColor0 = decl->Has(D3DDECLUSAGE_COLOR, 0);
        key.hasColor1 = decl->Has(D3DDECLUSAGE_COLOR, 1);
        for (BYTE i = 0; i < 8; ++i)
            key.texCoordSize[i] = decl->ComponentsFor(D3DDECLUSAGE_TEXCOORD, i);
        const DWORD* rs = state_.renderStates;
        key.lighting = rs[D3DRS_LIGHTING] != 0;
        key.normalizeNormals = rs[D3DRS_NORMALIZENORMALS] != 0;
        key.localViewer = rs[D3DRS_LOCALVIEWER] != 0;
        key.specularEnable = rs[D3DRS_SPECULARENABLE] != 0;
        key.colorVertex = rs[D3DRS_COLORVERTEX] != 0;
        key.diffuseSource = static_cast<std::uint8_t>(rs[D3DRS_DIFFUSEMATERIALSOURCE]);
        key.ambientSource = static_cast<std::uint8_t>(rs[D3DRS_AMBIENTMATERIALSOURCE]);
        key.specularSource = static_cast<std::uint8_t>(rs[D3DRS_SPECULARMATERIALSOURCE]);
        key.emissiveSource = static_cast<std::uint8_t>(rs[D3DRS_EMISSIVEMATERIALSOURCE]);
        int slot = 0;
        for (const auto& entry : state_.lights) {
            if (entry.second.enabled && slot < 8)
                key.lightType[slot++] = static_cast<std::uint8_t>(entry.second.light.Type);
        }
        int stages = 8;
        if (ffpPixel) {
            stages = 0;
            while (stages < 8 && state_.textureStageStates[stages][D3DTSS_COLOROP] != D3DTOP_DISABLE)
                ++stages;
        }
        key.stageCount = stages;
        for (int s = 0; s < 8; ++s) {
            key.texCoordIndex[s] = state_.textureStageStates[s][D3DTSS_TEXCOORDINDEX];
            key.textureTransform[s] =
                static_cast<std::uint8_t>(state_.textureStageStates[s][D3DTSS_TEXTURETRANSFORMFLAGS] & 0xFF);
        }
        vs = FfpVertexShader(key);
    }
    if (!ffpPixel) {
        static const std::vector<InputKind> kNone;
        ps = state_.pixelShader->Compiled(kNone, nullptr);
    } else {
        FfpPixelKey key;
        key.specularEnable = state_.renderStates[D3DRS_SPECULARENABLE] != 0;
        for (int s = 0; s < 8; ++s) {
            const DWORD* t = state_.textureStageStates[s];
            FfpStage& st = key.stages[s];
            st.colorOp = static_cast<std::uint8_t>(t[D3DTSS_COLOROP]);
            if (st.colorOp == D3DTOP_DISABLE)
                break;
            st.colorArg0 = static_cast<std::uint8_t>(t[D3DTSS_COLORARG0]);
            st.colorArg1 = static_cast<std::uint8_t>(t[D3DTSS_COLORARG1]);
            st.colorArg2 = static_cast<std::uint8_t>(t[D3DTSS_COLORARG2]);
            st.alphaOp = static_cast<std::uint8_t>(t[D3DTSS_ALPHAOP]);
            st.alphaArg0 = static_cast<std::uint8_t>(t[D3DTSS_ALPHAARG0]);
            st.alphaArg1 = static_cast<std::uint8_t>(t[D3DTSS_ALPHAARG1]);
            st.alphaArg2 = static_cast<std::uint8_t>(t[D3DTSS_ALPHAARG2]);
            st.resultArg = static_cast<std::uint8_t>(t[D3DTSS_RESULTARG]);
            st.textured = TextureOf(state_.textures[s].Get()) != nullptr;
            const DWORD ttf = t[D3DTSS_TEXTURETRANSFORMFLAGS];
            st.projected = (ttf & D3DTTFF_PROJECTED) ? static_cast<std::uint8_t>(ttf & 0xFF) : 0;
        }
        ps = FfpPixelShader(key);
    }
    if (vs == nullptr)
        return skip(ffpVertex ? "fixed-function vertex shader unavailable"
                              : "vertex shader failed to translate/compile");
    if (ps == nullptr)
        return skip(ffpPixel ? "fixed-function pixel shader unavailable"
                             : "pixel shader failed to translate/compile");

    // SetStreamSourceFreq instancing: per-instance streams step by instance.
    const std::vector<rhi::VertexElement>* layout = &decl->RhiElements();
    std::uint64_t layoutId = decl->id;
    if (InstanceCount() > 0) {
        instancedLayout_ = *layout;
        for (auto& e : instancedLayout_) {
            const UINT f = e.stream < kMaxStreams ? state_.streams[e.stream].frequency : 1;
            if (f & D3DSTREAMSOURCE_INSTANCEDATA)
                e.instanceStep = (std::max)(1u, f & 0x3FFFFFFFu);
            layoutId = layoutId * 1099511628211ull + e.instanceStep + 1;
        }
        layoutId ^= 0x8000000000000000ull;
        layout = &instancedLayout_;
    }
    std::uint64_t derivedMask = 0;
    for (int i = 0; i < kDerivedCount; ++i)
        derivedMask |= derived.buffer[i] != nullptr ? 1ull << i : 0;
    if (derivedMask != 0) {
        derivedLayout_ = *layout;
        AppendDerived(derived, &derivedLayout_);
        layout = &derivedLayout_;
        layoutId ^= derivedMask << 52;
    }
    rhi::Shader* lineShader = LineShader(type);
    rhi::Pipeline* pipeline = ResolvePipeline(vs, ps, *layout, layoutId, ToTopology(type), lineShader);
    if (pipeline == nullptr)
        return skip("pipeline creation failed");
    auto& ctx = Context();
    ctx.SetPipeline(pipeline);
    const rhi::Float4 blendFactor = Color(state_.renderStates[D3DRS_BLENDFACTOR]);
    ctx.SetBlendFactor(&blendFactor.x);
    ctx.SetStencilRef(state_.renderStates[D3DRS_STENCILREF]);
    UploadConstants(ffpVertex, ffpPixel);
    if (lineShader != nullptr) {
        const D3DVIEWPORT9& v = state_.viewport;
        const rhi::Float4 texel = {1.0f / (std::max)(1ul, v.Width), 1.0f / (std::max)(1ul, v.Height), 0, 0};
        ctx.SetConstants(rhi::ShaderStage::Geometry, kConstHalfPixel, &texel, 1);
    }
    BindTexturesAndSamplers(ffpPixel);

    for (UINT i = 0; i < kMaxStreams; ++i) {
        const auto& s = state_.streams[i];
        if (i == 0 && upActive_)
            ctx.SetVertexBuffer(0, upVertices_.get(), upStride_, 0);
        else if (i == 0 && preTessDraw_ != nullptr)
            ctx.SetVertexBuffer(0, preTessDraw_->vertices[preTessStream_].output.get(), s.stride, 0);
        else if (i == 0 && splitDraw_ != nullptr)
            ctx.SetVertexBuffer(0, splitDraw_->vertices.get(), s.stride, 0);
        else
            ctx.SetVertexBuffer(i, s.buffer ? s.buffer->RhiBuffer() : nullptr, s.stride, s.offset);
    }
    BindDerived(derived);
    if (preTessDraw_ != nullptr)
        ctx.SetIndexBuffer(preTessDraw_->indices.get(), rhi::Format::R32_UInt, 0);
    else if (splitDraw_ != nullptr)
        ctx.SetIndexBuffer(splitDraw_->indices.get(), rhi::Format::R32_UInt, 0);
    else if (state_.indices && state_.indices->RhiBuffer() != nullptr)
        ctx.SetIndexBuffer(state_.indices->RhiBuffer(),
                           state_.indices->indexFormat == D3DFMT_INDEX32 ? rhi::Format::R32_UInt
                                                                         : rhi::Format::R16_UInt,
                           0);
    return true;
}

namespace {
bool IsTriangles(D3DPRIMITIVETYPE type) {
    return type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN;
}
} // namespace

// How the current effect pass wants the draw's indices.
bool Device9::RebuildsIndices(D3DPRIMITIVETYPE type) const {
    if (nativePass_ == nullptr || !IsTriangles(type))
        return type == D3DPT_TRIANGLEFAN;
    const unsigned points = nativePass_->PatchPoints();
    if (points != 0 && points != 3)
        return false; // patches of the vertices as submitted
    if (nativePass_->NeedsAdjacency())
        return true;
    return type == D3DPT_TRIANGLEFAN || (points == 3 && type == D3DPT_TRIANGLESTRIP);
}

// Fans and strips become lists; `positionOf` welds vertices for adjacency.
void Device9::BuildIndexList(D3DPRIMITIVETYPE type, const std::vector<std::uint32_t>& source,
                             const std::uint8_t* vertices, std::size_t vertexBytes, UINT stride,
                             INT baseVertex, std::vector<std::uint32_t>* out) {
    std::vector<std::uint32_t> list;
    if (type == D3DPT_TRIANGLEFAN) {
        for (std::size_t i = 1; i + 1 < source.size(); ++i)
            list.insert(list.end(), {source[0], source[i], source[i + 1]});
    } else if (type == D3DPT_TRIANGLESTRIP) {
        for (std::size_t i = 0; i + 2 < source.size(); ++i)
            list.insert(list.end(), {source[i + (i & 1)], source[i + 1 - (i & 1)], source[i + 2]});
    } else {
        list = source;
    }
    if (nativePass_ == nullptr || !nativePass_->NeedsAdjacency()) {
        *out = std::move(list);
        return;
    }
    // MMD splits vertices along UV / normal seams: edges are matched by the
    // position of their ends. The result only depends on the indices while the
    // split vertices stay together, so it is cached by them (skinning moves the
    // vertices every frame).
    std::uint64_t hash = 1469598103934665603ull;
    for (const std::uint32_t index : list)
        hash = (hash ^ index) * 1099511628211ull;
    hash = (hash ^ static_cast<std::uint32_t>(baseVertex)) * 1099511628211ull;
    hash = (hash ^ list.size()) * 1099511628211ull;
    // Another vertex buffer can hold another mesh behind the same indices.
    hash = (hash ^ static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(vertices))) * 1099511628211ull;
    hash = (hash ^ vertexBytes) * 1099511628211ull;
    const auto found = adjacency_.find(hash);
    if (found != adjacency_.end()) {
        *out = found->second;
        return;
    }
    std::size_t positionOffset = 0;
    if (VertexDeclaration9* decl = CurrentDeclaration())
        for (const auto& e : decl->RhiElements())
            if (e.stream == 0 && e.semanticIndex == 0 && _stricmp(e.semantic, "POSITION") == 0)
                positionOffset = e.offset;
    std::map<std::array<std::uint32_t, 3>, std::uint32_t> points;
    std::unordered_map<std::uint32_t, std::uint32_t> welded;
    const auto weld = [&](std::uint32_t index) {
        const auto cached = welded.find(index);
        if (cached != welded.end())
            return cached->second;
        std::array<std::uint32_t, 3> position{index, 0xFFFFFFFFu, 0xFFFFFFFFu}; // unknown: itself
        const long long vertex = static_cast<long long>(index) + baseVertex;
        if (vertices != nullptr && vertex >= 0 &&
            static_cast<std::size_t>(vertex) * stride + positionOffset + 12 <= vertexBytes)
            std::memcpy(position.data(), vertices + static_cast<std::size_t>(vertex) * stride + positionOffset,
                        12);
        const auto id = points.emplace(position, static_cast<std::uint32_t>(points.size())).first->second;
        welded.emplace(index, id);
        return id;
    };
    // Directed edge (a, b) -> the third vertex of its triangle.
    std::unordered_map<std::uint64_t, std::uint32_t> opposite;
    const auto key = [](std::uint32_t a, std::uint32_t b) {
        return (static_cast<std::uint64_t>(a) << 32) | b;
    };
    for (std::size_t t = 0; t + 3 <= list.size(); t += 3)
        for (int e = 0; e < 3; ++e)
            opposite.emplace(key(weld(list[t + e]), weld(list[t + (e + 1) % 3])), list[t + (e + 2) % 3]);
    std::vector<std::uint32_t> adjacent;
    adjacent.reserve(list.size() * 2);
    for (std::size_t t = 0; t + 3 <= list.size(); t += 3)
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t a = list[t + e], b = list[t + (e + 1) % 3];
            const auto other = opposite.find(key(weld(b), weld(a)));
            adjacent.push_back(a);
            // An open edge names the triangle's own third vertex.
            adjacent.push_back(other != opposite.end() ? other->second : list[t + (e + 2) % 3]);
        }
    if (adjacency_.size() > 512)
        adjacency_.clear();
    adjacency_.emplace(hash, adjacent);
    *out = std::move(adjacent);
}

HRESULT Device9::DrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex, UINT primitiveCount) {
    if (primitiveCount == 0)
        return D3D_OK;
    if (RebuildsIndices(type))
        return DrawConverted(type, primitiveCount, false, static_cast<INT>(startVertex), 0, startVertex);
    if (!PrepareDraw(type))
        return D3D_OK;
    Context().Draw(VertexCount(type, primitiveCount), startVertex);
    return D3D_OK;
}

HRESULT Device9::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex, UINT, UINT,
                                      UINT startIndex, UINT primitiveCount) {
    if (primitiveCount == 0 || !state_.indices)
        return D3D_OK;
    if (PreTessState* tess = PreTessFor(type, baseVertex, startIndex, primitiveCount))
        return DrawPreTessellated(*tess, startIndex, primitiveCount);
    if (TangentState* split = SplitFor(type, baseVertex, startIndex))
        return DrawSplit(*split, startIndex, primitiveCount);
    if (RebuildsIndices(type) || state_.indices->RhiBuffer() == nullptr)
        return DrawConverted(type, primitiveCount, true, baseVertex, startIndex, 0);
    triangleListDraw_ = type == D3DPT_TRIANGLELIST;
    drawBaseVertex_ = baseVertex;
    const bool ready = PrepareDraw(type);
    triangleListDraw_ = false;
    if (!ready)
        return D3D_OK;
    if (const UINT instances = InstanceCount(); instances > 0)
        Context().DrawIndexedInstanced(VertexCount(type, primitiveCount), instances, startIndex,
                                       baseVertex);
    else
        Context().DrawIndexed(VertexCount(type, primitiveCount), startIndex, baseVertex);
    return D3D_OK;
}

// ---- pre-tessellation --------------------------------------------------------

bool Device9::SetPreTessellation(IDirect3DIndexBuffer9* indices, IDirect3DVertexBuffer9* mainVertices,
                                 IDirect3DVertexBuffer9* edgeVertices, UINT vertexCount,
                                 const PreTessellationRange* ranges, std::size_t count,
                                 bool pnTriangles) {
    if (indices == nullptr)
        return false;
    auto* ib = static_cast<IndexBuffer9*>(indices);
    ib->preTess.reset();
    adjacency_.clear();
    bool any = false;
    for (std::size_t i = 0; i < count; ++i)
        any = any || ranges[i].factor > 1;
    if (!any)
        return true;
    auto* main = static_cast<VertexBuffer9*>(mainVertices);
    auto* edge = static_cast<VertexBuffer9*>(edgeVertices);
    if (main == nullptr || vertexCount == 0)
        return false;
    const UINT stride = main->Length() / vertexCount;
    if (stride < 24 || stride > 128 || stride % 4 != 0 || main->Data().size() < std::size_t(stride) * vertexCount)
        return false;
    if (edge != nullptr) {
        const UINT edgeStride = edge->Length() / vertexCount;
        if (edgeStride < 12 || edgeStride > 128 || edgeStride % 4 != 0)
            return false;
    }
    const bool wide = ib->indexFormat == D3DFMT_INDEX32;
    const auto& data = ib->Data();
    std::vector<std::uint32_t> source(data.size() / (wide ? 4 : 2) / 3 * 3);
    for (std::size_t i = 0; i < source.size(); ++i) {
        source[i] = wide ? reinterpret_cast<const std::uint32_t*>(data.data())[i]
                         : reinterpret_cast<const std::uint16_t*>(data.data())[i];
        if (source[i] >= vertexCount)
            return false;
    }
    std::vector<std::uint8_t> factors(source.size() / 3, 1);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t first = ranges[i].startIndex / 3;
        const std::size_t last = (std::min)(factors.size(), first + ranges[i].indexCount / 3);
        for (std::size_t t = first; t < last; ++t)
            factors[t] = static_cast<std::uint8_t>(
                std::clamp<UINT>(ranges[i].factor, 1, kMaxPreTessellationFactor));
    }
    auto state = std::make_shared<PreTessState>();
    if (source.empty())
        return false;
    // Copy the vertices tangent frames need (MMD layout: position, normal, UV).
    const std::uint8_t* vertexData = main->Data().data();
    std::vector<std::uint8_t> expanded;
    std::uint32_t sourceVertices = vertexCount;
    if (stride >= 32) {
        TangentSource frames;
        frames.vertices = vertexData;
        frames.vertexCount = vertexCount;
        frames.stride = stride;
        frames.normalOffset = 12;
        frames.texcoordOffset = 24;
        frames.indices = reinterpret_cast<const std::uint8_t*>(source.data());
        frames.indexCount = source.size();
        frames.index32 = true;
        auto split = std::make_shared<TangentState>();
        split->serial = ++tangentSerial_;
        split->uvRevision = main->revision;
        std::vector<float> storage;
        TangentSource rest;
        const bool skinned = main->frameVertices == vertexCount &&
                             RestSource(main->frames.get(), frames, &storage, &rest);
        split->mesh.Build(skinned ? rest : frames);
        state->frames = split;
        if (split->mesh.Splits()) {
            source = split->mesh.indices;
            ExpandVertices(split->mesh, vertexData, stride, &expanded);
            vertexData = expanded.data();
            sourceVertices = static_cast<std::uint32_t>(split->mesh.VertexCount());
            state->split = std::move(split);
        }
    }
    if (!state->mesh.Build(source, factors, vertexData, stride, sourceVertices))
        return false;
    if (!pnTriangles)
        std::fill(state->mesh.curved.begin(), state->mesh.curved.end(), 0u);
    state->main.Reset(main);
    state->edge.Reset(edge);
    state->originalVertices = vertexCount;
    state->ranges.assign(ranges, ranges + count);
    state->pnTriangles = pnTriangles;
    state->sourceVertices = sourceVertices;

    const auto create = [this](const std::vector<std::uint32_t>& values, std::uint32_t bind) {
        const std::size_t bytes = values.size() * 4;
        auto buffer = rhi_->CreateBuffer({bytes, bind, rhi::Usage::Default}, nullptr);
        if (buffer)
            Context().UpdateBuffer(buffer.get(), values.data(), bytes);
        return buffer;
    };
    state->sourceIndices = create(source, rhi::BindShaderResource);
    state->curved = create(state->mesh.curved, rhi::BindShaderResource);
    state->indices = create(state->mesh.indices, rhi::BindIndex);
    if (!state->sourceIndices || !state->curved || !state->indices)
        return false;
    ib->preTess = std::move(state);
    return true;
}

PreTessState* Device9::PreTessFor(D3DPRIMITIVETYPE type, INT baseVertex, UINT startIndex,
                                  UINT primitiveCount) {
    PreTessState* state = state_.indices->preTess.get();
    if (state == nullptr || type != D3DPT_TRIANGLELIST || baseVertex != 0 || startIndex % 3 != 0 ||
        upActive_ || startIndex / 3 + std::size_t(primitiveCount) + 1 > state->mesh.firstTriangle.size())
        return nullptr;
    const StreamState& stream = state_.streams[0];
    VertexBuffer9* bound = stream.buffer.Get();
    if (bound == nullptr || stream.offset != 0 || stream.stride == 0 || stream.stride % 4 != 0 ||
        (bound != state->main.Get() && bound != state->edge.Get()) ||
        bound->Length() < std::size_t(stream.stride) * state->originalVertices)
        return nullptr;
    if (state->frames && bound == state->main.Get() && state->frames->uvRevision != bound->revision) {
        const VertexDeclaration9* decl = CurrentDeclaration();
        if (decl != nullptr && WantsTangent(*decl)) {
            TangentSource source;
            source.vertices = bound->Data().data();
            source.vertexCount = state->originalVertices;
            source.stride = bound->Length() / state->originalVertices;
            source.normalOffset = 12;
            source.texcoordOffset = 24;
            if (!TangentsFit(*state->frames, source, bound->revision)) {
                // The copies follow the UVs: subdivide the mesh again.
                const std::shared_ptr<PreTessState> old = state_.indices->preTess;
                if (!SetPreTessellation(state_.indices.Get(), old->main.Get(), old->edge.Get(),
                                        old->originalVertices, old->ranges.data(), old->ranges.size(),
                                        old->pnTriangles))
                    state_.indices->preTess = old; // keep the previous copies
                state = state_.indices->preTess.get();
            }
        }
    }
    return state;
}

bool Device9::UploadPreTessSource(PreTessState::Source& source, const void* data, std::size_t bytes,
                                  std::uint64_t revision) {
    if (source.buffer && source.bytes == bytes && source.revision == revision)
        return true;
    if (!source.buffer || source.bytes != bytes) {
        source.buffer = rhi_->CreateBuffer({bytes, rhi::BindShaderResource, rhi::Usage::Default}, nullptr);
        source.bytes = bytes;
        if (!source.buffer)
            return false;
    }
    Context().UpdateBuffer(source.buffer.get(), data, bytes);
    stats_.bufferBytes += bytes;
    source.revision = revision;
    return true;
}

// Subdivides the main (0) or edge (1) vertices if they changed.
bool Device9::UpdatePreTessVertices(PreTessState& state, int which, bool* dispatched) {
    VertexBuffer9* main = state.main.Get();
    VertexBuffer9* target = which == 0 ? main : state.edge.Get();
    PreTessState::Stream& out = state.vertices[which];
    const std::uint64_t key = main->revision * 1099511628211ull ^ target->revision;
    if (out.valid && out.key == key)
        return true;
    const UINT stride = target->Length() / state.originalVertices;
    const UINT mainStride = main->Length() / state.originalVertices;
    const auto upload = [&](PreTessState::Source& into, VertexBuffer9* from, UINT fromStride) {
        const std::size_t size = std::size_t(fromStride) * state.sourceVertices;
        if (into.buffer && into.bytes == size && into.revision == from->revision)
            return true;
        std::vector<std::uint8_t> expanded;
        if (state.split)
            ExpandVertices(state.split->mesh, from->Data().data(), fromStride, &expanded);
        return UploadPreTessSource(into, state.split ? expanded.data() : from->Data().data(), size,
                                   from->revision);
    };
    if (!upload(state.source[0], main, mainStride) || (which == 1 && !upload(state.source[1], target, stride)))
        return false;
    const std::size_t bytes = std::size_t(stride) * state.mesh.vertexCount;
    if (!out.output || out.outputBytes != bytes) {
        out.output = rhi_->CreateBuffer(
            {bytes, rhi::BindVertex | rhi::BindUnorderedAccess, rhi::Usage::Default}, nullptr);
        out.outputBytes = bytes;
        if (!out.output)
            return false;
    }
    PreTessStream stream;
    stream.source = state.source[which].buffer.get();
    stream.stride = stride / 4;
    stream.positionOffset = 0;
    stream.control = state.source[0].buffer.get();
    stream.controlStride = mainStride / 4;
    stream.normals = stream.control;
    stream.normalStride = mainStride / 4;
    stream.normalOffset = 3;
    if (which == 0)
        stream.renormalizeOffset = 3;
    else if (stride == 16)
        stream.copyMask = 1u << 3; // D3DCOLOR diffuse
    *dispatched = true;
    if (!preTessellator_.Run(*rhi_, Context(), state.mesh, state.sourceIndices.get(),
                             state.curved.get(), stream, out.output.get()))
        return false;
    out.key = key;
    out.valid = true;
    return true;
}

// The derived attribute of the current draw, subdivided like its vertices.
rhi::Buffer* Device9::PreTessDerived(DerivedAttribute attribute, const DerivedCache& cache,
                                     bool* dispatched) {
    PreTessState& state = *preTessDraw_;
    const UINT floats = kDerivedInputs[attribute].floats;
    if (cache.cpu.size() < std::size_t(floats) * state.originalVertices)
        return nullptr;
    VertexBuffer9* main = state.main.Get();
    PreTessState::Stream& out = state.derived[preTessStream_][attribute];
    PreTessState::Source& source = state.derivedSource[preTessStream_][attribute];
    const std::uint64_t key = cache.key * 1099511628211ull ^ main->revision;
    if (out.valid && out.key == key)
        return out.output.get();
    out.valid = false;
    source.revision = 0; // upload: the contents follow `key`
    source.bytes = source.buffer ? source.bytes : 0;
    std::vector<float> expanded;
    if (cache.cpu.size() < std::size_t(floats) * state.sourceVertices) {
        if (!state.split)
            return nullptr;
        expanded = ExpandCopies(state.split->mesh, cache.cpu, floats);
        if (expanded.empty())
            return nullptr;
    }
    if (!UploadPreTessSource(source, expanded.empty() ? cache.cpu.data() : expanded.data(),
                             std::size_t(floats) * 4 * state.sourceVertices, key ? key : 1))
        return nullptr;
    const std::size_t bytes = std::size_t(floats) * 4 * state.mesh.vertexCount;
    if (!out.output || out.outputBytes != bytes) {
        out.output = rhi_->CreateBuffer(
            {bytes, rhi::BindVertex | rhi::BindUnorderedAccess, rhi::Usage::Default}, nullptr);
        out.outputBytes = bytes;
        if (!out.output)
            return nullptr;
    }
    PreTessStream stream;
    stream.source = source.buffer.get();
    stream.stride = floats;
    if (attribute == kDerivedIndex) {
        stream.copyMask = 1; // the nearest source vertex's index
    } else if (attribute == kDerivedTangent || attribute == kDerivedSmoothNormal ||
               attribute == kDerivedBoneTangent) {
        stream.renormalizeOffset = 0;
    } else if (attribute == kDerivedPrevPosition) {
        // The previous positions bend like the current ones, so that a still
        // model has no motion.
        stream.positionOffset = 0;
        stream.control = stream.source;
        stream.controlStride = floats;
        stream.normals = state.source[0].buffer.get();
        stream.normalStride = main->Length() / state.originalVertices / 4;
        stream.normalOffset = 3;
    }
    *dispatched = true;
    if (!preTessellator_.Run(*rhi_, Context(), state.mesh, state.sourceIndices.get(),
                             state.curved.get(), stream, out.output.get()))
        return nullptr;
    out.key = key;
    out.valid = true;
    return out.output.get();
}

HRESULT Device9::DrawPreTessellated(PreTessState& state, UINT startIndex, UINT primitiveCount) {
    const int which = state_.streams[0].buffer.Get() == state.main.Get() ? 0 : 1;
    bool dispatched = false;
    const bool updated = UpdatePreTessVertices(state, which, &dispatched);
    if (dispatched)
        InvalidateBindings(); // D3D11 dropped the render targets
    if (!updated)
        return D3D_OK;
    const std::uint32_t first = state.mesh.firstTriangle[startIndex / 3] * 3;
    const std::uint32_t indexCount = state.mesh.firstTriangle[startIndex / 3 + primitiveCount] * 3 - first;

    preTessDraw_ = &state;
    preTessStream_ = which;
    triangleListDraw_ = true;
    drawBaseVertex_ = 0;
    if (RebuildsIndices(D3DPT_TRIANGLELIST)) { // adjacency for the geometry shader
        const std::vector<std::uint32_t> source(state.mesh.indices.begin() + first,
                                                state.mesh.indices.begin() + first + indexCount);
        const auto& weld = state.mesh.WeldRecords();
        std::vector<std::uint32_t> list;
        BuildIndexList(D3DPT_TRIANGLELIST, source, reinterpret_cast<const std::uint8_t*>(weld.data()),
                       weld.size() * 4, 12, 0, &list);
        if (PrepareDraw(D3DPT_TRIANGLELIST)) {
            const std::size_t bytes = list.size() * 4;
            if (upIndices_ == nullptr || upIndexCapacity_ < bytes) {
                upIndexCapacity_ = std::max<std::size_t>(bytes, 64 * 1024);
                upIndices_ = rhi_->CreateBuffer({upIndexCapacity_, rhi::BindIndex, rhi::Usage::Dynamic},
                                                nullptr);
            }
            auto& ctx = Context();
            ctx.UpdateBuffer(upIndices_.get(), list.data(), bytes);
            ctx.SetIndexBuffer(upIndices_.get(), rhi::Format::R32_UInt, 0);
            ctx.DrawIndexed(static_cast<std::uint32_t>(list.size()), 0, 0);
        }
    } else if (PrepareDraw(D3DPT_TRIANGLELIST)) {
        if (const UINT instances = InstanceCount(); instances > 0)
            Context().DrawIndexedInstanced(indexCount, instances, first, 0);
        else
            Context().DrawIndexed(indexCount, first, 0);
    }
    triangleListDraw_ = false;
    preTessDraw_ = nullptr;
    return D3D_OK;
}

// Triangle fans (and draws from system-memory index buffers) become indexed
// lists built on the CPU.
HRESULT Device9::DrawConverted(D3DPRIMITIVETYPE type, UINT count, bool indexed, INT baseVertex,
                               UINT startIndex, UINT) {
    const UINT vertices = VertexCount(type, count);
    std::vector<std::uint32_t> source(vertices);
    if (indexed) {
        const auto& data = state_.indices->Data();
        const bool wide = state_.indices->indexFormat == D3DFMT_INDEX32;
        for (UINT i = 0; i < vertices; ++i) {
            const std::size_t at = (static_cast<std::size_t>(startIndex) + i) * (wide ? 4 : 2);
            if (at + (wide ? 4 : 2) > data.size())
                return D3DERR_INVALIDCALL;
            source[i] = wide ? *reinterpret_cast<const std::uint32_t*>(&data[at])
                             : *reinterpret_cast<const std::uint16_t*>(&data[at]);
        }
    } else {
        for (UINT i = 0; i < vertices; ++i)
            source[i] = i;
    }
    std::vector<std::uint32_t> list;
    const bool rebuild = RebuildsIndices(type);
    if (rebuild) {
        const std::uint8_t* positions = nullptr;
        std::size_t bytes = 0;
        UINT stride = 0;
        if (upActive_) {
            positions = upData_;
            bytes = upDataBytes_;
            stride = upStride_;
        } else if (const auto& s = state_.streams[0]; s.buffer && s.offset < s.buffer->Length()) {
            // Only which vertices share a point matters: any pose will do.
            positions = s.buffer->LastData().data() + s.offset;
            bytes = s.buffer->Length() - s.offset;
            stride = s.stride;
        }
        BuildIndexList(type, source, positions, bytes, stride, baseVertex, &list);
    } else {
        list = std::move(source);
    }
    const D3DPRIMITIVETYPE drawType = rebuild ? D3DPT_TRIANGLELIST : type;
    // The bound index buffer still describes the mesh for tangents and the like.
    triangleListDraw_ = indexed && type == D3DPT_TRIANGLELIST;
    drawBaseVertex_ = baseVertex;
    const bool ready = PrepareDraw(drawType);
    triangleListDraw_ = false;
    if (!ready)
        return D3D_OK;
    const std::size_t bytes = list.size() * 4;
    if (upIndices_ == nullptr || upIndexCapacity_ < bytes) {
        upIndexCapacity_ = std::max<std::size_t>(bytes, 64 * 1024);
        upIndices_ = rhi_->CreateBuffer({upIndexCapacity_, rhi::BindIndex, rhi::Usage::Dynamic}, nullptr);
    }
    auto& ctx = Context();
    ctx.UpdateBuffer(upIndices_.get(), list.data(), bytes);
    ctx.SetIndexBuffer(upIndices_.get(), rhi::Format::R32_UInt, 0);
    ctx.DrawIndexed(static_cast<std::uint32_t>(list.size()), 0, baseVertex);
    return D3D_OK;
}

HRESULT Device9::DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT primitiveCount, const void* data,
                                 UINT stride) {
    if (data == nullptr || primitiveCount == 0)
        return D3DERR_INVALIDCALL;
    const std::size_t bytes = static_cast<std::size_t>(VertexCount(type, primitiveCount)) * stride;
    if (upVertices_ == nullptr || upVertexCapacity_ < bytes) {
        upVertexCapacity_ = std::max<std::size_t>(bytes, 256 * 1024);
        upVertices_ = rhi_->CreateBuffer({upVertexCapacity_, rhi::BindVertex, rhi::Usage::Dynamic}, nullptr);
    }
    // D3D9 leaves stream 0 unbound after a UP draw.
    state_.streams[0].buffer.Reset(nullptr);
    state_.streams[0].offset = 0;
    state_.streams[0].stride = 0;
    Context().UpdateBuffer(upVertices_.get(), data, bytes);
    upActive_ = true;
    upStride_ = stride;
    upData_ = static_cast<const std::uint8_t*>(data);
    upDataBytes_ = bytes;
    if (RebuildsIndices(type)) {
        DrawConverted(type, primitiveCount, false, 0, 0, 0);
    } else if (PrepareDraw(type)) {
        Context().Draw(VertexCount(type, primitiveCount), 0);
    }
    upActive_ = false;
    return D3D_OK;
}

HRESULT Device9::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices,
                                        UINT primitiveCount, const void* indexData,
                                        D3DFORMAT indexFormat, const void* vertexData, UINT stride) {
    if (indexData == nullptr || vertexData == nullptr || primitiveCount == 0)
        return D3DERR_INVALIDCALL;
    const std::size_t vertexBytes = static_cast<std::size_t>(minIndex + numVertices) * stride;
    if (upVertices_ == nullptr || upVertexCapacity_ < vertexBytes) {
        upVertexCapacity_ = std::max<std::size_t>(vertexBytes, 256 * 1024);
        upVertices_ = rhi_->CreateBuffer({upVertexCapacity_, rhi::BindVertex, rhi::Usage::Dynamic}, nullptr);
    }
    const UINT indexCount = VertexCount(type, primitiveCount);
    std::vector<std::uint32_t> indices(indexCount);
    for (UINT i = 0; i < indexCount; ++i)
        indices[i] = indexFormat == D3DFMT_INDEX32 ? static_cast<const std::uint32_t*>(indexData)[i]
                                                   : static_cast<const std::uint16_t*>(indexData)[i];
    std::vector<std::uint32_t> list;
    const bool rebuild = RebuildsIndices(type);
    if (rebuild)
        BuildIndexList(type, indices, static_cast<const std::uint8_t*>(vertexData), vertexBytes, stride, 0,
                       &list);
    else
        list = std::move(indices);
    // D3D9 leaves stream 0 and the index buffer unbound after a UP draw.
    state_.streams[0].buffer.Reset(nullptr);
    state_.streams[0].offset = 0;
    state_.streams[0].stride = 0;
    state_.indices.Reset(nullptr);
    auto& ctx = Context();
    ctx.UpdateBuffer(upVertices_.get(), vertexData, vertexBytes);
    upActive_ = true;
    upStride_ = stride;
    const bool ready = PrepareDraw(rebuild ? D3DPT_TRIANGLELIST : type);
    upActive_ = false;
    if (!ready)
        return D3D_OK;
    const std::size_t bytes = list.size() * 4;
    if (upIndices_ == nullptr || upIndexCapacity_ < bytes) {
        upIndexCapacity_ = std::max<std::size_t>(bytes, 64 * 1024);
        upIndices_ = rhi_->CreateBuffer({upIndexCapacity_, rhi::BindIndex, rhi::Usage::Dynamic}, nullptr);
    }
    ctx.UpdateBuffer(upIndices_.get(), list.data(), bytes);
    ctx.SetIndexBuffer(upIndices_.get(), rhi::Format::R32_UInt, 0);
    ctx.DrawIndexed(static_cast<std::uint32_t>(list.size()), 0, 0);
    return D3D_OK;
}

HRESULT Device9::ProcessVertices(UINT, UINT, UINT, IDirect3DVertexBuffer9*,
                                 IDirect3DVertexDeclaration9*, DWORD) {
    return D3DERR_INVALIDCALL;
}

HRESULT Device9::DrawRectPatch(UINT, const float*, const D3DRECTPATCH_INFO*) {
    return D3DERR_INVALIDCALL;
}
HRESULT Device9::DrawTriPatch(UINT, const float*, const D3DTRIPATCH_INFO*) {
    return D3DERR_INVALIDCALL;
}
HRESULT Device9::DeletePatch(UINT) {
    return D3D_OK;
}

// ---- clear / copy / present --------------------------------------------------------

HRESULT Device9::ClearRegion(const RECT& rect, DWORD flags, D3DCOLOR color, float z, DWORD stencil,
                             const rhi::RenderTargetRef* colors, std::uint32_t colorCount,
                             rhi::Texture* depth, UINT targetWidth, UINT targetHeight) {
    auto& ctx = Context();
    rhi::Texture* size = colorCount > 0 ? colors[0].texture : depth;
    if (size == nullptr)
        return D3D_OK;
    const LONG width = static_cast<LONG>(targetWidth);
    const LONG height = static_cast<LONG>(targetHeight);
    RECT r = rect;
    r.left = std::max<LONG>(r.left, 0);
    r.top = std::max<LONG>(r.top, 0);
    r.right = std::min<LONG>(r.right, width);
    r.bottom = std::min<LONG>(r.bottom, height);
    if (r.right <= r.left || r.bottom <= r.top)
        return D3D_OK;
    const bool full = r.left == 0 && r.top == 0 && r.right == width && r.bottom == height;
    const bool wantColor = (flags & D3DCLEAR_TARGET) != 0 && colorCount > 0;
    const bool wantDepth = (flags & D3DCLEAR_ZBUFFER) != 0 && depth != nullptr;
    const bool wantStencil = (flags & D3DCLEAR_STENCIL) != 0 && depth != nullptr;
    const bool depthHasStencil = depth != nullptr && depth->Desc().format == rhi::Format::D24_UNorm_S8_UInt;
    const rhi::Float4 c = Color(color);
    if (full && (!wantStencil || wantDepth) && (!wantDepth || wantStencil || !depthHasStencil)) {
        if (wantColor)
            for (std::uint32_t i = 0; i < colorCount; ++i)
                ctx.ClearColorRef(colors[i], &c.x);
        if (wantDepth || wantStencil)
            ctx.ClearDepthStencil(depth, z, static_cast<std::uint8_t>(stencil));
        return D3D_OK;
    }
    // Partial clear: a quad limited by the scissor rect.
    rhi::PipelineDesc d;
    d.vertexShader = clearVs_.get();
    d.pixelShader = clearPs_.get();
    d.topology = rhi::Topology::TriangleStrip;
    d.raster.cull = rhi::Cull::None;
    d.raster.scissor = true;
    d.blend.writeMask = wantColor ? 0xF : 0;
    d.depthStencil.depthEnable = wantDepth;
    d.depthStencil.depthWrite = wantDepth;
    d.depthStencil.depthFunc = rhi::Compare::Always;
    d.depthStencil.stencilEnable = wantStencil;
    d.depthStencil.stencilFunc = rhi::Compare::Always;
    d.depthStencil.stencilPass = rhi::StencilOp::Replace;
    d.renderTargetCount = colorCount;
    for (std::uint32_t i = 0; i < colorCount; ++i)
        d.renderTargetFormats[i] = colors[i].texture->Desc().format;
    d.depthStencilFormat = depth != nullptr ? depth->Desc().format : rhi::Format::Unknown;
    d.sampleCount = (std::max)(1u, size->Desc().sampleCount);
    std::uint64_t key = 0xC1EA5000u | (wantColor ? 1 : 0) | (wantDepth ? 2 : 0) | (wantStencil ? 4 : 0);
    key = key * 1099511628211ull + d.sampleCount;
    key = key * 1099511628211ull + colorCount;
    for (std::uint32_t i = 0; i < colorCount; ++i)
        key = key * 1099511628211ull + static_cast<std::uint64_t>(d.renderTargetFormats[i]);
    key = key * 1099511628211ull + static_cast<std::uint64_t>(d.depthStencilFormat);
    auto found = pipelines_.find(key);
    if (found == pipelines_.end())
        found = pipelines_.emplace(key, rhi_->CreatePipeline(d)).first;
    if (found->second == nullptr)
        return D3D_OK;
    ctx.SetRenderTargetRefs(colors, colorCount, depth);
    rhi::Viewport vp;
    vp.width = static_cast<float>(width);
    vp.height = static_cast<float>(height);
    ctx.SetViewport(vp);
    ctx.SetScissor(r);
    ctx.SetPipeline(found->second.get());
    ctx.SetStencilRef(stencil & 0xFF);
    const rhi::Float4 vsRegs[2] = {{0, 0, 0, 0}, {z, 0, 0, 0}};
    ctx.SetConstants(rhi::ShaderStage::Vertex, 0, vsRegs, 2);
    ctx.SetConstants(rhi::ShaderStage::Pixel, 0, &c, 1);
    for (std::uint32_t i = 0; i < kMaxStreams; ++i)
        ctx.SetVertexBuffer(i, nullptr, 0, 0);
    ctx.Draw(4, 0);
    // Everything the quad touched must be re-applied by the next D3D9 draw.
    bindingsValid_ = false;
    constantsValid_[0] = constantsValid_[1] = false;
    return D3D_OK;
}

HRESULT Device9::Clear(DWORD count, const D3DRECT* rects, DWORD flags, D3DCOLOR color, float z,
                       DWORD stencil) {
    if (!BindTargets())
        return D3D_OK;
    rhi::RenderTargetRef colors[4];
    std::memcpy(colors, boundRefs_, sizeof(colors));
    const std::uint32_t colorCount = boundTargetCount_;
    rhi::Texture* depth = boundDepth_;
    const UINT targetWidth = boundWidth_, targetHeight = boundHeight_;
    const D3DVIEWPORT9& v = state_.viewport;
    RECT viewport{static_cast<LONG>(v.X), static_cast<LONG>(v.Y), static_cast<LONG>(v.X + v.Width),
                  static_cast<LONG>(v.Y + v.Height)};
    if (count == 0 || rects == nullptr)
        return ClearRegion(viewport, flags, color, z, stencil, colors, colorCount, depth, targetWidth,
                           targetHeight);
    for (DWORD i = 0; i < count; ++i) {
        RECT r{std::max<LONG>(rects[i].x1, viewport.left), std::max<LONG>(rects[i].y1, viewport.top),
               std::min<LONG>(rects[i].x2, viewport.right), std::min<LONG>(rects[i].y2, viewport.bottom)};
        ClearRegion(r, flags, color, z, stencil, colors, colorCount, depth, targetWidth, targetHeight);
    }
    return D3D_OK;
}

HRESULT Device9::ColorFill(IDirect3DSurface9* surface, const RECT* rect, D3DCOLOR color) {
    Surface9* s = SurfaceOf(surface);
    if (s == nullptr)
        return D3DERR_INVALIDCALL;
    RECT r = rect != nullptr ? *rect : RECT{0, 0, static_cast<LONG>(s->Width()), static_cast<LONG>(s->Height())};
    if (s->RhiTexture() == nullptr) { // CPU surface
        if (s->Format().bytesPerPixel != 4)
            return D3DERR_INVALIDCALL;
        auto& shadow = s->Shadow();
        for (LONG y = r.top; y < r.bottom; ++y)
            for (LONG x = r.left; x < r.right; ++x)
                std::memcpy(&shadow[static_cast<std::size_t>(y) * s->Pitch() + x * 4], &color, 4);
        return D3D_OK;
    }
    const rhi::RenderTargetRef target = s->TargetRef();
    ClearRegion(r, D3DCLEAR_TARGET, color, 0, 0, &target, 1, nullptr, s->Width(), s->Height());
    s->MarkGpuWritten();
    bindingsValid_ = false;
    return D3D_OK;
}

HRESULT Device9::Blit(Surface9* source, const RECT& sourceRect,
                      const rhi::RenderTargetRef& destRef, const RECT& destRect, bool linear,
                      const rhi::Float4* output) {
    if (source->Format().depth)
        return D3DERR_INVALIDCALL;
    rhi::Texture* src = source->SampleableTexture(); // resolves a multisampled source
    rhi::Texture* dest = destRef.texture;
    if (src == nullptr || dest == nullptr)
        return D3DERR_INVALIDCALL;
    // The blit shader samples a 2D texture at its top level: a cube face or
    // mip level is first copied into a scratch 2D texture of its size.
    if (source->Face() != 0 || source->Level() != 0 ||
        src->Desc().kind != rhi::TextureKind::Tex2D) {
        rhi::Texture* scratch =
            ScratchTexture(source->Width(), source->Height(), src->Desc().format);
        if (scratch == nullptr)
            return D3DERR_OUTOFVIDEOMEMORY;
        Context().CopyTextureSubresource(scratch, 0, 0, src, source->Face(), source->Level());
        src = scratch;
    }
    return BlitTexture(src, sourceRect, destRef, destRect, linear, output);
}

rhi::Texture* Device9::ScratchTexture(UINT width, UINT height, rhi::Format format) {
    const auto key = std::make_tuple(width, height, static_cast<int>(format));
    auto found = blitScratch_.find(key);
    if (found == blitScratch_.end()) {
        rhi::TextureDesc sd;
        sd.width = width;
        sd.height = height;
        sd.format = format;
        sd.bindFlags = rhi::BindShaderResource;
        found = blitScratch_.emplace(key, rhi_->CreateTexture(sd, nullptr, 0)).first;
    }
    return found->second.get();
}

HRESULT Device9::BlitTexture(rhi::Texture* src, const RECT& sourceRect,
                             const rhi::RenderTargetRef& destRef, const RECT& destRect, bool linear,
                             const rhi::Float4* output) {
    rhi::Texture* dest = destRef.texture;
    auto& ctx = Context();
    rhi::PipelineDesc d;
    const bool hdr = output != nullptr && blitHdrPs_ != nullptr;
    d.vertexShader = blitVs_.get();
    d.pixelShader = hdr ? blitHdrPs_.get() : blitPs_.get();
    d.topology = rhi::Topology::TriangleStrip;
    d.raster.cull = rhi::Cull::None;
    d.depthStencil.depthEnable = false;
    d.depthStencil.depthWrite = false;
    d.renderTargetFormats[0] = dest->Desc().format;
    d.renderTargetCount = 1;
    d.depthStencilFormat = rhi::Format::Unknown;
    d.sampleCount = (std::max)(1u, dest->Desc().sampleCount);
    const std::uint64_t key = 0xB117000000ull + static_cast<std::uint64_t>(dest->Desc().format) +
                              (static_cast<std::uint64_t>(d.sampleCount) << 16) +
                              (hdr ? 0x1000000000ull : 0);
    auto found = pipelines_.find(key);
    if (found == pipelines_.end())
        found = pipelines_.emplace(key, rhi_->CreatePipeline(d)).first;
    if (found->second == nullptr)
        return D3DERR_INVALIDCALL;
    ctx.SetRenderTargetRefs(&destRef, 1, nullptr);
    rhi::Viewport vp;
    vp.x = static_cast<float>(destRect.left);
    vp.y = static_cast<float>(destRect.top);
    vp.width = static_cast<float>(destRect.right - destRect.left);
    vp.height = static_cast<float>(destRect.bottom - destRect.top);
    ctx.SetViewport(vp);
    ctx.SetPipeline(found->second.get());
    const float w = static_cast<float>(src->Desc().width), h = static_cast<float>(src->Desc().height);
    const rhi::Float4 uv = {sourceRect.left / w, sourceRect.top / h, sourceRect.right / w,
                            sourceRect.bottom / h};
    ctx.SetConstants(rhi::ShaderStage::Vertex, 0, &uv, 1);
    if (hdr)
        ctx.SetConstants(rhi::ShaderStage::Pixel, 0, output, 1);
    ctx.SetTexture(rhi::ShaderStage::Pixel, 0, src);
    rhi::SamplerDesc sampler;
    sampler.minFilter = sampler.magFilter = linear ? rhi::Filter::Linear : rhi::Filter::Point;
    sampler.addressU = sampler.addressV = rhi::Address::Clamp;
    ctx.SetSampler(rhi::ShaderStage::Pixel, 0, sampler);
    for (std::uint32_t i = 0; i < kMaxStreams; ++i)
        ctx.SetVertexBuffer(i, nullptr, 0, 0);
    ctx.Draw(4, 0);
    bindingsValid_ = false;
    texturesValid_ = samplersValid_ = false;
    constantsValid_[0] = constantsValid_[1] = false;
    return D3D_OK;
}

HRESULT Device9::StretchRect(IDirect3DSurface9* source, const RECT* sourceRect,
                             IDirect3DSurface9* dest, const RECT* destRect,
                             D3DTEXTUREFILTERTYPE filter) {
    Surface9* src = SurfaceOf(source);
    Surface9* dst = SurfaceOf(dest);
    if (src == nullptr || dst == nullptr)
        return D3DERR_INVALIDCALL;
    const RECT sr = sourceRect != nullptr ? *sourceRect
                                          : RECT{0, 0, static_cast<LONG>(src->Width()), static_cast<LONG>(src->Height())};
    const RECT dr = destRect != nullptr ? *destRect
                                        : RECT{0, 0, static_cast<LONG>(dst->Width()), static_cast<LONG>(dst->Height())};
    if (src->Format().depth || dst->Format().depth) {
        // D3D9 allows depth StretchRect only as a whole-surface, same-size copy.
        rhi::Texture* s = src->RhiTexture();
        rhi::Texture* d = dst->RhiTexture();
        if (!src->Format().depth || !dst->Format().depth || s == nullptr || d == nullptr ||
            sourceRect != nullptr || destRect != nullptr || src->Width() != dst->Width() ||
            src->Height() != dst->Height() ||
            s->Desc().sampleCount != d->Desc().sampleCount ||
            s->Desc().format != d->Desc().format)
            return D3DERR_INVALIDCALL;
        Context().CopyTexture(d, s);
        bindingsValid_ = false;
        texturesValid_ = false;
        return D3D_OK;
    }
    if (dst->RhiTexture() == nullptr) {
        // CPU destination: read back and copy (no scaling).
        src->ReadBack();
        auto& s = src->Shadow();
        auto& d = dst->Shadow();
        const UINT bpp = (std::min)(src->Format().bytesPerPixel, dst->Format().bytesPerPixel);
        for (LONG y = 0; y < (std::min)(sr.bottom - sr.top, dr.bottom - dr.top); ++y)
            std::memcpy(&d[static_cast<std::size_t>(dr.top + y) * dst->Pitch() + dr.left * bpp],
                        &s[static_cast<std::size_t>(sr.top + y) * src->Pitch() + sr.left * bpp],
                        static_cast<std::size_t>((std::min)(sr.right - sr.left, dr.right - dr.left)) * bpp);
        return D3D_OK;
    }
    if (src->RhiTexture() == nullptr) {
        // CPU source: upload into the destination region.
        if (sr.right - sr.left != dr.right - dr.left || sr.bottom - sr.top != dr.bottom - dr.top) {
            // Another size: through a texture of its own.
            const FormatInfo& format = src->Format();
            rhi::Texture* scratch =
                format.compressed || format.rhiFormat == rhi::Format::Unknown
                    ? nullptr
                    : ScratchTexture(src->Width(), src->Height(), format.rhiFormat);
            if (scratch == nullptr)
                return D3DERR_INVALIDCALL;
            const std::uint8_t* pixels = src->Shadow().data();
            std::uint32_t pitch = src->Pitch();
            std::vector<std::uint8_t> converted;
            if (format.convert) {
                const std::uint32_t row = src->Width() * rhi::FormatSize(format.rhiFormat);
                converted.resize(std::size_t(row) * src->Height());
                ConvertToRhi(format, pixels, pitch, converted.data(), row, src->Width(),
                             src->Height());
                pixels = converted.data();
                pitch = row;
            }
            Context().UpdateTexture(scratch, 0, nullptr, pixels, pitch);
            const HRESULT hr = BlitTexture(scratch, sr, dst->TargetRef(), dr,
                                           filter != D3DTEXF_POINT && filter != D3DTEXF_NONE);
            if (SUCCEEDED(hr))
                dst->MarkGpuWritten();
            return hr;
        }
        auto& s = src->Shadow();
        auto& d = dst->Shadow();
        if (src->Format().format == dst->Format().format) {
            const UINT bpp = src->Format().bytesPerPixel;
            for (LONG y = 0; y < (std::min)(sr.bottom - sr.top, dr.bottom - dr.top); ++y)
                std::memcpy(&d[static_cast<std::size_t>(dr.top + y) * dst->Pitch() + dr.left * bpp],
                            &s[static_cast<std::size_t>(sr.top + y) * src->Pitch() + sr.left * bpp],
                            static_cast<std::size_t>((std::min)(sr.right - sr.left, dr.right - dr.left)) * bpp);
            dst->Upload(&dr);
        }
        return D3D_OK;
    }
    const bool sameSize = (sr.right - sr.left) == (dr.right - dr.left) && (sr.bottom - sr.top) == (dr.bottom - dr.top);
    const bool whole = sr.left == 0 && sr.top == 0 && dr.left == 0 && dr.top == 0 &&
                       static_cast<UINT>(sr.right) == src->Width() && static_cast<UINT>(sr.bottom) == src->Height() &&
                       src->Width() == dst->Width() && src->Height() == dst->Height();
    if (whole && sameSize && src->RhiTexture()->Desc().format == dst->RhiTexture()->Desc().format &&
        !src->IsTextureLevel() && !dst->IsTextureLevel()) {
        Context().CopyTexture(dst->RhiTexture(), src->RhiTexture());
        bindingsValid_ = false;
    } else if (whole && sameSize &&
               src->RhiTexture()->Desc().format == dst->RhiTexture()->Desc().format) {
        // Face / mip to face / mip of the same size: a subresource copy.
        Context().CopyTextureSubresource(dst->RhiTexture(), dst->Face(), dst->Level(),
                                         src->RhiTexture(), src->Face(), src->Level());
        bindingsValid_ = false;
        texturesValid_ = false;
    } else {
        Blit(src, sr, dst->TargetRef(), dr, filter != D3DTEXF_POINT && !sameSize);
    }
    dst->MarkGpuWritten();
    return D3D_OK;
}

HRESULT Device9::GetRenderTargetData(IDirect3DSurface9* renderTarget, IDirect3DSurface9* dest) {
    Surface9* src = SurfaceOf(renderTarget);
    Surface9* dst = SurfaceOf(dest);
    if (src == nullptr || dst == nullptr || src->Width() != dst->Width() || src->Height() != dst->Height())
        return D3DERR_INVALIDCALL;
    src->ReadBack();
    auto& s = src->Shadow();
    auto& d = dst->Shadow();
    std::memcpy(d.data(), s.data(), (std::min)(s.size(), d.size()));
    return D3D_OK;
}

HRESULT Device9::GetFrontBufferData(UINT, IDirect3DSurface9* dest) {
    return backBuffer_ ? GetRenderTargetData(backBuffer_.Get(), dest) : D3DERR_INVALIDCALL;
}

HRESULT Device9::UpdateSurface(IDirect3DSurface9* source, const RECT* sourceRect,
                               IDirect3DSurface9* dest, const POINT* destPoint) {
    Surface9* src = SurfaceOf(source);
    Surface9* dst = SurfaceOf(dest);
    if (src == nullptr || dst == nullptr || src->Format().format != dst->Format().format)
        return D3DERR_INVALIDCALL;
    const RECT sr = sourceRect != nullptr ? *sourceRect
                                          : RECT{0, 0, static_cast<LONG>(src->Width()), static_cast<LONG>(src->Height())};
    const POINT dp = destPoint != nullptr ? *destPoint : POINT{0, 0};
    const FormatInfo& f = src->Format();
    auto& s = src->Shadow();
    auto& d = dst->Shadow();
    const UINT rows = D3D9Rows(f, static_cast<UINT>(sr.bottom - sr.top));
    const UINT rowBytes = f.compressed ? ((static_cast<UINT>(sr.right - sr.left) + 3) / 4) * f.bytesPerPixel
                                       : static_cast<UINT>(sr.right - sr.left) * f.bytesPerPixel;
    const UINT sRow0 = f.compressed ? static_cast<UINT>(sr.top) / 4 : static_cast<UINT>(sr.top);
    const UINT dRow0 = f.compressed ? static_cast<UINT>(dp.y) / 4 : static_cast<UINT>(dp.y);
    const UINT sx = f.compressed ? static_cast<UINT>(sr.left) / 4 * f.bytesPerPixel : sr.left * f.bytesPerPixel;
    const UINT dx = f.compressed ? static_cast<UINT>(dp.x) / 4 * f.bytesPerPixel : dp.x * f.bytesPerPixel;
    for (UINT y = 0; y < rows; ++y)
        std::memcpy(&d[static_cast<std::size_t>(dRow0 + y) * dst->Pitch() + dx],
                    &s[static_cast<std::size_t>(sRow0 + y) * src->Pitch() + sx], rowBytes);
    const RECT dr{dp.x, dp.y, dp.x + (sr.right - sr.left), dp.y + (sr.bottom - sr.top)};
    dst->Upload(&dr);
    return D3D_OK;
}

HRESULT Device9::UpdateTexture(IDirect3DBaseTexture9* source, IDirect3DBaseTexture9* dest) {
    void* a = nullptr;
    void* b = nullptr;
    if (source == nullptr || dest == nullptr ||
        FAILED(source->QueryInterface(kIidEmulatedTexture, &a)) ||
        FAILED(dest->QueryInterface(kIidEmulatedTexture, &b)))
        return D3DERR_INVALIDCALL;
    const D3DRESOURCETYPE type = source->GetType();
    if (type != dest->GetType())
        return D3DERR_INVALIDCALL;
    if (type == D3DRTYPE_CUBETEXTURE) {
        auto* src = static_cast<CubeTexture9*>(static_cast<TextureContainer9*>(a));
        auto* dst = static_cast<CubeTexture9*>(static_cast<TextureContainer9*>(b));
        const UINT levels = (std::min)(src->Levels(), dst->Levels());
        for (UINT face = 0; face < 6; ++face)
            for (UINT i = 0; i < levels; ++i) {
                auto& s = src->Face(face, i)->Shadow();
                auto& d = dst->Face(face, i)->Shadow();
                if (s.size() != d.size())
                    return D3DERR_INVALIDCALL;
                d = s;
                dst->Face(face, i)->Upload(nullptr);
            }
        dst->MarkMipsDirty();
        return D3D_OK;
    }
    if (type == D3DRTYPE_VOLUMETEXTURE) {
        auto* src = static_cast<VolumeTexture9*>(static_cast<TextureContainer9*>(a));
        auto* dst = static_cast<VolumeTexture9*>(static_cast<TextureContainer9*>(b));
        const UINT levels = (std::min)(src->Levels(), dst->Levels());
        for (UINT i = 0; i < levels; ++i) {
            auto& s = src->Level(i)->Shadow();
            auto& d = dst->Level(i)->Shadow();
            if (s.size() != d.size())
                return D3DERR_INVALIDCALL;
            d = s;
            dst->Level(i)->Upload();
        }
        return D3D_OK;
    }
    auto* src = static_cast<Texture9*>(static_cast<TextureContainer9*>(a));
    auto* dst = static_cast<Texture9*>(static_cast<TextureContainer9*>(b));
    const UINT levels = (std::min)(src->Levels(), dst->Levels());
    for (UINT i = 0; i < levels; ++i) {
        auto& s = src->Level(i)->Shadow();
        auto& d = dst->Level(i)->Shadow();
        if (s.size() != d.size())
            return D3DERR_INVALIDCALL;
        d = s;
        dst->Level(i)->Upload(nullptr);
    }
    dst->MarkMipsDirty();
    return D3D_OK;
}

namespace {

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCHITTEST:
        return HTTRANSPARENT; // mouse input goes to the parent, as with plain D3D9
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

HWND CreateOverlay(HWND parent, const RECT& rect) {
    static const wchar_t kClass[] = L"MikuDanceStudioPresentOverlay";
    static const bool registered = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = OverlayProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = nullptr; // the parent decides the cursor
        wc.lpszClassName = kClass;
        return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    if (!registered)
        return nullptr;
    HWND overlay = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_DISABLED,
                                   rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                                   parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (overlay != nullptr)
        SetWindowPos(overlay, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return overlay;
}

} // namespace

Device9::SwapChainEntry::~SwapChainEntry() {
    swapChain.reset();
    if (overlay != nullptr && IsWindow(overlay))
        DestroyWindow(overlay);
}

HRESULT Device9::Present(const RECT* source, const RECT* dest, HWND window, const RGNDATA*) {
    ++frameNumber_; // POSITION1 is the position of the frame before
    HWND target = window != nullptr ? window : (pp_.hDeviceWindow != nullptr ? pp_.hDeviceWindow : window_);
    RECT client{};
    if (target == nullptr || !GetClientRect(target, &client))
        return D3D_OK;
    if (client.right <= 0 || client.bottom <= 0)
        return D3D_OK; // minimised
    // D3D9 semantics: the source rect of the back buffer goes to the dest rect
    // of the window (whole buffer / whole client area when null).
    const RECT sr = source != nullptr ? *source
                                      : RECT{0, 0, static_cast<LONG>(backBuffer_->Width()),
                                             static_cast<LONG>(backBuffer_->Height())};
    RECT dr = dest != nullptr ? *dest : client;
    RECT visible{};
    if (!IntersectRect(&visible, &dr, &client))
        return D3D_OK;
    const UINT width = static_cast<UINT>(dr.right - dr.left);
    const UINT height = static_cast<UINT>(dr.bottom - dr.top);
    FlushResources();
    auto& entry = swapChains_[target];
    // Tells the application once that the GPU was removed.
    const auto reportIfLost = [this](bool lost) {
        if (deviceLostReported_)
            return;
        const std::string reason = rhi_->RemovedReason();
        if (!lost && reason.empty())
            return;
        deviceLostReported_ = true;
        NotifyDeviceLost(reason.empty() ? std::string("Present reported a removed device") : reason);
    };
    if (entry.overlay == nullptr || !IsWindow(entry.overlay)) {
        entry.swapChain.reset();
        entry.overlay = CreateOverlay(target, dr);
        if (entry.overlay == nullptr) {
            rhi::DebugLog("d3d9rhi: could not create the present window");
            swapChains_.erase(target);
            return D3DERR_DRIVERINTERNALERROR;
        }
    } else {
        RECT current{};
        GetWindowRect(entry.overlay, &current);
        MapWindowPoints(HWND_DESKTOP, target, reinterpret_cast<POINT*>(&current), 2);
        if (!EqualRect(&current, &dr))
            SetWindowPos(entry.overlay, HWND_TOP, dr.left, dr.top, static_cast<int>(width),
                         static_cast<int>(height), SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (entry.swapChain == nullptr) {
        const rhi::Format format = outputMode_ == OutputMode::Hdr     ? rhi::Format::RGBA16_Float
                                   : outputMode_ == OutputMode::Sdr10 ? rhi::Format::RGB10A2_UNorm
                                                                      : rhi::Format::BGRA8_UNorm;
        entry.swapChain = rhi_->CreateSwapChain(entry.overlay, width, height, format);
        if (entry.swapChain == nullptr) {
            rhi::DebugLog("d3d9rhi: CreateSwapChain failed");
            swapChains_.erase(target);
            reportIfLost(false);
            return D3DERR_DRIVERINTERNALERROR;
        }
        if (outputMode_ == OutputMode::Hdr && !entry.swapChain->SetColorSpaceScRgb())
            rhi::DebugLog("d3d9rhi: scRGB colour space was refused (HDR output)");
        entry.peakNits = entry.swapChain->MaxLuminance();
        entry.width = width;
        entry.height = height;
    } else if (entry.width != width || entry.height != height) {
        if (!entry.swapChain->Resize(width, height)) {
            reportIfLost(entry.swapChain->Lost());
            return D3DERR_DRIVERINTERNALERROR;
        }
        entry.width = width;
        entry.height = height;
    }
    rhi::Texture* backTexture = entry.swapChain->BackBuffer();
    const RECT full{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    const bool scaled = (sr.right - sr.left) != static_cast<LONG>(width) ||
                        (sr.bottom - sr.top) != static_cast<LONG>(height);
    // Output transform: scRGB for HDR, optional tone mapping of values above
    // white (the back buffer is half float outside 8-bit mode).
    rhi::Float4 transform{};
    const rhi::Float4* output = nullptr;
    if (outputMode_ == OutputMode::Hdr || (outputMode_ == OutputMode::Sdr10 && tonemap_ != 0)) {
        const float peakNits = hdrPeakNits_ > 0 ? hdrPeakNits_
                               : entry.peakNits >= 100.0f ? entry.peakNits
                                                          : 1000.0f;
        transform = {hdrScale_, (std::max)(peakNits / 80.0f, hdrScale_), static_cast<float>(tonemap_),
                     outputMode_ == OutputMode::Hdr ? 1.0f : 0.0f};
        output = &transform;
    }
    Blit(backBuffer_.Get(), sr, rhi::RenderTargetRef{backTexture, 0, 0}, full, scaled, output);
    if (timingEnabled_) {
        Context().EndTimingFrame();
        timingKey_.clear();
    }
    const double presentStart = NowMs();
    entry.swapChain->Present(pp_.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE ? 0 : 1);
    if (entry.swapChain->Lost())
        reportIfLost(true);
    const double presentEnd = NowMs();
    stats_.presentMs += presentEnd - presentStart;
    if (lastPresentEnd_ != 0)
        stats_.frameMs += presentEnd - lastPresentEnd_;
    lastPresentEnd_ = presentEnd;
    stats_.frames++;
    ReportStats();
    // The command list may have been restarted: re-apply everything.
    bindingsValid_ = false;
    texturesValid_ = false;
    constantsValid_[0] = constantsValid_[1] = false;
    return D3D_OK;
}

// ---- interop -------------------------------------------------------------------------

bool Device9::RunCompute(const char* label, IDirect3DBaseTexture9* const* written, std::size_t count,
                         const std::function<bool(rhi::Context&, const rhi::HostSlots&)>& record) {
    FlushResources();
    if (TextureContainer9::PendingMipTextures() != 0)
        ResolveAutoGenMips();
    if (timingEnabled_ && label != nullptr)
        TimeSection(label);
    rhi::HostSlots host;
    for (int slot = 0; slot < 16; ++slot) {
        host.textures[slot] = TextureOf(state_.textures[slot].Get());
        host.samplers[slot] = SamplerFromState(state_.samplerStates[slot]);
    }
    const bool ok = record(Context(), host);
    for (std::size_t i = 0; i < count; ++i) {
        void* object = nullptr;
        if (written[i] != nullptr && SUCCEEDED(written[i]->QueryInterface(kIidEmulatedTexture, &object)))
            static_cast<TextureContainer9*>(object)->MarkGpuWritten();
    }
    InvalidateBindings(); // D3D11 dropped the render targets / SRVs it wrote
    return ok;
}

bool Device9::CaptureBackBuffer(std::vector<float>* rgba, std::uint32_t* width, std::uint32_t* height) {
    if (backBuffer_.Get() == nullptr)
        return false;
    rhi::Texture* texture = backBuffer_->SampleableTexture(); // resolves MSAA
    if (texture == nullptr)
        return false;
    FlushResources();
    std::vector<std::uint8_t> pixels;
    if (!rhi_->ReadTexture(texture, &pixels))
        return false;
    const auto& d = texture->Desc();
    const std::size_t count = static_cast<std::size_t>(d.width) * d.height;
    rgba->assign(count * 4, 0.0f);
    const auto toLinear = [](float v) {
        const float a = v < 0 ? -v : v;
        const float l = a <= 0.04045f ? a / 12.92f : std::pow((a + 0.055f) / 1.055f, 2.4f);
        return v < 0 ? -l : l;
    };
    if (d.format == rhi::Format::RGBA16_Float && pixels.size() >= count * 8) {
        const auto* h = reinterpret_cast<const std::uint16_t*>(pixels.data());
        for (std::size_t i = 0; i < count * 4; ++i) {
            const std::uint16_t bits = h[i];
            const std::uint32_t sign = (bits & 0x8000u) << 16;
            std::uint32_t e = (bits >> 10) & 0x1Fu, m = bits & 0x3FFu, f;
            if (e == 0) {
                f = sign; // zero / subnormal (treated as zero)
            } else if (e == 31) {
                f = sign | 0x7F800000u | (m << 13);
            } else {
                f = sign | ((e + 112) << 23) | (m << 13);
            }
            float value;
            std::memcpy(&value, &f, 4);
            (*rgba)[i] = (i % 4) == 3 ? value : toLinear(value);
        }
    } else if ((d.format == rhi::Format::BGRA8_UNorm || d.format == rhi::Format::RGBA8_UNorm) &&
               pixels.size() >= count * 4) {
        const bool bgra = d.format == rhi::Format::BGRA8_UNorm;
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* p = &pixels[i * 4];
            (*rgba)[i * 4] = toLinear((bgra ? p[2] : p[0]) / 255.0f);
            (*rgba)[i * 4 + 1] = toLinear(p[1] / 255.0f);
            (*rgba)[i * 4 + 2] = toLinear((bgra ? p[0] : p[2]) / 255.0f);
            (*rgba)[i * 4 + 3] = p[3] / 255.0f;
        }
    } else {
        return false;
    }
    *width = d.width;
    *height = d.height;
    return true;
}

bool Device9::BindForNative() {
    FlushResources();
    const bool ok = BindTargets();
    return ok;
}

} // namespace mikudancestudio::d3d9rhi

// Resource objects of the D3D9-on-RHI emulation: surfaces, textures,
// vertex/index buffers, vertex declarations, shaders, queries, state blocks.
#include "d3d9rhi_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <type_traits>

#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::d3d9rhi {

namespace {

template <typename... Interfaces> bool IidIn(REFIID riid) {
    return ((riid == __uuidof(Interfaces)) || ...);
}

std::string GuidKey(REFGUID guid) {
    return std::string(reinterpret_cast<const char*>(&guid), sizeof(GUID));
}

} // namespace

// ---- ResourceBase --------------------------------------------------------------

ResourceBase::ResourceBase(Device9* device) : device_(device) {
    if (device_ != nullptr)
        device_->ResourceCreated();
}

ResourceBase::~ResourceBase() {
    if (device_ != nullptr)
        device_->ResourceDestroyed();
}

ULONG ResourceBase::AddRefImpl() {
    return ++refs_;
}

ULONG ResourceBase::ReleaseImpl() {
    const ULONG count = --refs_;
    if (count == 0)
        FinalRelease();
    return count;
}

HRESULT ResourceBase::SetPrivateDataImpl(REFGUID guid, const void* data, DWORD size, DWORD flags) {
    if (flags & D3DSPD_IUNKNOWN)
        return D3DERR_INVALIDCALL; // not used by the host
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    privateData_[GuidKey(guid)].assign(bytes, bytes + size);
    return D3D_OK;
}

HRESULT ResourceBase::GetPrivateDataImpl(REFGUID guid, void* data, DWORD* size) {
    auto it = privateData_.find(GuidKey(guid));
    if (it == privateData_.end())
        return D3DERR_NOTFOUND;
    if (data == nullptr || *size < it->second.size()) {
        *size = static_cast<DWORD>(it->second.size());
        return data == nullptr ? D3D_OK : D3DERR_MOREDATA;
    }
    std::memcpy(data, it->second.data(), it->second.size());
    *size = static_cast<DWORD>(it->second.size());
    return D3D_OK;
}

HRESULT ResourceBase::FreePrivateDataImpl(REFGUID guid) {
    return privateData_.erase(GuidKey(guid)) != 0 ? D3D_OK : D3DERR_NOTFOUND;
}

#define MDS_GET_DEVICE                                                                             \
    if (out == nullptr)                                                                            \
        return D3DERR_INVALIDCALL;                                                                 \
    *out = device();                                                                               \
    device()->AddRef();                                                                            \
    return D3D_OK

// ---- Surface9 ----------------------------------------------------------------------

Surface9::Surface9(Device9* device, Kind kind, UINT width, UINT height, D3DFORMAT format,
                   D3DPOOL pool, DWORD usage, bool lockable, UINT samples, D3DMULTISAMPLE_TYPE type,
                   DWORD quality)
    : ResourceBase(device), kind_(kind), width_(width), height_(height), pool_(pool),
      usage_(usage), lockable_(lockable), samples_((std::max)(1u, samples)), msType_(type),
      msQuality_(quality) {
    LookupFormat(format, &format_);
    if (kind == Kind::OffscreenPlain)
        return; // CPU only
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = format_.rhiFormat;
    desc.sampleCount = samples_;
    // A multisampled colour surface is only rendered to; reads go through
    // SampleableTexture(), which resolves it.
    desc.bindFlags = kind == Kind::DepthStencil ? rhi::BindDepthStencil
                     : samples_ > 1             ? rhi::BindRenderTarget
                                                : (rhi::BindRenderTarget | rhi::BindShaderResource);
    texture_ = device->Rhi().CreateTexture(desc, nullptr, 0);
}

void Surface9::SetStorageFormat(rhi::Format format) {
    if (texture_ == nullptr || texture_->Desc().format == format)
        return;
    rhi::TextureDesc desc = texture_->Desc();
    desc.format = format;
    auto replacement = device()->Rhi().CreateTexture(desc, nullptr, 0);
    if (replacement != nullptr) {
        texture_ = std::move(replacement);
        resolved_.reset();
    }
}

namespace {

float HalfToFloat(std::uint16_t h) {
    const std::uint32_t sign = (h & 0x8000u) << 16;
    std::uint32_t exponent = (h >> 10) & 0x1Fu;
    std::uint32_t mantissa = h & 0x3FFu;
    std::uint32_t bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else { // subnormal
            exponent = 1;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3FFu;
            bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7F800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

std::uint16_t FloatToHalf(float f) {
    std::uint32_t bits;
    std::memcpy(&bits, &f, 4);
    const std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16) & 0x8000u);
    const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127 + 15;
    const std::uint32_t mantissa = bits & 0x7FFFFFu;
    if (exponent <= 0)
        return sign; // tiny values (8-bit sources never produce subnormals)
    if (exponent >= 31)
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    return static_cast<std::uint16_t>(sign | (exponent << 10) | ((mantissa + 0x1000u) >> 13));
}

std::uint8_t ToUnorm8(float v) {
    v = v < 0 ? 0 : (v > 1 ? 1 : v);
    return static_cast<std::uint8_t>(v * 255.0f + 0.5f);
}

// The SDR tone curves of the present shader (kBlitHdrPs), for 8-bit read-back
// (AVI recording, screenshots) of a half-float back buffer: 1 soft knee from
// 0.8 to 1.0 on the brightest channel, 2 ACES filmic on linear values.
void ToneMapSdr(float* rgb, int mode) {
    if (mode == 1) {
        const float m = (std::max)(rgb[0], (std::max)(rgb[1], rgb[2]));
        if (m > 0.8f) {
            const float mapped = 0.8f + 0.2f * (1.0f - std::exp(-(m - 0.8f) / 0.2f));
            for (int i = 0; i < 3; ++i)
                rgb[i] *= mapped / m;
        }
    } else if (mode == 2) {
        for (int i = 0; i < 3; ++i) {
            float v = (std::max)(rgb[i], 0.0f);
            v = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); // to linear
            v = (v * (2.51f * v + 0.03f)) / (v * (2.43f * v + 0.59f) + 0.14f);
            v = v < 0 ? 0 : (v > 1 ? 1 : v);
            rgb[i] = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        }
    }
}

// RGBA16_Float storage <-> the 8-bit layout of `layout` (BGRA8 or RGBA8).
void HalfToUnorm8(const std::uint8_t* src, std::uint32_t srcPitch, std::uint8_t* dst,
                  std::uint32_t dstPitch, std::uint32_t width, std::uint32_t rows, bool bgra,
                  int tonemap = 0) {
    for (std::uint32_t y = 0; y < rows; ++y) {
        const auto* s = reinterpret_cast<const std::uint16_t*>(src + static_cast<std::size_t>(y) * srcPitch);
        std::uint8_t* d = dst + static_cast<std::size_t>(y) * dstPitch;
        for (std::uint32_t x = 0; x < width; ++x) {
            float rgb[3] = {HalfToFloat(s[x * 4]), HalfToFloat(s[x * 4 + 1]), HalfToFloat(s[x * 4 + 2])};
            if (tonemap != 0)
                ToneMapSdr(rgb, tonemap);
            const std::uint8_t r = ToUnorm8(rgb[0]), g = ToUnorm8(rgb[1]), b = ToUnorm8(rgb[2]),
                               a = ToUnorm8(HalfToFloat(s[x * 4 + 3]));
            d[x * 4] = bgra ? b : r;
            d[x * 4 + 1] = g;
            d[x * 4 + 2] = bgra ? r : b;
            d[x * 4 + 3] = a;
        }
    }
}

void Unorm8ToHalf(const std::uint8_t* src, std::uint32_t srcPitch, std::uint8_t* dst,
                  std::uint32_t dstPitch, std::uint32_t width, std::uint32_t rows, bool bgra) {
    for (std::uint32_t y = 0; y < rows; ++y) {
        const std::uint8_t* s = src + static_cast<std::size_t>(y) * srcPitch;
        auto* d = reinterpret_cast<std::uint16_t*>(dst + static_cast<std::size_t>(y) * dstPitch);
        for (std::uint32_t x = 0; x < width; ++x) {
            const float r = s[x * 4 + (bgra ? 2 : 0)] / 255.0f, g = s[x * 4 + 1] / 255.0f,
                        b = s[x * 4 + (bgra ? 0 : 2)] / 255.0f, a = s[x * 4 + 3] / 255.0f;
            d[x * 4] = FloatToHalf(r);
            d[x * 4 + 1] = FloatToHalf(g);
            d[x * 4 + 2] = FloatToHalf(b);
            d[x * 4 + 3] = FloatToHalf(a);
        }
    }
}

void SwapRedBlue(std::uint8_t* pixels, std::uint32_t pitch, std::uint32_t width, std::uint32_t rows) {
    for (std::uint32_t y = 0; y < rows; ++y) {
        std::uint8_t* p = pixels + static_cast<std::size_t>(y) * pitch;
        for (std::uint32_t x = 0; x < width; ++x)
            std::swap(p[x * 4], p[x * 4 + 2]);
    }
}

} // namespace

rhi::Texture* Surface9::SampleableTexture() {
    rhi::Texture* texture = RhiTexture();
    if (texture == nullptr || samples_ <= 1 || format_.depth)
        return texture;
    if (resolved_ == nullptr) {
        rhi::TextureDesc desc = texture->Desc();
        desc.sampleCount = 1;
        desc.bindFlags = rhi::BindRenderTarget | rhi::BindShaderResource;
        resolved_ = device()->Rhi().CreateTexture(desc, nullptr, 0);
        if (resolved_ == nullptr)
            return nullptr;
    }
    device()->FlushResources();
    device()->Rhi().ImmediateContext().CopyTexture(resolved_.get(), texture); // MSAA resolve
    return resolved_.get();
}

Surface9::Surface9(TextureContainer9* container, Device9* device, UINT level, UINT face)
    : ResourceBase(device), kind_(Kind::TextureLevel), container_(container), level_(level),
      face_(face) {
    width_ = (std::max)(1u, container->Width() >> level);
    height_ = (std::max)(1u, container->Height() >> level);
    format_ = container->Format();
    pool_ = container->Pool();
    usage_ = container->Usage();
}

Surface9::~Surface9() {
    if (dc_ != nullptr) {
        SelectObject(dc_, oldBitmap_);
        DeleteDC(dc_);
    }
    if (dib_ != nullptr)
        DeleteObject(dib_);
}

HRESULT Surface9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == kIidEmulatedSurface) {
        *object = this; // private interop id: no AddRef
        return S_OK;
    }
    if (IidIn<IUnknown, IDirect3DResource9, IDirect3DSurface9>(riid)) {
        *object = static_cast<IDirect3DSurface9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

ULONG Surface9::AddRef() {
    return container_ != nullptr ? container_->Com()->AddRef() : AddRefImpl();
}

ULONG Surface9::Release() {
    return container_ != nullptr ? container_->Com()->Release() : ReleaseImpl();
}

HRESULT Surface9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

HRESULT Surface9::SetPrivateData(REFGUID guid, const void* data, DWORD size, DWORD flags) {
    return SetPrivateDataImpl(guid, data, size, flags);
}
HRESULT Surface9::GetPrivateData(REFGUID guid, void* data, DWORD* size) {
    return GetPrivateDataImpl(guid, data, size);
}
HRESULT Surface9::FreePrivateData(REFGUID guid) {
    return FreePrivateDataImpl(guid);
}
DWORD Surface9::SetPriority(DWORD p) {
    const DWORD old = priority;
    priority = p;
    return old;
}
DWORD Surface9::GetPriority() {
    return priority;
}

HRESULT Surface9::GetContainer(REFIID riid, void** out) {
    if (out == nullptr)
        return D3DERR_INVALIDCALL;
    if (container_ != nullptr)
        return container_->Com()->QueryInterface(riid, out);
    return device()->QueryInterface(riid, out);
}

HRESULT Surface9::GetDesc(D3DSURFACE_DESC* desc) {
    if (desc == nullptr)
        return D3DERR_INVALIDCALL;
    desc->Format = format_.format;
    desc->Type = D3DRTYPE_SURFACE;
    desc->Usage = kind_ == Kind::RenderTarget || kind_ == Kind::BackBuffer ? D3DUSAGE_RENDERTARGET
                  : kind_ == Kind::DepthStencil                            ? D3DUSAGE_DEPTHSTENCIL
                                                                           : usage_;
    desc->Pool = pool_;
    desc->MultiSampleType = msType_;
    desc->MultiSampleQuality = msQuality_;
    desc->Width = width_;
    desc->Height = height_;
    return D3D_OK;
}

rhi::Texture* Surface9::RhiTexture() const {
    return container_ != nullptr ? container_->RhiTexture() : texture_.get();
}

void Surface9::ReplaceRhiTexture(std::unique_ptr<rhi::Texture> texture) {
    texture_ = std::move(texture);
    resolved_.reset();
    if (texture_ != nullptr) {
        width_ = texture_->Desc().width;
        height_ = texture_->Desc().height;
    }
    shadow_.clear();
}

std::uint32_t Surface9::Pitch() const {
    return D3D9Pitch(format_, width_);
}

std::vector<std::uint8_t>& Surface9::Shadow() {
    const std::size_t size = static_cast<std::size_t>(Pitch()) * D3D9Rows(format_, height_);
    if (shadow_.size() != size)
        shadow_.assign(size, 0);
    return shadow_;
}

void Surface9::ReadBack() {
    rhi::Texture* texture = SampleableTexture();
    // RHI read-back covers mip 0 of a plain 2D texture only.
    if (texture == nullptr || format_.depth || level_ != 0 || face_ != 0 ||
        texture->Desc().kind != rhi::TextureKind::Tex2D)
        return;
    device()->FlushResources();
    std::vector<std::uint8_t> pixels;
    const double start = NowMs();
    const bool ok = device()->Rhi().ReadTexture(texture, &pixels); // waits for the GPU
    device()->Stats().readbacks++;
    device()->Stats().readbackMs += NowMs() - start;
    if (!ok)
        return;
    auto& shadow = Shadow();
    std::uint32_t srcPitch = rhi::RowPitch(texture->Desc().format, width_);
    if (texture->Desc().format == rhi::Format::RGBA16_Float &&
        format_.rhiFormat != rhi::Format::RGBA16_Float && format_.bytesPerPixel == 4) {
        // HDR / 10-bit back buffer stored as half floats: back to 8 bits.
        std::vector<std::uint8_t> narrow(static_cast<std::size_t>(width_) * 4 * height_);
        // Same tone mapping as on screen (10-bit / HDR output), so recordings
        // and screenshots match what was shown instead of clipping at 1.0.
        HalfToUnorm8(pixels.data(), srcPitch, narrow.data(), width_ * 4, width_, height_,
                     format_.rhiFormat == rhi::Format::BGRA8_UNorm, device()->CaptureToneMap());
        pixels.swap(narrow);
        srcPitch = width_ * 4;
    } else if (texture->Desc().format == rhi::Format::RGBA8_UNorm &&
               format_.rhiFormat == rhi::Format::BGRA8_UNorm) {
        SwapRedBlue(pixels.data(), srcPitch, width_, height_); // RGBA8 storage of a compute output
    }
    ConvertFromRhi(format_, pixels.data(), srcPitch, shadow.data(), Pitch(), width_,
                   D3D9Rows(format_, height_));
    gpuNewer_ = false;
}

void Surface9::Upload(const RECT* rect) {
    rhi::Texture* texture = RhiTexture();
    if (texture == nullptr || format_.depth)
        return;
    if (container_ != nullptr && level_ == 0)
        container_->MarkMipsDirty(); // CPU writes to level 0 of an autogen texture
    RECT r{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    if (rect != nullptr) {
        r = *rect;
        if (format_.compressed) {
            r.left &= ~3;
            r.top &= ~3;
            r.right = std::min<LONG>((r.right + 3) & ~3, static_cast<LONG>((width_ + 3) & ~3u));
            r.bottom = std::min<LONG>((r.bottom + 3) & ~3, static_cast<LONG>((height_ + 3) & ~3u));
        }
    }
    const auto w = static_cast<std::uint32_t>(r.right - r.left);
    const auto h = static_cast<std::uint32_t>(r.bottom - r.top);
    if (w == 0 || h == 0)
        return;
    auto& shadow = Shadow();
    const std::uint32_t rows = D3D9Rows(format_, h);
    const std::uint32_t firstRow = format_.compressed ? static_cast<std::uint32_t>(r.top) / 4
                                                      : static_cast<std::uint32_t>(r.top);
    const std::uint32_t xBytes = format_.compressed
                                     ? static_cast<std::uint32_t>(r.left) / 4 * format_.bytesPerPixel
                                     : static_cast<std::uint32_t>(r.left) * format_.bytesPerPixel;
    const std::uint8_t* src = shadow.data() + static_cast<std::size_t>(firstRow) * Pitch() + xBytes;
    if (texture->Desc().format == rhi::Format::RGBA16_Float &&
        format_.rhiFormat != rhi::Format::RGBA16_Float && format_.bytesPerPixel == 4) {
        // HDR / 10-bit back buffer stored as half floats (see SetStorageFormat).
        std::vector<std::uint8_t> bgra(static_cast<std::size_t>(w) * 4 * rows);
        ConvertToRhi(format_, src, Pitch(), bgra.data(), w * 4, w, rows);
        const std::uint32_t dstPitch = w * 8;
        std::vector<std::uint8_t> half(static_cast<std::size_t>(dstPitch) * rows);
        Unorm8ToHalf(bgra.data(), w * 4, half.data(), dstPitch, w, rows,
                     format_.rhiFormat == rhi::Format::BGRA8_UNorm);
        device()->Context().UpdateTextureSlice(texture, face_, level_, &r, half.data(), dstPitch, 0);
        return;
    }
    if (texture->Desc().format == rhi::Format::RGBA8_UNorm &&
        format_.rhiFormat == rhi::Format::BGRA8_UNorm) {
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * 4 * rows);
        ConvertToRhi(format_, src, Pitch(), rgba.data(), w * 4, w, rows);
        SwapRedBlue(rgba.data(), w * 4, w, rows);
        device()->Context().UpdateTextureSlice(texture, face_, level_, &r, rgba.data(), w * 4, 0);
        return;
    }
    if (!format_.convert) {
        device()->Context().UpdateTextureSlice(texture, face_, level_, &r, src, Pitch(), 0);
        device()->Stats().textureBytes += static_cast<std::uint64_t>(Pitch()) * rows;
    } else {
        const std::uint32_t dstPitch = rhi::RowPitch(texture->Desc().format, w);
        std::vector<std::uint8_t> converted(static_cast<std::size_t>(dstPitch) * rows);
        ConvertToRhi(format_, src, Pitch(), converted.data(), dstPitch, w, rows);
        device()->Context().UpdateTextureSlice(texture, face_, level_, &r, converted.data(), dstPitch, 0);
        device()->Stats().textureBytes += converted.size();
    }
}

HRESULT Surface9::LockRect(D3DLOCKED_RECT* locked, const RECT* rect, DWORD flags) {
    if (locked == nullptr || locked_)
        return D3DERR_INVALIDCALL;
    if (format_.depth)
        return D3DERR_INVALIDCALL; // D24 surfaces are not lockable in D3D9 either
    if (gpuNewer_ || ((kind_ == Kind::RenderTarget || kind_ == Kind::BackBuffer) &&
                      (flags & D3DLOCK_DISCARD) == 0))
        ReadBack();
    auto& shadow = Shadow();
    std::size_t offset = 0;
    if (rect != nullptr) {
        const std::uint32_t row = format_.compressed ? static_cast<std::uint32_t>(rect->top) / 4
                                                     : static_cast<std::uint32_t>(rect->top);
        const std::uint32_t col = format_.compressed
                                      ? static_cast<std::uint32_t>(rect->left) / 4 * format_.bytesPerPixel
                                      : static_cast<std::uint32_t>(rect->left) * format_.bytesPerPixel;
        offset = static_cast<std::size_t>(row) * Pitch() + col;
        lockRect_ = *rect;
        lockWhole_ = false;
    } else {
        lockWhole_ = true;
    }
    locked->pBits = shadow.data() + offset;
    locked->Pitch = static_cast<INT>(Pitch());
    locked_ = true;
    readOnlyLock_ = (flags & D3DLOCK_READONLY) != 0;
    return D3D_OK;
}

HRESULT Surface9::UnlockRect() {
    if (!locked_)
        return D3DERR_INVALIDCALL;
    locked_ = false;
    if (!readOnlyLock_ && pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH)
        Upload(lockWhole_ ? nullptr : &lockRect_);
    return D3D_OK;
}

HRESULT Surface9::GetDC(HDC* out) {
    if (out == nullptr || dc_ != nullptr || format_.bytesPerPixel != 4 || format_.compressed ||
        format_.rhiFormat != rhi::Format::BGRA8_UNorm)
        return D3DERR_INVALIDCALL;
    if (gpuNewer_ || kind_ == Kind::RenderTarget || kind_ == Kind::BackBuffer)
        ReadBack();
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = static_cast<LONG>(width_);
    info.bmiHeader.biHeight = -static_cast<LONG>(height_); // top-down
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    dib_ = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
    dc_ = CreateCompatibleDC(nullptr);
    if (dib_ == nullptr || dc_ == nullptr) {
        if (dc_ != nullptr)
            DeleteDC(dc_);
        if (dib_ != nullptr)
            DeleteObject(dib_);
        dc_ = nullptr;
        dib_ = nullptr;
        return D3DERR_INVALIDCALL;
    }
    oldBitmap_ = SelectObject(dc_, dib_);
    auto& shadow = Shadow();
    for (UINT y = 0; y < height_; ++y)
        std::memcpy(static_cast<std::uint8_t*>(dibBits_) + static_cast<std::size_t>(y) * width_ * 4,
                    shadow.data() + static_cast<std::size_t>(y) * Pitch(), width_ * 4);
    *out = dc_;
    return D3D_OK;
}

HRESULT Surface9::ReleaseDC(HDC dc) {
    if (dc != dc_ || dc_ == nullptr)
        return D3DERR_INVALIDCALL;
    GdiFlush();
    auto& shadow = Shadow();
    for (UINT y = 0; y < height_; ++y)
        std::memcpy(shadow.data() + static_cast<std::size_t>(y) * Pitch(),
                    static_cast<const std::uint8_t*>(dibBits_) + static_cast<std::size_t>(y) * width_ * 4,
                    width_ * 4);
    SelectObject(dc_, oldBitmap_);
    DeleteDC(dc_);
    DeleteObject(dib_);
    dc_ = nullptr;
    dib_ = nullptr;
    dibBits_ = nullptr;
    if (pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH)
        Upload(nullptr);
    return D3D_OK;
}

// ---- Texture9 ----------------------------------------------------------------------

Texture9::Texture9(Device9* device, UINT width, UINT height, UINT levels, DWORD usage,
                   const FormatInfo& format, D3DPOOL pool)
    : ResourceBase(device), width_(width), height_(height), levels_(levels), usage_(usage),
      format_(format), pool_(pool) {}

Texture9::~Texture9() = default;

bool Texture9::Initialize() {
    UINT maxLevels = 1;
    for (UINT w = width_, h = height_; w > 1 || h > 1; w = (std::max)(1u, w / 2), h = (std::max)(1u, h / 2))
        ++maxLevels;
    // A render target asked for "all levels" without AUTOGENMIPMAP would only
    // ever fill level 0; keep one level so mip filtering cannot sample garbage.
    if (levels_ == 0 && (usage_ & D3DUSAGE_RENDERTARGET) && !(usage_ & D3DUSAGE_AUTOGENMIPMAP))
        levels_ = 1;
    if (levels_ == 0 || levels_ > maxLevels)
        levels_ = maxLevels;
    if (usage_ & D3DUSAGE_DEPTHSTENCIL)
        levels_ = 1;
    // D3DUSAGE_AUTOGENMIPMAP (MME RENDERCOLORTARGET with MipLevels = 0): the
    // application sees one level; the GPU texture holds the whole chain and
    // is rebuilt from level 0 when it is next sampled after a change.
    UINT gpuLevels = levels_;
    const bool autoGen = (usage_ & D3DUSAGE_AUTOGENMIPMAP) != 0 && !format_.compressed &&
                         !format_.depth && maxLevels > 1 && pool_ != D3DPOOL_SYSTEMMEM &&
                         pool_ != D3DPOOL_SCRATCH;
    if (usage_ & D3DUSAGE_AUTOGENMIPMAP) {
        levels_ = 1;
        gpuLevels = autoGen ? maxLevels : 1;
    }
    autoGenMips_ = autoGen;
    if (pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH) {
        rhi::TextureDesc desc;
        desc.width = width_;
        desc.height = height_;
        desc.mipLevels = gpuLevels;
        desc.format = format_.rhiFormat;
        if (usage_ & D3DUSAGE_DEPTHSTENCIL)
            // Depth textures are sampleable (INTZ / DF24 / DF16 and shadow maps):
            // the backends store them typeless with a depth and a colour view.
            desc.bindFlags = rhi::BindDepthStencil | rhi::BindShaderResource;
        else if ((usage_ & D3DUSAGE_RENDERTARGET) || autoGen)
            // Compute outputs are upgraded on demand (EnableUnorderedAccess).
            desc.bindFlags = rhi::BindRenderTarget | rhi::BindShaderResource;
        else
            desc.bindFlags = rhi::BindShaderResource;
        texture_ = device()->Rhi().CreateTexture(desc, nullptr, 0);
        if (texture_ == nullptr)
            return false;
    }
    for (UINT i = 0; i < levels_; ++i)
        surfaces_.push_back(std::make_unique<Surface9>(this, device(), i));
    return true;
}

bool Texture9::EnableUnorderedAccess() {
    if (texture_ == nullptr)
        return false;
    const rhi::TextureDesc current = texture_->Desc();
    if (current.bindFlags & rhi::BindUnorderedAccess)
        return true;
    if ((usage_ & D3DUSAGE_RENDERTARGET) == 0 || current.sampleCount > 1)
        return false;
    rhi::TextureDesc desc = current;
    desc.bindFlags |= rhi::BindUnorderedAccess;
    auto replacement = device()->Rhi().CreateTexture(desc, nullptr, 0);
    if ((replacement == nullptr || (replacement->Desc().bindFlags & rhi::BindUnorderedAccess) == 0) &&
        desc.format == rhi::Format::BGRA8_UNorm) {
        // Typed UAV stores of B8G8R8A8 are optional: keep the texels in RGBA
        // order instead (Lock / read-back swizzle, sampling is unaffected).
        desc.format = rhi::Format::RGBA8_UNorm;
        replacement = device()->Rhi().CreateTexture(desc, nullptr, 0);
    }
    if (replacement == nullptr || (replacement->Desc().bindFlags & rhi::BindUnorderedAccess) == 0)
        return false;
    if (replacement->Desc().format == current.format)
        device()->Context().CopyTexture(replacement.get(), texture_.get()); // keep what was drawn
    texture_ = std::move(replacement);
    device()->InvalidateBindings();
    return true;
}

HRESULT Texture9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == kIidEmulatedTexture) {
        *object = static_cast<TextureContainer9*>(this); // private interop id: no AddRef
        return S_OK;
    }
    if (IidIn<IUnknown, IDirect3DResource9, IDirect3DBaseTexture9, IDirect3DTexture9>(riid)) {
        *object = static_cast<IDirect3DTexture9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}
ULONG Texture9::AddRef() {
    return AddRefImpl();
}
ULONG Texture9::Release() {
    return ReleaseImpl();
}
HRESULT Texture9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}
HRESULT Texture9::SetPrivateData(REFGUID guid, const void* data, DWORD size, DWORD flags) {
    return SetPrivateDataImpl(guid, data, size, flags);
}
HRESULT Texture9::GetPrivateData(REFGUID guid, void* data, DWORD* size) {
    return GetPrivateDataImpl(guid, data, size);
}
HRESULT Texture9::FreePrivateData(REFGUID guid) {
    return FreePrivateDataImpl(guid);
}
DWORD Texture9::SetPriority(DWORD p) {
    const DWORD old = priority;
    priority = p;
    return old;
}
DWORD Texture9::GetPriority() {
    return priority;
}
DWORD Texture9::SetLOD(DWORD lod) {
    const DWORD old = lod_;
    lod_ = lod;
    return old;
}
DWORD Texture9::GetLOD() {
    return lod_;
}
HRESULT Texture9::SetAutoGenFilterType(D3DTEXTUREFILTERTYPE type) {
    autoGenFilter_ = type;
    return D3D_OK;
}
D3DTEXTUREFILTERTYPE Texture9::GetAutoGenFilterType() {
    return autoGenFilter_;
}

HRESULT Texture9::GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) {
    if (level >= levels_ || desc == nullptr)
        return D3DERR_INVALIDCALL;
    surfaces_[level]->GetDesc(desc);
    desc->Usage = usage_;
    return D3D_OK;
}

HRESULT Texture9::GetSurfaceLevel(UINT level, IDirect3DSurface9** surface) {
    if (level >= levels_ || surface == nullptr)
        return D3DERR_INVALIDCALL;
    *surface = surfaces_[level].get();
    AddRef();
    return D3D_OK;
}

HRESULT Texture9::LockRect(UINT level, D3DLOCKED_RECT* locked, const RECT* rect, DWORD flags) {
    if (level >= levels_)
        return D3DERR_INVALIDCALL;
    return surfaces_[level]->LockRect(locked, rect, flags);
}

HRESULT Texture9::UnlockRect(UINT level) {
    if (level >= levels_)
        return D3DERR_INVALIDCALL;
    return surfaces_[level]->UnlockRect();
}

HRESULT Texture9::AddDirtyRect(const RECT*) {
    return D3D_OK;
}

void Texture9::GenerateMipSubLevels() {
    device()->GenerateMips(this);
}

// ---- CubeTexture9 --------------------------------------------------------------------

CubeTexture9::CubeTexture9(Device9* device, UINT edge, UINT levels, DWORD usage,
                           const FormatInfo& format, D3DPOOL pool)
    : ResourceBase(device), edge_(edge), levels_(levels), usage_(usage), format_(format),
      pool_(pool) {}

bool CubeTexture9::Initialize() {
    UINT maxLevels = 1;
    for (UINT e = edge_; e > 1; e /= 2)
        ++maxLevels;
    if (levels_ == 0 || levels_ > maxLevels)
        levels_ = maxLevels;
    UINT gpuLevels = levels_;
    const bool autoGen = (usage_ & D3DUSAGE_AUTOGENMIPMAP) != 0 && !format_.compressed &&
                         maxLevels > 1 && pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH;
    if (usage_ & D3DUSAGE_AUTOGENMIPMAP) {
        levels_ = 1;
        gpuLevels = autoGen ? maxLevels : 1;
    }
    autoGenMips_ = autoGen;
    if (pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH) {
        rhi::TextureDesc desc;
        desc.kind = rhi::TextureKind::Cube;
        desc.width = desc.height = edge_;
        desc.mipLevels = gpuLevels;
        desc.format = format_.rhiFormat;
        desc.bindFlags = ((usage_ & D3DUSAGE_RENDERTARGET) || autoGen)
                             ? rhi::BindRenderTarget | rhi::BindShaderResource
                             : rhi::BindShaderResource;
        texture_ = device()->Rhi().CreateTexture(desc, nullptr, 0);
        if (texture_ == nullptr)
            return false;
    }
    for (UINT face = 0; face < 6; ++face)
        for (UINT level = 0; level < levels_; ++level)
            surfaces_.push_back(std::make_unique<Surface9>(this, device(), level, face));
    return true;
}

HRESULT CubeTexture9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == kIidEmulatedTexture) {
        *object = static_cast<TextureContainer9*>(this);
        return S_OK;
    }
    if (IidIn<IUnknown, IDirect3DResource9, IDirect3DBaseTexture9, IDirect3DCubeTexture9>(riid)) {
        *object = static_cast<IDirect3DCubeTexture9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT CubeTexture9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

void CubeTexture9::GenerateMipSubLevels() {
    device()->GenerateMips(this);
}

HRESULT CubeTexture9::GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) {
    Surface9* surface = Face(0, level);
    if (surface == nullptr || desc == nullptr)
        return D3DERR_INVALIDCALL;
    surface->GetDesc(desc);
    desc->Usage = usage_;
    return D3D_OK;
}

HRESULT CubeTexture9::GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level,
                                        IDirect3DSurface9** surface) {
    Surface9* s = Face(static_cast<UINT>(face), level);
    if (s == nullptr || surface == nullptr)
        return D3DERR_INVALIDCALL;
    *surface = s;
    AddRef();
    return D3D_OK;
}

HRESULT CubeTexture9::LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* locked,
                               const RECT* rect, DWORD flags) {
    Surface9* s = Face(static_cast<UINT>(face), level);
    return s != nullptr ? s->LockRect(locked, rect, flags) : D3DERR_INVALIDCALL;
}

HRESULT CubeTexture9::UnlockRect(D3DCUBEMAP_FACES face, UINT level) {
    Surface9* s = Face(static_cast<UINT>(face), level);
    return s != nullptr ? s->UnlockRect() : D3DERR_INVALIDCALL;
}

// ---- VolumeTexture9 / Volume9 -----------------------------------------------------------

Volume9::Volume9(VolumeTexture9* container, UINT level, UINT width, UINT height, UINT depth)
    : container_(container), level_(level), width_(width), height_(height), depth_(depth) {
    const FormatInfo& f = container->Format();
    rowPitch_ = D3D9Pitch(f, width);
    slicePitch_ = rowPitch_ * D3D9Rows(f, height);
    shadow_.assign(static_cast<std::size_t>(slicePitch_) * depth, 0);
}

HRESULT Volume9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (IidIn<IUnknown, IDirect3DVolume9>(riid)) {
        *object = static_cast<IDirect3DVolume9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

ULONG Volume9::AddRef() {
    return container_->AddRef();
}

ULONG Volume9::Release() {
    return container_->Release();
}

HRESULT Volume9::GetDevice(IDirect3DDevice9** device) {
    return container_->GetDevice(device);
}

HRESULT Volume9::GetContainer(REFIID riid, void** container) {
    return container_->QueryInterface(riid, container);
}

HRESULT Volume9::GetDesc(D3DVOLUME_DESC* desc) {
    if (desc == nullptr)
        return D3DERR_INVALIDCALL;
    desc->Format = container_->Format().format;
    desc->Type = D3DRTYPE_VOLUME;
    desc->Usage = container_->Usage();
    desc->Pool = container_->Pool();
    desc->Width = width_;
    desc->Height = height_;
    desc->Depth = depth_;
    return D3D_OK;
}

HRESULT Volume9::LockBox(D3DLOCKED_BOX* locked, const D3DBOX* box, DWORD flags) {
    if (locked == nullptr || locked_)
        return D3DERR_INVALIDCALL;
    const FormatInfo& f = container_->Format();
    std::size_t offset = 0;
    if (box != nullptr) {
        const std::size_t row = f.compressed ? box->Top / 4 : box->Top;
        const std::size_t col = f.compressed ? box->Left / 4 * f.bytesPerPixel
                                             : static_cast<std::size_t>(box->Left) * f.bytesPerPixel;
        offset = static_cast<std::size_t>(box->Front) * slicePitch_ + row * rowPitch_ + col;
    }
    locked->pBits = shadow_.data() + offset;
    locked->RowPitch = static_cast<INT>(rowPitch_);
    locked->SlicePitch = static_cast<INT>(slicePitch_);
    locked_ = true;
    readOnly_ = (flags & D3DLOCK_READONLY) != 0;
    return D3D_OK;
}

HRESULT Volume9::UnlockBox() {
    if (!locked_)
        return D3DERR_INVALIDCALL;
    locked_ = false;
    if (!readOnly_)
        Upload();
    return D3D_OK;
}

void Volume9::Upload() {
    rhi::Texture* texture = container_->RhiTexture();
    if (texture == nullptr)
        return;
    const FormatInfo& f = container_->Format();
    Device9* device = container_->device();
    if (!f.convert) {
        device->Context().UpdateTextureSlice(texture, 0, level_, nullptr, shadow_.data(), rowPitch_,
                                             slicePitch_);
        device->Stats().textureBytes += shadow_.size();
        return;
    }
    const std::uint32_t rows = D3D9Rows(f, height_);
    const std::uint32_t dstPitch = rhi::RowPitch(texture->Desc().format, width_);
    std::vector<std::uint8_t> converted(static_cast<std::size_t>(dstPitch) * rows * depth_);
    for (UINT z = 0; z < depth_; ++z)
        ConvertToRhi(f, shadow_.data() + static_cast<std::size_t>(z) * slicePitch_, rowPitch_,
                     converted.data() + static_cast<std::size_t>(z) * dstPitch * rows, dstPitch,
                     width_, rows);
    device->Context().UpdateTextureSlice(texture, 0, level_, nullptr, converted.data(), dstPitch,
                                         dstPitch * rows);
    device->Stats().textureBytes += converted.size();
}

VolumeTexture9::VolumeTexture9(Device9* device, UINT width, UINT height, UINT depth, UINT levels,
                               DWORD usage, const FormatInfo& format, D3DPOOL pool)
    : ResourceBase(device), width_(width), height_(height), depth_(depth), levels_(levels),
      usage_(usage), format_(format), pool_(pool) {}

bool VolumeTexture9::Initialize() {
    UINT maxLevels = 1;
    for (UINT w = width_, h = height_, d = depth_; w > 1 || h > 1 || d > 1;
         w = (std::max)(1u, w / 2), h = (std::max)(1u, h / 2), d = (std::max)(1u, d / 2))
        ++maxLevels;
    if (levels_ == 0 || levels_ > maxLevels)
        levels_ = maxLevels;
    if (usage_ & D3DUSAGE_AUTOGENMIPMAP)
        levels_ = 1; // no GPU mip generation for volumes
    if (pool_ != D3DPOOL_SYSTEMMEM && pool_ != D3DPOOL_SCRATCH) {
        rhi::TextureDesc desc;
        desc.kind = rhi::TextureKind::Volume;
        desc.width = width_;
        desc.height = height_;
        desc.depth = depth_;
        desc.mipLevels = levels_;
        desc.format = format_.rhiFormat;
        desc.bindFlags = rhi::BindShaderResource;
        texture_ = device()->Rhi().CreateTexture(desc, nullptr, 0);
        if (texture_ == nullptr)
            return false;
    }
    for (UINT level = 0; level < levels_; ++level)
        volumes_.push_back(std::make_unique<Volume9>(this, level, (std::max)(1u, width_ >> level),
                                                     (std::max)(1u, height_ >> level),
                                                     (std::max)(1u, depth_ >> level)));
    return true;
}

HRESULT VolumeTexture9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == kIidEmulatedTexture) {
        *object = static_cast<TextureContainer9*>(this);
        return S_OK;
    }
    if (IidIn<IUnknown, IDirect3DResource9, IDirect3DBaseTexture9, IDirect3DVolumeTexture9>(riid)) {
        *object = static_cast<IDirect3DVolumeTexture9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT VolumeTexture9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

HRESULT VolumeTexture9::GetLevelDesc(UINT level, D3DVOLUME_DESC* desc) {
    Volume9* v = Level(level);
    return v != nullptr ? v->GetDesc(desc) : D3DERR_INVALIDCALL;
}

HRESULT VolumeTexture9::GetVolumeLevel(UINT level, IDirect3DVolume9** volume) {
    Volume9* v = Level(level);
    if (v == nullptr || volume == nullptr)
        return D3DERR_INVALIDCALL;
    *volume = v;
    AddRef();
    return D3D_OK;
}

HRESULT VolumeTexture9::LockBox(UINT level, D3DLOCKED_BOX* locked, const D3DBOX* box, DWORD flags) {
    Volume9* v = Level(level);
    return v != nullptr ? v->LockBox(locked, box, flags) : D3DERR_INVALIDCALL;
}

HRESULT VolumeTexture9::UnlockBox(UINT level) {
    Volume9* v = Level(level);
    return v != nullptr ? v->UnlockBox() : D3DERR_INVALIDCALL;
}

// ---- Buffer9 ------------------------------------------------------------------------

template <typename I, typename D>
Buffer9<I, D>::Buffer9(Device9* device, UINT length, DWORD usage, D3DPOOL pool, bool index)
    : ResourceBase(device), length_(length), usage_(usage), pool_(pool), index_(index) {}

template <typename I, typename D> bool Buffer9<I, D>::Initialize() {
    data_.assign(length_, 0);
    revision = device()->NextId();
    if (pool_ == D3DPOOL_SYSTEMMEM || pool_ == D3DPOOL_SCRATCH)
        return true;
    rhi::BufferDesc desc;
    desc.size = length_;
    desc.bindFlags = index_ ? rhi::BindIndex : rhi::BindVertex;
    desc.usage = (usage_ & D3DUSAGE_DYNAMIC) ? rhi::Usage::Dynamic : rhi::Usage::Default;
    buffer_ = device()->Rhi().CreateBuffer(desc, nullptr);
    return buffer_ != nullptr;
}

template <typename I, typename D> HRESULT Buffer9<I, D>::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirect3DResource9) || riid == __uuidof(I)) {
        *object = static_cast<I*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

template <typename I, typename D> HRESULT Buffer9<I, D>::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

template <typename I, typename D>
HRESULT Buffer9<I, D>::Lock(UINT offset, UINT size, void** data, DWORD flags) {
    if (data == nullptr || offset > length_)
        return D3DERR_INVALIDCALL;
    if (Skinned()) {
        skin->FillCopies((flags & D3DLOCK_READONLY) != 0);
        if ((flags & D3DLOCK_READONLY) == 0) {
            skinLeft = true;
            dirty_ = true; // buffer_ is older than the copy
            dirtyBegin_ = 0;
            dirtyEnd_ = length_;
        }
    }
    *data = data_.data() + offset;
    if ((flags & D3DLOCK_READONLY) == 0) {
        // D3D9: size 0 locks to the end of the buffer.
        const UINT end = (size == 0 || size > length_ - offset) ? length_ : offset + size;
        if (!dirty_) {
            dirtyBegin_ = offset;
            dirtyEnd_ = end;
        } else {
            dirtyBegin_ = (std::min)(dirtyBegin_, offset);
            dirtyEnd_ = (std::max)(dirtyEnd_, end);
        }
        dirty_ = true;
        revision = device()->NextId();
    }
    return D3D_OK;
}

template <typename I, typename D> HRESULT Buffer9<I, D>::Unlock() {
    return D3D_OK;
}

template <typename I, typename D> HRESULT Buffer9<I, D>::GetDesc(D* desc) {
    if (desc == nullptr)
        return D3DERR_INVALIDCALL;
    std::memset(desc, 0, sizeof(*desc));
    desc->Type = index_ ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER;
    desc->Usage = usage_;
    desc->Pool = pool_;
    desc->Size = length_;
    if constexpr (std::is_same_v<D, D3DVERTEXBUFFER_DESC>) {
        desc->Format = D3DFMT_VERTEXDATA;
        desc->FVF = fvf;
    } else {
        desc->Format = indexFormat;
    }
    return D3D_OK;
}

template <typename I, typename D> void Buffer9<I, D>::Flush(rhi::Context& context) {
    if (!dirty_ || buffer_ == nullptr || Skinned())
        return;
    UINT begin = dirtyBegin_, end = (std::min)(dirtyEnd_, length_);
    if (begin >= end || (usage_ & D3DUSAGE_DYNAMIC) != 0 || (begin == 0 && end == length_)) {
        begin = 0; // dynamic buffers are renamed: always the whole buffer
        end = length_;
        context.UpdateBuffer(buffer_.get(), data_.data(), data_.size());
    } else {
        context.UpdateBufferRange(buffer_.get(), begin, data_.data() + begin, end - begin);
    }
    device()->Stats().bufferBytes += end - begin;
    dirty_ = false;
    dirtyBegin_ = 0;
    dirtyEnd_ = 0;
}

template class Buffer9<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>;
template class Buffer9<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>;

// ---- VertexDeclaration9 ------------------------------------------------------------

VertexDeclaration9::VertexDeclaration9(Device9* device, const D3DVERTEXELEMENT9* elements)
    : ResourceBase(device) {
    static const char* const kNames[] = {"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL",
                                         "PSIZE", "TEXCOORD", "TANGENT", "BINORMAL",
                                         "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH",
                                         "SAMPLE"};
    for (const D3DVERTEXELEMENT9* e = elements; e != nullptr && e->Stream != 0xFF; ++e)
        elements_.push_back(*e);
    semantics_.reserve(elements_.size());
    for (const auto& e : elements_) {
        rhi::Format format;
        InputKind kind;
        std::uint8_t components = 0;
        if (e.Stream >= kMaxStreams || !DeclTypeToRhi(e.Type, &format, &kind, &components)) {
            kinds_.push_back(InputKind::Float);
            components_.push_back(0);
            continue;
        }
        semantics_.push_back(e.Usage < 14 ? kNames[e.Usage] : "TEXCOORD");
        rhi::VertexElement r;
        r.semantic = semantics_.back().c_str();
        r.semanticIndex = e.UsageIndex;
        r.format = format;
        r.offset = e.Offset;
        r.stream = e.Stream;
        rhiElements_.push_back(r);
        kinds_.push_back(kind);
        components_.push_back(components);
    }
    id = device->NextId();
}

HRESULT VertexDeclaration9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (IidIn<IUnknown, IDirect3DVertexDeclaration9>(riid)) {
        *object = static_cast<IDirect3DVertexDeclaration9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT VertexDeclaration9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

HRESULT VertexDeclaration9::GetDeclaration(D3DVERTEXELEMENT9* elements, UINT* count) {
    if (count == nullptr)
        return D3DERR_INVALIDCALL;
    const UINT total = static_cast<UINT>(elements_.size() + 1);
    if (elements != nullptr) {
        std::copy(elements_.begin(), elements_.end(), elements);
        elements[elements_.size()] = D3DDECL_END();
    }
    *count = total;
    return D3D_OK;
}

InputKind VertexDeclaration9::KindFor(BYTE usage, BYTE index) const {
    for (std::size_t i = 0; i < elements_.size(); ++i) {
        if (elements_[i].Usage == usage && elements_[i].UsageIndex == index)
            return kinds_[i];
    }
    return InputKind::Float;
}

std::uint8_t VertexDeclaration9::ComponentsFor(BYTE usage, BYTE index) const {
    for (std::size_t i = 0; i < elements_.size(); ++i) {
        if (elements_[i].Usage == usage && elements_[i].UsageIndex == index)
            return components_[i];
    }
    return 0;
}

// ---- Shader9 ------------------------------------------------------------------------

template <typename I> Shader9<I>::Shader9(Device9* device, const DWORD* function)
    : ResourceBase(device) {
    // Copy the token stream up to and including the end token.
    const DWORD* t = function;
    const int major = static_cast<int>((t[0] >> 8) & 0xFF);
    std::size_t i = 1;
    for (std::size_t guard = 0; guard < (1u << 22); ++guard) {
        const DWORD token = t[i];
        if (token == 0x0000FFFF) {
            ++i;
            break;
        }
        if ((token & 0xFFFF) == 0xFFFE) { // comment
            i += 1 + ((token >> 16) & 0x7FFF);
            continue;
        }
        if (major >= 2) {
            i += 1 + ((token >> 24) & 0xF);
        } else {
            // SM1: parameter tokens have bit 31 set; walk to the next instruction.
            ++i;
            while ((t[i] & 0x80000000u) != 0)
                ++i;
        }
    }
    function_.assign(function, function + i);
    functionHash_ = HashShaderFunction(function_.data(), function_.size());
}

std::uint64_t HashShaderFunction(const DWORD* function, std::size_t tokens) {
    std::uint64_t hash = 1469598103934665603ull;
    for (std::size_t i = 0; i < tokens; ++i) {
        hash ^= function[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

template <typename I> Shader9<I>::~Shader9() {
    for (auto& entry : compiled_)
        if (entry.second != nullptr)
            device()->ForgetShader(entry.second.get());
}

namespace {

rhi::ShaderCompileResult CompileTranslated(const std::string& source, bool vertex) {
    rhi::ShaderCompileRequest request;
    request.source = source.data();
    request.length = source.size();
    request.sourceName = vertex ? "d3d9_vs" : "d3d9_ps";
    request.entryPoint = "main";
    request.target = vertex ? "vs_5_0" : "ps_5_0";
    rhi::ShaderCompileResult result;
    if (!rhi::CompileShaderEx(request, &result))
        result.bytecode.clear();
    return result;
}

bool AsyncShaderCompileEnabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("MIKUDANCESTUDIO_ASYNC_SHADERS");
        return v == nullptr || std::strcmp(v, "0") != 0;
    }();
    return enabled;
}

} // namespace

template <typename I> bool Shader9<I>::Initialize(std::string* error) {
    if (!TranslateD3D9Shader(reinterpret_cast<const std::uint32_t*>(function_.data()),
                             function_.size(), &translated_, error))
        return false;
    if (AsyncShaderCompileEnabled()) {
        const bool vertex = translated_.kind == ShaderKind::Vertex;
        for (const auto& in : translated_.inputs) {
            if (pendingKinds_.size() <= in.reg)
                pendingKinds_.resize(in.reg + 1, InputKind::Float);
        }
        std::string source = BuildHlsl(translated_, pendingKinds_);
        pending_ = std::async(std::launch::async, [source = std::move(source), vertex] {
            return CompileTranslated(source, vertex);
        });
    }
    return true;
}

template <typename I> HRESULT Shader9<I>::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(I)) {
        *object = static_cast<I*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

template <typename I> HRESULT Shader9<I>::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

template <typename I> HRESULT Shader9<I>::GetFunction(void* data, UINT* size) {
    if (size == nullptr)
        return D3DERR_INVALIDCALL;
    const UINT bytes = static_cast<UINT>(function_.size() * sizeof(DWORD));
    if (data != nullptr) {
        if (*size < bytes)
            return D3DERR_INVALIDCALL;
        std::memcpy(data, function_.data(), bytes);
    }
    *size = bytes;
    return D3D_OK;
}

template <typename I>
rhi::Shader* Shader9<I>::Compiled(const std::vector<InputKind>& kinds, std::string* error) {
    auto found = compiled_.find(kinds);
    if (found != compiled_.end())
        return found->second.get();
    const bool vertex = translated_.kind == ShaderKind::Vertex;
    const std::string source = BuildHlsl(translated_, kinds);
    rhi::ShaderCompileResult result;
    std::unique_ptr<rhi::Shader> shader;
    const double start = NowMs();
    bool compiled;
    if (pending_.valid() && kinds == pendingKinds_) {
        result = pending_.get(); // waits only for the rest of the background compile
        compiled = !result.bytecode.empty();
    } else {
        result = CompileTranslated(source, vertex);
        compiled = !result.bytecode.empty();
    }
    device()->Stats().compiles++;
    device()->Stats().compileMs += NowMs() - start;
    if (compiled)
        shader = device()->Rhi().CreateShader(vertex ? rhi::ShaderStage::Vertex
                                                     : rhi::ShaderStage::Pixel,
                                              result.bytecode.data(), result.bytecode.size());
    if (shader == nullptr) {
        if (error != nullptr)
            *error = result.messages;
        rhi::DebugLog(std::string("d3d9rhi: translated ") + (vertex ? "vertex" : "pixel") +
                      " shader failed to compile:\n" + result.messages + "\n--- source ---\n" +
                      source);
    }
    auto* raw = shader.get();
    compiled_.emplace(kinds, std::move(shader)); // cache failures too
    return raw;
}

template class Shader9<IDirect3DVertexShader9>;
template class Shader9<IDirect3DPixelShader9>;

// ---- Query9 -------------------------------------------------------------------------

HRESULT Query9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (IidIn<IUnknown, IDirect3DQuery9>(riid)) {
        *object = static_cast<IDirect3DQuery9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT Query9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

DWORD Query9::GetDataSize() {
    switch (type_) {
    case D3DQUERYTYPE_EVENT:
        return sizeof(BOOL);
    case D3DQUERYTYPE_OCCLUSION:
        return sizeof(DWORD);
    case D3DQUERYTYPE_TIMESTAMP:
        return sizeof(UINT64);
    case D3DQUERYTYPE_TIMESTAMPDISJOINT:
        return sizeof(BOOL);
    case D3DQUERYTYPE_TIMESTAMPFREQ:
        return sizeof(UINT64);
    default:
        return 0;
    }
}

HRESULT Query9::Issue(DWORD) {
    return D3D_OK;
}

HRESULT Query9::GetData(void* data, DWORD size, DWORD flags) {
    if (flags & D3DGETDATA_FLUSH)
        device()->Rhi().Flush();
    if (data == nullptr || size == 0)
        return S_OK;
    std::memset(data, 0, size);
    switch (type_) {
    case D3DQUERYTYPE_EVENT:
        device()->Rhi().WaitIdle();
        if (size >= sizeof(BOOL))
            *static_cast<BOOL*>(data) = TRUE;
        break;
    case D3DQUERYTYPE_OCCLUSION:
        if (size >= sizeof(DWORD))
            *static_cast<DWORD*>(data) = 1u << 20; // "visible"
        break;
    case D3DQUERYTYPE_TIMESTAMPFREQ:
        if (size >= sizeof(UINT64))
            *static_cast<UINT64*>(data) = 1000000;
        break;
    default:
        break;
    }
    return S_OK;
}

// ---- StateBlock9 ----------------------------------------------------------------------

const StateMask::Lists& StateMask::Entries() const {
    if (listed_)
        return lists_;
    const auto list = [](const std::vector<bool>& flags, std::vector<std::uint16_t>* out) {
        out->clear();
        for (std::size_t i = 0; i < flags.size(); ++i)
            if (flags[i])
                out->push_back(static_cast<std::uint16_t>(i));
    };
    const auto runs = [](const std::vector<bool>& flags,
                         std::vector<std::pair<std::uint16_t, std::uint16_t>>* out) {
        out->clear();
        for (std::size_t i = 0; i < flags.size(); ++i) {
            if (!flags[i])
                continue;
            if (!out->empty() && out->back().first + out->back().second == static_cast<int>(i))
                ++out->back().second;
            else
                out->emplace_back(static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(1));
        }
    };
    list(renderStates, &lists_.renderStates);
    list(samplerStates, &lists_.samplerStates);
    list(textureStageStates, &lists_.textureStageStates);
    list(transforms, &lists_.transforms);
    list(textures, &lists_.textures);
    list(vsConstI, &lists_.vsConstI);
    list(psConstI, &lists_.psConstI);
    list(vsConstB, &lists_.vsConstB);
    list(psConstB, &lists_.psConstB);
    list(streams, &lists_.streams);
    runs(vsConstF, &lists_.vsConstF);
    runs(psConstF, &lists_.psConstF);
    listed_ = true;
    return lists_;
}

void StateMask::SetAll() {
    Touch();
    std::fill(renderStates.begin(), renderStates.end(), true);
    std::fill(samplerStates.begin(), samplerStates.end(), true);
    std::fill(textureStageStates.begin(), textureStageStates.end(), true);
    std::fill(transforms.begin(), transforms.end(), true);
    std::fill(textures.begin(), textures.end(), true);
    vertexShader = pixelShader = declaration = fvf = true;
    std::fill(vsConstF.begin(), vsConstF.end(), true);
    std::fill(psConstF.begin(), psConstF.end(), true);
    std::fill(vsConstI.begin(), vsConstI.end(), true);
    std::fill(psConstI.begin(), psConstI.end(), true);
    std::fill(vsConstB.begin(), vsConstB.end(), true);
    std::fill(psConstB.begin(), psConstB.end(), true);
    std::fill(streams.begin(), streams.end(), true);
    indices = viewport = scissor = material = true;
}

HRESULT StateBlock9::QueryInterface(REFIID riid, void** object) {
    if (object == nullptr)
        return E_POINTER;
    if (IidIn<IUnknown, IDirect3DStateBlock9>(riid)) {
        *object = static_cast<IDirect3DStateBlock9*>(this);
        AddRef();
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

HRESULT StateBlock9::GetDevice(IDirect3DDevice9** out) {
    MDS_GET_DEVICE;
}

HRESULT StateBlock9::Capture() {
    device()->Capture(&state, &mask);
    return D3D_OK;
}

HRESULT StateBlock9::Apply() {
    device()->Apply(state, mask);
    return D3D_OK;
}

} // namespace mikudancestudio::d3d9rhi

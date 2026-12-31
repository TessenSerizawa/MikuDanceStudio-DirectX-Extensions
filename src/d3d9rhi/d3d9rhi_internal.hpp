// Internal declarations of the D3D9-on-RHI emulation (see d3d9rhi.hpp).
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <atomic>
#include <cstdint>
#include <future>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "ffp.hpp"
#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/rhi/rhi.hpp"
#include "pretess.hpp"
#include "skinning.hpp"
#include "tangent_space.hpp"
#include "sm3_translator.hpp"

namespace mikudancestudio::d3d9rhi {

class Device9;

// ---- formats ---------------------------------------------------------------
struct FormatInfo {
    D3DFORMAT format = D3DFMT_UNKNOWN;
    rhi::Format rhiFormat = rhi::Format::Unknown;
    std::uint32_t bytesPerPixel = 0; // D3D9 memory layout (bytes per 4x4 block for DXT)
    bool compressed = false;
    bool depth = false;
    bool convert = false; // CPU conversion to rhiFormat needed on upload/readback
};

bool LookupFormat(D3DFORMAT format, FormatInfo* info);
// D3D9 pitch/rows of a level
std::uint32_t D3D9Pitch(const FormatInfo& info, std::uint32_t width);
std::uint32_t D3D9Rows(const FormatInfo& info, std::uint32_t height);
// Converts `rows` rows of D3D9 data into the rhi format (only for convert formats).
void ConvertToRhi(const FormatInfo& info, const std::uint8_t* src, std::uint32_t srcPitch,
                  std::uint8_t* dst, std::uint32_t dstPitch, std::uint32_t width,
                  std::uint32_t rows);
void ConvertFromRhi(const FormatInfo& info, const std::uint8_t* src, std::uint32_t srcPitch,
                    std::uint8_t* dst, std::uint32_t dstPitch, std::uint32_t width,
                    std::uint32_t rows);
bool DeclTypeToRhi(BYTE type, rhi::Format* format, InputKind* kind, std::uint8_t* components);
std::vector<D3DVERTEXELEMENT9> FvfToDeclaration(DWORD fvf);
UINT FvfStride(DWORD fvf);

// Private interface ids answered by the emulation objects, so interop code
// can recognise them (GetRhiDevice / GetRhiTexture).
// {6C4A35C2-8F0B-4C55-9A57-3E1F0D9B7A11}
static const GUID kIidEmulatedDevice = {0x6c4a35c2, 0x8f0b, 0x4c55,
                                        {0x9a, 0x57, 0x3e, 0x1f, 0x0d, 0x9b, 0x7a, 0x11}};
// {6C4A35C2-8F0B-4C55-9A57-3E1F0D9B7A12}
static const GUID kIidEmulatedTexture = {0x6c4a35c2, 0x8f0b, 0x4c55,
                                         {0x9a, 0x57, 0x3e, 0x1f, 0x0d, 0x9b, 0x7a, 0x12}};
// {6C4A35C2-8F0B-4C55-9A57-3E1F0D9B7A13}
static const GUID kIidEmulatedSurface = {0x6c4a35c2, 0x8f0b, 0x4c55,
                                         {0x9a, 0x57, 0x3e, 0x1f, 0x0d, 0x9b, 0x7a, 0x13}};

// ---- small COM helpers -----------------------------------------------------
template <typename T> class Ref {
public:
    Ref() = default;
    Ref(T* p) : p_(p) {
        if (p_)
            p_->AddRef();
    }
    Ref(const Ref& o) : Ref(o.p_) {}
    Ref& operator=(const Ref& o) {
        Reset(o.p_);
        return *this;
    }
    ~Ref() { Reset(nullptr); }
    void Reset(T* p) {
        if (p)
            p->AddRef();
        if (p_)
            p_->Release();
        p_ = p;
    }
    // Takes ownership of an existing reference (no AddRef).
    void Attach(T* p) {
        Reset(nullptr);
        p_ = p;
    }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }

private:
    T* p_ = nullptr;
};

// Base for every resource-like object: reference count, device reference,
// private data.
class ResourceBase {
public:
    explicit ResourceBase(Device9* device);
    virtual ~ResourceBase();
    ULONG AddRefImpl();
    ULONG ReleaseImpl();
    Device9* device() const { return device_; }
    HRESULT SetPrivateDataImpl(REFGUID guid, const void* data, DWORD size, DWORD flags);
    HRESULT GetPrivateDataImpl(REFGUID guid, void* data, DWORD* size);
    HRESULT FreePrivateDataImpl(REFGUID guid);
    DWORD priority = 0;

protected:
    // Called when the external reference count reaches zero.
    virtual void FinalRelease() { delete this; }

private:
    std::atomic<ULONG> refs_{1};
    Device9* device_;
    std::map<std::string, std::vector<std::uint8_t>> privateData_;
};

// ---- resources ---------------------------------------------------------------
class Texture9;

// Emulation side shared by Texture9 / CubeTexture9 / VolumeTexture9.  The
// private kIidEmulatedTexture query hands out this interface (no AddRef).
class TextureContainer9 {
public:
    virtual ~TextureContainer9() { ClearMipsDirty(); }
    virtual rhi::Texture* RhiTexture() const = 0;
    virtual IDirect3DBaseTexture9* Com() = 0; // AddRef / Release / QI of the container
    virtual const FormatInfo& Format() const = 0;
    virtual D3DPOOL Pool() const = 0;
    virtual DWORD Usage() const = 0;
    virtual UINT Width() const = 0;
    virtual UINT Height() const = 0;
    // A compute shader wrote the GPU texture: Lock reads back, mips rebuild.
    virtual void MarkGpuWritten() {}
    // Recreates the GPU texture so compute shaders can write it (only render
    // targets; a BGRA8 texture the GPU cannot write typed is stored RGBA8).
    virtual bool EnableUnorderedAccess() { return false; }

    // D3DUSAGE_AUTOGENMIPMAP: the GPU texture carries a full chain that is
    // rebuilt from level 0 before the texture is next sampled after a change.
    bool AutoGenMips() const { return autoGenMips_; }
    bool MipsDirty() const { return mipsDirty_; }
    void MarkMipsDirty() {
        if (autoGenMips_ && !mipsDirty_) {
            mipsDirty_ = true;
            ++pendingMipTextures_;
        }
    }
    void ClearMipsDirty() {
        if (mipsDirty_) {
            mipsDirty_ = false;
            --pendingMipTextures_;
        }
    }
    // Number of textures waiting for a mip rebuild: lets draws skip the scan.
    static std::uint32_t PendingMipTextures() { return pendingMipTextures_; }

protected:
    static inline std::uint32_t pendingMipTextures_ = 0;
    bool autoGenMips_ = false;
    bool mipsDirty_ = false;
};

class Surface9 final : public IDirect3DSurface9, public ResourceBase {
public:
    enum class Kind { TextureLevel, RenderTarget, DepthStencil, OffscreenPlain, BackBuffer };

    // `samples` > 1 makes a multisampled render target / depth buffer.
    Surface9(Device9* device, Kind kind, UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
             DWORD usage, bool lockable, UINT samples = 1, D3DMULTISAMPLE_TYPE type = D3DMULTISAMPLE_NONE,
             DWORD quality = 0);
    // Texture level / cube face: lifetime and references belong to the container.
    Surface9(TextureContainer9* container, Device9* device, UINT level, UINT face = 0);
    ~Surface9() override;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    // IDirect3DResource9
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                             DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data, DWORD* size) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD priority) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_SURFACE; }
    // IDirect3DSurface9
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** container) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* locked, const RECT* rect,
                                       DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC* dc) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC dc) override;

    // Emulation helpers
    rhi::Texture* RhiTexture() const; // nullptr for CPU-only surfaces
    // Store a standalone surface in another GPU format (HDR / 10-bit back
    // buffer); uploads and read-backs convert to / from the D3D9 format.
    void SetStorageFormat(rhi::Format format);
    // Single-sample view of the contents: the texture itself, or for a
    // multisampled surface a resolve target refreshed by this call.
    rhi::Texture* SampleableTexture();
    UINT Samples() const { return samples_; }
    UINT Width() const { return width_; }
    UINT Height() const { return height_; }
    const FormatInfo& Format() const { return format_; }
    D3DPOOL Pool() const { return pool_; }
    bool IsTextureLevel() const { return container_ != nullptr; }
    TextureContainer9* Container() const { return container_; }
    UINT Face() const { return face_; }
    // Render-target view of this surface (texture, cube face, mip level).
    rhi::RenderTargetRef TargetRef() const { return {RhiTexture(), face_, level_}; }
    UINT Level() const { return level_; }
    // CPU copy in D3D9 layout (allocated on demand).
    std::vector<std::uint8_t>& Shadow();
    std::uint32_t Pitch() const;
    // Pulls GPU contents into the shadow (render targets).
    void ReadBack();
    // Pushes the shadow (or a region) to the GPU.
    void Upload(const RECT* rect);
    void MarkGpuWritten() {
        gpuNewer_ = true;
        if (container_ != nullptr && level_ == 0)
            container_->MarkMipsDirty();
    }
    void ReplaceRhiTexture(std::unique_ptr<rhi::Texture> texture); // back buffer resize

private:
    Kind kind_;
    UINT width_ = 0, height_ = 0;
    FormatInfo format_;
    D3DPOOL pool_ = D3DPOOL_DEFAULT;
    DWORD usage_ = 0;
    bool lockable_ = false;
    TextureContainer9* container_ = nullptr;
    UINT level_ = 0;
    UINT face_ = 0;
    std::unique_ptr<rhi::Texture> texture_; // standalone surfaces
    std::unique_ptr<rhi::Texture> resolved_; // MSAA surfaces: resolve target
    UINT samples_ = 1;
    D3DMULTISAMPLE_TYPE msType_ = D3DMULTISAMPLE_NONE;
    DWORD msQuality_ = 0;
    std::vector<std::uint8_t> shadow_;
    bool gpuNewer_ = false;
    bool locked_ = false;
    bool readOnlyLock_ = false;
    RECT lockRect_{};
    bool lockWhole_ = true;
    HDC dc_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    void* dibBits_ = nullptr;
};

class Texture9 final : public IDirect3DTexture9, public ResourceBase, public TextureContainer9 {
public:
    Texture9(Device9* device, UINT width, UINT height, UINT levels, DWORD usage,
             const FormatInfo& format, D3DPOOL pool);
    ~Texture9() override;
    bool Initialize();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                             DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data, DWORD* size) override;
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override;
    DWORD STDMETHODCALLTYPE SetPriority(DWORD priority) override;
    DWORD STDMETHODCALLTYPE GetPriority() override;
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_TEXTURE; }
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override;
    DWORD STDMETHODCALLTYPE GetLOD() override;
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return levels_; }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE type) override;
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override;
    void STDMETHODCALLTYPE GenerateMipSubLevels() override;
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetSurfaceLevel(UINT level, IDirect3DSurface9** surface) override;
    HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT* locked, const RECT* rect,
                                       DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT* rect) override;

    rhi::Texture* RhiTexture() const override { return texture_.get(); }
    IDirect3DBaseTexture9* Com() override { return this; }
    UINT Width() const override { return width_; }
    UINT Height() const override { return height_; }
    DWORD Usage() const override { return usage_; }
    D3DPOOL Pool() const override { return pool_; }
    const FormatInfo& Format() const override { return format_; }
    Surface9* Level(UINT level) const { return surfaces_[level].get(); }
    void MarkGpuWritten() override {
        for (auto& s : surfaces_)
            s->MarkGpuWritten();
    }
    bool EnableUnorderedAccess() override;
    UINT Levels() const { return levels_; }

private:
    UINT width_, height_, levels_;
    DWORD usage_;
    FormatInfo format_;
    D3DPOOL pool_;
    DWORD lod_ = 0;
    D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
    std::unique_ptr<rhi::Texture> texture_;
    std::vector<std::unique_ptr<Surface9>> surfaces_;
    friend class Surface9;
};

class CubeTexture9 final : public IDirect3DCubeTexture9, public ResourceBase, public TextureContainer9 {
public:
    CubeTexture9(Device9* device, UINT edge, UINT levels, DWORD usage, const FormatInfo& format,
                 D3DPOOL pool);
    bool Initialize();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                             DWORD flags) override {
        return SetPrivateDataImpl(guid, data, size, flags);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data, DWORD* size) override {
        return GetPrivateDataImpl(guid, data, size);
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override {
        return FreePrivateDataImpl(guid);
    }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override {
        const DWORD old = priority;
        priority = p;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_CUBETEXTURE; }
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override {
        const DWORD old = lod_;
        lod_ = lod;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetLOD() override { return lod_; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return levels_; }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE type) override {
        autoGenFilter_ = type;
        return D3D_OK;
    }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override { return autoGenFilter_; }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override;
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(D3DCUBEMAP_FACES face, UINT level,
                                                IDirect3DSurface9** surface) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level, D3DLOCKED_RECT* locked,
                                       const RECT* rect, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face, UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES, const RECT*) override { return D3D_OK; }

    rhi::Texture* RhiTexture() const override { return texture_.get(); }
    IDirect3DBaseTexture9* Com() override { return this; }
    UINT Width() const override { return edge_; }
    UINT Height() const override { return edge_; }
    DWORD Usage() const override { return usage_; }
    D3DPOOL Pool() const override { return pool_; }
    const FormatInfo& Format() const override { return format_; }
    UINT Levels() const { return levels_; }
    Surface9* Face(UINT face, UINT level) const {
        return face < 6 && level < levels_ ? surfaces_[face * levels_ + level].get() : nullptr;
    }

private:
    UINT edge_, levels_;
    DWORD usage_;
    FormatInfo format_;
    D3DPOOL pool_;
    DWORD lod_ = 0;
    D3DTEXTUREFILTERTYPE autoGenFilter_ = D3DTEXF_LINEAR;
    std::unique_ptr<rhi::Texture> texture_;
    std::vector<std::unique_ptr<Surface9>> surfaces_; // face * levels + level
};

class VolumeTexture9;

// One mip level of a volume texture (IDirect3DVolume9): a CPU copy in D3D9
// layout, uploaded whole on UnlockBox.
class Volume9 final : public IDirect3DVolume9 {
public:
    Volume9(VolumeTexture9* container, UINT level, UINT width, UINT height, UINT depth);

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, const void*, DWORD, DWORD) override {
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, void*, DWORD*) override {
        return D3DERR_NOTFOUND;
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID) override { return D3DERR_NOTFOUND; }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** container) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* locked, const D3DBOX* box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox() override;

    std::vector<std::uint8_t>& Shadow() { return shadow_; }
    UINT RowPitch() const { return rowPitch_; }
    UINT SlicePitch() const { return slicePitch_; }
    void Upload();

private:
    VolumeTexture9* container_;
    UINT level_, width_, height_, depth_;
    UINT rowPitch_ = 0, slicePitch_ = 0;
    std::vector<std::uint8_t> shadow_;
    bool locked_ = false;
    bool readOnly_ = false;
};

class VolumeTexture9 final : public IDirect3DVolumeTexture9, public ResourceBase, public TextureContainer9 {
public:
    VolumeTexture9(Device9* device, UINT width, UINT height, UINT depth, UINT levels, DWORD usage,
                   const FormatInfo& format, D3DPOOL pool);
    bool Initialize();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                             DWORD flags) override {
        return SetPrivateDataImpl(guid, data, size, flags);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data, DWORD* size) override {
        return GetPrivateDataImpl(guid, data, size);
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override {
        return FreePrivateDataImpl(guid);
    }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override {
        const DWORD old = priority;
        priority = p;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return D3DRTYPE_VOLUMETEXTURE; }
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override {
        const DWORD old = lod_;
        lod_ = lod;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetLOD() override { return lod_; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return levels_; }
    HRESULT STDMETHODCALLTYPE SetAutoGenFilterType(D3DTEXTUREFILTERTYPE) override { return D3D_OK; }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override { return D3DTEXF_LINEAR; }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override {}
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level, D3DVOLUME_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level, IDirect3DVolume9** volume) override;
    HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX* locked, const D3DBOX* box,
                                      DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) override;
    HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX*) override { return D3D_OK; }

    rhi::Texture* RhiTexture() const override { return texture_.get(); }
    IDirect3DBaseTexture9* Com() override { return this; }
    UINT Width() const override { return width_; }
    UINT Height() const override { return height_; }
    UINT Depth() const { return depth_; }
    DWORD Usage() const override { return usage_; }
    D3DPOOL Pool() const override { return pool_; }
    const FormatInfo& Format() const override { return format_; }
    UINT Levels() const { return levels_; }
    Volume9* Level(UINT level) const { return level < levels_ ? volumes_[level].get() : nullptr; }

private:
    UINT width_, height_, depth_, levels_;
    DWORD usage_;
    FormatInfo format_;
    D3DPOOL pool_;
    DWORD lod_ = 0;
    std::unique_ptr<rhi::Texture> texture_;
    std::vector<std::unique_ptr<Volume9>> volumes_;
    friend class Volume9;
};

// Vertex attributes the emulation derives for effects (see kDerivedInputs in
// d3d9rhi_device.cpp); one rhi vertex stream each.
enum DerivedAttribute {
    kDerivedTangent,
    kDerivedIndex,
    kDerivedEdgeScale,
    kDerivedSmoothNormal,
    kDerivedPrevPosition,
    kDerivedBoneTangent,
    kDerivedCount
};
static_assert(kDerivedCount == rhi::kDerivedStreamCount, "one stream per derived attribute");

// Data derived from a vertex buffer, valid while the key stays the same.
struct DerivedCache {
    std::uint64_t key = 0;
    std::unique_ptr<rhi::Buffer> buffer;
    std::size_t capacity = 0;
    std::vector<float> cpu; // kept for meshes whose vertices are copied or subdivided
    // The same values with the copied vertices of a TangentState appended.
    std::unique_ptr<rhi::Buffer> split;
    std::uint64_t splitKey = 0;
    std::size_t splitCapacity = 0;
};
struct DerivedData {
    DerivedCache slot[kDerivedCount];
    // Positions at the last drawn frame and the one before (POSITION1).
    std::vector<float> current, previous;
    std::uint64_t frame = 0;
    std::uint64_t positionLayout = 0;
};

// What one draw supplies: nullptr where the slot stays unbound.
struct DerivedBinding {
    rhi::Buffer* buffer[kDerivedCount] = {};
    rhi::Format format[kDerivedCount] = {};
    UINT stride[kDerivedCount] = {};
};

struct PreTessState;
struct TangentState;

template <typename Interface, typename Desc> class Buffer9 : public Interface, public ResourceBase {
public:
    Buffer9(Device9* device, UINT length, DWORD usage, D3DPOOL pool, bool index);
    ~Buffer9() override {
        if (skin)
            skin->copies[skinPart] = nullptr;
    }
    bool Initialize();

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data, DWORD size,
                                             DWORD flags) override {
        return SetPrivateDataImpl(guid, data, size, flags);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data, DWORD* size) override {
        return GetPrivateDataImpl(guid, data, size);
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override {
        return FreePrivateDataImpl(guid);
    }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD p) override {
        const DWORD old = priority;
        priority = p;
        return old;
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority; }
    void STDMETHODCALLTYPE PreLoad() override {}
    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override {
        return index_ ? D3DRTYPE_INDEXBUFFER : D3DRTYPE_VERTEXBUFFER;
    }
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void** data, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override;
    HRESULT STDMETHODCALLTYPE GetDesc(Desc* desc) override;

    // Emulation
    void Flush(rhi::Context& context); // upload pending CPU writes
    rhi::Buffer* RhiBuffer() const {
        return !Skinned() ? buffer_.get() : (skinPart == 0 ? skin->main : skin->edge).buffer.get();
    }
    // The CPU copy, brought up to date when the GPU skinned the vertices.
    const std::vector<std::uint8_t>& Data() const {
        if (Skinned())
            skin->FillCopies();
        return data_;
    }
    // The CPU copy as it is, possibly from an earlier pose.
    const std::vector<std::uint8_t>& LastData() const { return data_; }
    bool Skinned() const { return skin != nullptr && skin->active && !skinLeft; }
    UINT Length() const { return length_; }
    D3DFORMAT indexFormat = D3DFMT_INDEX16;
    DWORD fvf = 0;
    std::uint64_t revision = 0; // new value on every write, unique per device
    std::unique_ptr<DerivedData> derived; // vertex buffers only
    std::shared_ptr<PreTessState> preTess; // index buffers only
    std::shared_ptr<TangentState> tangents; // index buffers only
    std::shared_ptr<const VertexFrames> frames; // vertex buffers only (SetVertexFrames)
    UINT frameVertices = 0;
    std::vector<float> boneRest; // TANGENT1 in the rest pose
    std::vector<float> smoothRest; // NORMAL1 in the rest pose, 4 floats per vertex
    std::shared_ptr<SkinState> skin; // SkinVertices; shared by the main and edge vertices
    int skinPart = 0;                // 0 main, 1 edge
    bool skinLeft = false;           // written to since: back to the CPU copy

private:
    UINT length_;
    DWORD usage_;
    D3DPOOL pool_;
    bool index_;
    std::vector<std::uint8_t> data_;
    std::unique_ptr<rhi::Buffer> buffer_;
    bool dirty_ = true;
    // Byte range written since the last Flush (Default buffers upload only it).
    UINT dirtyBegin_ = 0, dirtyEnd_ = 0xFFFFFFFFu; // initially: everything
};

using VertexBuffer9 = Buffer9<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>;
using IndexBuffer9 = Buffer9<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>;

// SetPreTessellation: the mesh and its GPU buffers.
// The vertex copies a mesh needs for its tangent frames (see TangentMesh).
struct TangentState {
    std::uint64_t key = 0;      // what the mesh was built from
    std::uint64_t serial = 0;   // new value on every build, unique per device
    std::uint64_t uvRevision = 0; // vertex revision UvsMatch last looked at
    TangentMesh mesh;
    std::vector<float> rest; // tangents in the rest pose; empty: to be computed
    std::unique_ptr<rhi::Buffer> indices;  // mesh.indices
    std::unique_ptr<rhi::Buffer> vertices; // stream 0 with the copies appended
    std::vector<std::uint8_t> vertexData;
    std::uint64_t vertexKey = 0;
};
struct PreTessState {
    std::shared_ptr<TangentState> frames; // null: no UVs
    std::shared_ptr<TangentState> split;  // `frames` when it copies vertices
    std::vector<PreTessellationRange> ranges; // SetPreTessellation's arguments
    bool pnTriangles = false;
    UINT originalVertices = 0;           // sourceVertices without the copies
    Ref<VertexBuffer9> main, edge;
    PreTessMesh mesh;
    bool uploaded = false;
    std::unique_ptr<rhi::Buffer> sourceIndices, curved, indices;
    struct Stream {
        bool valid = false;
        std::uint64_t key = 0;
        std::unique_ptr<rhi::Buffer> output;
        std::size_t outputBytes = 0;
    };
    struct Source { // a vertex buffer's contents, readable by the shader
        std::uint64_t revision = 0;
        std::unique_ptr<rhi::Buffer> buffer;
        std::size_t bytes = 0;
    };
    Source source[2];                      // main, edge
    Stream vertices[2];                    // main, edge
    Source derivedSource[2][kDerivedCount];
    Stream derived[2][kDerivedCount];
    UINT sourceVertices = 0;
};

class VertexDeclaration9 final : public IDirect3DVertexDeclaration9, public ResourceBase {
public:
    VertexDeclaration9(Device9* device, const D3DVERTEXELEMENT9* elements);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9* elements, UINT* count) override;

    const std::vector<D3DVERTEXELEMENT9>& Elements() const { return elements_; }
    DWORD fvf = 0; // the format it stands for when SetFVF made it
    const std::vector<rhi::VertexElement>& RhiElements() const { return rhiElements_; }
    // Input kind for an input with (usage, index), Float when absent.
    InputKind KindFor(BYTE usage, BYTE index) const;
    std::uint8_t ComponentsFor(BYTE usage, BYTE index) const; // 0 when absent
    bool Has(BYTE usage, BYTE index) const { return ComponentsFor(usage, index) != 0; }
    std::uint64_t id = 0; // unique per declaration, used in pipeline keys

private:
    std::vector<D3DVERTEXELEMENT9> elements_;
    std::vector<rhi::VertexElement> rhiElements_;
    std::vector<std::string> semantics_; // storage for rhiElements_[i].semantic
    std::vector<InputKind> kinds_;
    std::vector<std::uint8_t> components_;
};

// Reports a removed DX11 / DX12 device to the handler of SetDeviceLostHandler.
void NotifyDeviceLost(const std::string& report);

// FNV-1a over the tokens of a D3D9 shader function (labels for GPU timing).
std::uint64_t HashShaderFunction(const DWORD* function, std::size_t tokens);
// Number of tokens up to and including the end token.
std::size_t ShaderFunctionLength(const DWORD* function);

template <typename Interface> class Shader9 final : public Interface, public ResourceBase {
public:
    Shader9(Device9* device, const DWORD* function);
    ~Shader9() override;
    bool Initialize(std::string* error);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE GetFunction(void* data, UINT* size) override;

    const TranslatedShader& Translated() const { return translated_; }
    std::uint64_t FunctionHash() const { return functionHash_; }
    // Compiled RHI shader for the given input kinds (vertex shaders).
    rhi::Shader* Compiled(const std::vector<InputKind>& kinds, std::string* error);

private:
    std::vector<DWORD> function_;
    std::uint64_t functionHash_ = 0;
    TranslatedShader translated_;
    std::map<std::vector<InputKind>, std::unique_ptr<rhi::Shader>> compiled_;
    // HLSL compile started on a worker thread when the shader is created, for
    // the variant most likely needed (all inputs float); the first draw only
    // waits for what is left of it.
    std::vector<InputKind> pendingKinds_;
    std::future<rhi::ShaderCompileResult> pending_;
};

using VertexShader9 = Shader9<IDirect3DVertexShader9>;
using PixelShader9 = Shader9<IDirect3DPixelShader9>;

class Query9 final : public IDirect3DQuery9, public ResourceBase {
public:
    Query9(Device9* device, D3DQUERYTYPE type) : ResourceBase(device), type_(type) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() override { return type_; }
    DWORD STDMETHODCALLTYPE GetDataSize() override;
    HRESULT STDMETHODCALLTYPE Issue(DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetData(void* data, DWORD size, DWORD flags) override;

private:
    D3DQUERYTYPE type_;
};

// ---- device state ------------------------------------------------------------
constexpr int kMaxSamplers = 20; // 0..15 pixel, 16..19 vertex (D3DVERTEXTEXTURESAMPLER0..3)
constexpr int kMaxStreams = 4;
constexpr int kTransformSlots = 25; // 0..23 D3DTS_* below 24, slot 24 = WORLD (256)

struct StreamState {
    Ref<VertexBuffer9> buffer;
    UINT offset = 0;
    UINT stride = 0;
    UINT frequency = 1;
};

struct LightState {
    D3DLIGHT9 light{};
    bool enabled = false;
};

struct DeviceState {
    DWORD renderStates[256] = {};
    DWORD samplerStates[kMaxSamplers][14] = {};
    DWORD textureStageStates[8][33] = {};
    D3DMATRIX transforms[kTransformSlots] = {};
    Ref<IDirect3DBaseTexture9> textures[kMaxSamplers];
    Ref<VertexShader9> vertexShader;
    Ref<PixelShader9> pixelShader;
    Ref<VertexDeclaration9> declaration;
    DWORD fvf = 0;
    float vsConstF[256][4] = {};
    int vsConstI[16][4] = {};
    BOOL vsConstB[16] = {};
    float psConstF[224][4] = {};
    int psConstI[16][4] = {};
    BOOL psConstB[16] = {};
    StreamState streams[kMaxStreams];
    Ref<IndexBuffer9> indices;
    D3DVIEWPORT9 viewport{};
    RECT scissor{};
    D3DMATERIAL9 material{};
    std::map<DWORD, LightState> lights;
    float clipPlanes[6][4] = {};
};

// What a change of DeviceState makes the next draw send again.
enum : std::uint32_t {
    kChangedVertexConstants = 1,
    kChangedPixelConstants = 2,
    kChangedConstants = 3,
    kChangedSamplers = 4,
    kChangedAll = 7,
};

// Which parts of DeviceState a recorded state block owns.
struct StateMask {
    std::vector<bool> renderStates = std::vector<bool>(256);
    std::vector<bool> samplerStates = std::vector<bool>(kMaxSamplers * 14);
    std::vector<bool> textureStageStates = std::vector<bool>(8 * 33);
    std::vector<bool> transforms = std::vector<bool>(kTransformSlots);
    std::vector<bool> textures = std::vector<bool>(kMaxSamplers);
    bool vertexShader = false, pixelShader = false, declaration = false, fvf = false;
    std::vector<bool> vsConstF = std::vector<bool>(256), psConstF = std::vector<bool>(224);
    std::vector<bool> vsConstI = std::vector<bool>(16), psConstI = std::vector<bool>(16);
    std::vector<bool> vsConstB = std::vector<bool>(16), psConstB = std::vector<bool>(16);
    std::vector<bool> streams = std::vector<bool>(kMaxStreams);
    bool indices = false, viewport = false, scissor = false, material = false;
    std::vector<DWORD> lights; // light indices touched
    void SetAll();

    // The same as lists: effects save and restore a few states around every pass.
    struct Lists {
        std::vector<std::uint16_t> renderStates, samplerStates, textureStageStates, transforms,
            textures;
        std::vector<std::uint16_t> vsConstI, psConstI, vsConstB, psConstB, streams;
        std::vector<std::pair<std::uint16_t, std::uint16_t>> vsConstF, psConstF; // first, count
    };
    const Lists& Entries() const;
    void Touch() { listed_ = false; } // before changing the flags

private:
    mutable Lists lists_;
    mutable bool listed_ = false;
};

class StateBlock9 final : public IDirect3DStateBlock9, public ResourceBase {
public:
    StateBlock9(Device9* device) : ResourceBase(device) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return AddRefImpl(); }
    ULONG STDMETHODCALLTYPE Release() override { return ReleaseImpl(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** device) override;
    HRESULT STDMETHODCALLTYPE Capture() override;
    HRESULT STDMETHODCALLTYPE Apply() override;

    DeviceState state;
    StateMask mask;
};

// ---- device -------------------------------------------------------------------
class Direct3D9;

// D3DMULTISAMPLE_2..16_SAMPLES map to their count.  NONMASKABLE quality q
// selects 2 << q samples (qualities 0, 1, 2 = 2x, 4x, 8x), matching the
// quality-level count CheckDeviceMultiSampleType reports.
// Per-interval counters for MIKUDANCESTUDIO_RHI_STATS=1 (written to the log
// every ~2 s by Present).  Cheap enough to collect unconditionally.
struct EmulationStats {
    std::uint64_t frames = 0, draws = 0, skipped = 0;
    std::uint64_t compiles = 0, pipelines = 0, readbacks = 0;
    std::uint64_t bufferBytes = 0, textureBytes = 0;
    double drawMs = 0, compileMs = 0, readbackMs = 0, presentMs = 0, frameMs = 0;
};

inline double NowMs() {
    static const double frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * 1000.0 / frequency;
}

inline UINT SampleCountOf(D3DMULTISAMPLE_TYPE type, DWORD quality) {
    if (type == D3DMULTISAMPLE_NONMASKABLE)
        return 2u << (quality > 2 ? 2 : quality);
    return type >= D3DMULTISAMPLE_2_SAMPLES ? static_cast<UINT>(type) : 1u;
}

class Device9 final : public IDirect3DDevice9 {
public:
    Device9(Direct3D9* parent, std::unique_ptr<rhi::Device> device, HWND window,
            const D3DPRESENT_PARAMETERS& pp, DWORD behavior, D3DDEVTYPE type);
    ~Device9();
    bool Initialize(std::string* error);
    // Parameters as adjusted by Initialize/Reset (multisampling may be dropped).
    void GetPresentParameters(D3DPRESENT_PARAMETERS* out) const { *out = pp_; }
    // GenerateMipSubLevels / automatic autogen: rebuilds levels 1..n.
    void GenerateMips(TextureContainer9* texture);
    EmulationStats& Stats() { return stats_; }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    // IDirect3DDevice9
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override;
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override;
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override;
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** d3d) override;
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* caps) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT swapChain, D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* params) override;
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT x, UINT y, IDirect3DSurface9* bitmap) override;
    void STDMETHODCALLTYPE SetCursorPosition(int x, int y, DWORD flags) override;
    BOOL STDMETHODCALLTYPE ShowCursor(BOOL show) override;
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(D3DPRESENT_PARAMETERS* pp,
                                                        IDirect3DSwapChain9** swapChain) override;
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT index, IDirect3DSwapChain9** swapChain) override;
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override;
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* pp) override;
    HRESULT STDMETHODCALLTYPE Present(const RECT* source, const RECT* dest, HWND window,
                                      const RGNDATA* dirty) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT swapChain, UINT index, D3DBACKBUFFER_TYPE type,
                                            IDirect3DSurface9** surface) override;
    HRESULT STDMETHODCALLTYPE GetRasterStatus(UINT swapChain, D3DRASTER_STATUS* status) override;
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL enable) override;
    void STDMETHODCALLTYPE SetGammaRamp(UINT swapChain, DWORD flags, const D3DGAMMARAMP* ramp) override;
    void STDMETHODCALLTYPE GetGammaRamp(UINT swapChain, D3DGAMMARAMP* ramp) override;
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT width, UINT height, UINT levels, DWORD usage,
                                            D3DFORMAT format, D3DPOOL pool,
                                            IDirect3DTexture9** texture, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT width, UINT height, UINT depth, UINT levels,
                                                  DWORD usage, D3DFORMAT format, D3DPOOL pool,
                                                  IDirect3DVolumeTexture9** texture,
                                                  HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edge, UINT levels, DWORD usage,
                                                D3DFORMAT format, D3DPOOL pool,
                                                IDirect3DCubeTexture9** texture,
                                                HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
                                                 IDirect3DVertexBuffer9** buffer,
                                                 HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT length, DWORD usage, D3DFORMAT format,
                                                D3DPOOL pool, IDirect3DIndexBuffer9** buffer,
                                                HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(UINT width, UINT height, D3DFORMAT format,
                                                 D3DMULTISAMPLE_TYPE multisample, DWORD quality,
                                                 BOOL lockable, IDirect3DSurface9** surface,
                                                 HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(UINT width, UINT height, D3DFORMAT format,
                                                        D3DMULTISAMPLE_TYPE multisample,
                                                        DWORD quality, BOOL discard,
                                                        IDirect3DSurface9** surface,
                                                        HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* source, const RECT* sourceRect,
                                            IDirect3DSurface9* dest, const POINT* destPoint) override;
    HRESULT STDMETHODCALLTYPE UpdateTexture(IDirect3DBaseTexture9* source,
                                            IDirect3DBaseTexture9* dest) override;
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(IDirect3DSurface9* renderTarget,
                                                  IDirect3DSurface9* dest) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT swapChain, IDirect3DSurface9* dest) override;
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* source, const RECT* sourceRect,
                                          IDirect3DSurface9* dest, const RECT* destRect,
                                          D3DTEXTUREFILTERTYPE filter) override;
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* surface, const RECT* rect,
                                        D3DCOLOR color) override;
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(UINT width, UINT height,
                                                          D3DFORMAT format, D3DPOOL pool,
                                                          IDirect3DSurface9** surface,
                                                          HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE SetRenderTarget(DWORD index, IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD index, IDirect3DSurface9** surface) override;
    HRESULT STDMETHODCALLTYPE SetDepthStencilSurface(IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE GetDepthStencilSurface(IDirect3DSurface9** surface) override;
    HRESULT STDMETHODCALLTYPE BeginScene() override;
    HRESULT STDMETHODCALLTYPE EndScene() override;
    HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* rects, DWORD flags,
                                    D3DCOLOR color, float z, DWORD stencil) override;
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state,
                                           const D3DMATRIX* matrix) override;
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state, D3DMATRIX* matrix) override;
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE state,
                                                const D3DMATRIX* matrix) override;
    HRESULT STDMETHODCALLTYPE SetViewport(const D3DVIEWPORT9* viewport) override;
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* viewport) override;
    HRESULT STDMETHODCALLTYPE SetMaterial(const D3DMATERIAL9* material) override;
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* material) override;
    HRESULT STDMETHODCALLTYPE SetLight(DWORD index, const D3DLIGHT9* light) override;
    HRESULT STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT9* light) override;
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD index, BOOL enable) override;
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD index, BOOL* enable) override;
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD index, const float* plane) override;
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD index, float* plane) override;
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state, DWORD value) override;
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state, DWORD* value) override;
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                               IDirect3DStateBlock9** block) override;
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override;
    HRESULT STDMETHODCALLTYPE EndStateBlock(IDirect3DStateBlock9** block) override;
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9* status) override;
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* status) override;
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage, IDirect3DBaseTexture9** texture) override;
    HRESULT STDMETHODCALLTYPE SetTexture(DWORD stage, IDirect3DBaseTexture9* texture) override;
    HRESULT STDMETHODCALLTYPE GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                   DWORD* value) override;
    HRESULT STDMETHODCALLTYPE SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                                   DWORD value) override;
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                              DWORD* value) override;
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD sampler, D3DSAMPLERSTATETYPE type,
                                              DWORD value) override;
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* passes) override;
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT palette, const PALETTEENTRY* entries) override;
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT palette, PALETTEENTRY* entries) override;
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT palette) override;
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT* palette) override;
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* rect) override;
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* rect) override;
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL software) override;
    BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override;
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float segments) override;
    float STDMETHODCALLTYPE GetNPatchMode() override;
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT startVertex,
                                            UINT primitiveCount) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type, INT baseVertex,
                                                   UINT minIndex, UINT numVertices,
                                                   UINT startIndex, UINT primitiveCount) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type, UINT primitiveCount,
                                              const void* data, UINT stride) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE type, UINT minIndex,
                                                     UINT numVertices, UINT primitiveCount,
                                                     const void* indexData, D3DFORMAT indexFormat,
                                                     const void* vertexData, UINT stride) override;
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT srcStart, UINT destIndex, UINT count,
                                              IDirect3DVertexBuffer9* dest,
                                              IDirect3DVertexDeclaration9* declaration,
                                              DWORD flags) override;
    HRESULT STDMETHODCALLTYPE CreateVertexDeclaration(const D3DVERTEXELEMENT9* elements,
                                                      IDirect3DVertexDeclaration9** declaration) override;
    HRESULT STDMETHODCALLTYPE SetVertexDeclaration(IDirect3DVertexDeclaration9* declaration) override;
    HRESULT STDMETHODCALLTYPE GetVertexDeclaration(IDirect3DVertexDeclaration9** declaration) override;
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) override;
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD* fvf) override;
    HRESULT STDMETHODCALLTYPE CreateVertexShader(const DWORD* function,
                                                 IDirect3DVertexShader9** shader) override;
    HRESULT STDMETHODCALLTYPE SetVertexShader(IDirect3DVertexShader9* shader) override;
    HRESULT STDMETHODCALLTYPE GetVertexShader(IDirect3DVertexShader9** shader) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT start, const float* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT start, float* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT start, const int* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT start, int* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT start, const BOOL* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT start, BOOL* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream, IDirect3DVertexBuffer9* buffer,
                                              UINT offset, UINT stride) override;
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT stream, IDirect3DVertexBuffer9** buffer,
                                              UINT* offset, UINT* stride) override;
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT stream, UINT divider) override;
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT stream, UINT* divider) override;
    HRESULT STDMETHODCALLTYPE SetIndices(IDirect3DIndexBuffer9* indices) override;
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** indices) override;
    HRESULT STDMETHODCALLTYPE CreatePixelShader(const DWORD* function,
                                                IDirect3DPixelShader9** shader) override;
    HRESULT STDMETHODCALLTYPE SetPixelShader(IDirect3DPixelShader9* shader) override;
    HRESULT STDMETHODCALLTYPE GetPixelShader(IDirect3DPixelShader9** shader) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT start, const float* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT start, float* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT start, const int* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT start, int* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT start, const BOOL* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT start, BOOL* data, UINT count) override;
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT handle, const float* segments,
                                            const D3DRECTPATCH_INFO* info) override;
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT handle, const float* segments,
                                           const D3DTRIPATCH_INFO* info) override;
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT handle) override;
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** query) override;

    // ---- emulation ----
    rhi::Device& Rhi() { return *rhi_; }
    rhi::Context& Context() { return rhi_->ImmediateContext(); }
    void Capture(DeviceState* state, const StateMask* mask);
    void Apply(const DeviceState& state, const StateMask& mask);
    bool Recording() const { return recording_ != nullptr; }
    void FlushResources(); // upload dirty CPU data used by the next draw
    void SetNativePass(NativePass* pass) {
        nativePass_ = pass;
        InvalidateBindings();
    }
    void InvalidateBindings() {
        bindingsValid_ = false;
        texturesValid_ = samplersValid_ = false;
        constantsValid_[0] = constantsValid_[1] = false;
    }
    bool SkinVertices(IDirect3DVertexBuffer9* main, IDirect3DVertexBuffer9* edge, const SkinningInput& input);
    bool SetPreTessellation(IDirect3DIndexBuffer9* indices, IDirect3DVertexBuffer9* mainVertices,
                            IDirect3DVertexBuffer9* edgeVertices, UINT vertexCount,
                            const PreTessellationRange* ranges, std::size_t count, bool pnTriangles);
    bool BindForNative(); // render targets + viewport for native draws
    // Compute work of a native effect pass between draws (see d3d9rhi.hpp).
    // Tone curve for 8-bit read-back of the half-float back buffer (0 none).
    int CaptureToneMap() const { return outputMode_ != OutputMode::Sdr8 ? tonemap_ : 0; }
    bool RunCompute(const char* label, IDirect3DBaseTexture9* const* written, std::size_t count,
                    const std::function<bool(rhi::Context&, const rhi::HostSlots&)>& record);
    // Linear RGBA floats of the back buffer (sRGB decoded), for EXR capture.
    bool CaptureBackBuffer(std::vector<float>* rgba, std::uint32_t* width, std::uint32_t* height);
    std::uint64_t NextId() { return ++idCounter_; }
    const D3DCAPS9& Caps() const { return caps_; }
    // Resources do not hold references on the device (that would cycle
    // through the objects the device itself keeps); instead the device stays
    // alive until both its reference count and its live resources reach zero.
    void ResourceCreated() { ++liveResources_; }
    // Drops cached pipelines that use `shader` (called when it is destroyed).
    void ForgetShader(const rhi::Shader* shader);
    void ResourceDestroyed();

private:
    // Recording block state or live state; `changes`: what the caller changes there
    // (kChanged*).
    DeviceState& Target(std::uint32_t changes);
    void Changed(std::uint32_t changes) { changes_ |= changes; }
    StateMask* Mask() {
        if (recording_ == nullptr)
            return nullptr;
        recording_->mask.Touch();
        return &recording_->mask;
    }
    void SetDefaultState();
    bool CreateBackBuffer(std::string* error);
    bool PrepareDraw(D3DPRIMITIVETYPE type);
    // Pre-tessellation (SetPreTessellation).
    PreTessState* PreTessFor(D3DPRIMITIVETYPE type, INT baseVertex, UINT startIndex,
                             UINT primitiveCount);
    bool UploadPreTessSource(PreTessState::Source& source, const void* data, std::size_t bytes,
                             std::uint64_t revision);
    bool UpdatePreTessVertices(PreTessState& state, int which, bool* dispatched);
    rhi::Buffer* PreTessDerived(DerivedAttribute attribute, const DerivedCache& cache,
                                bool* dispatched);
    HRESULT DrawPreTessellated(PreTessState& state, UINT startIndex, UINT primitiveCount);
    // Vertex copies for tangent frames.
    // `contents`: whether the vertices themselves are needed.
    bool VertexSource(const VertexDeclaration9& decl, TangentSource* source, int* found, bool contents = true) const;
    bool SmoothNormalsOf(const TangentSource& source, std::vector<float>* out); // of a skinned model
    const VertexFrames* FramesOf(const TangentSource& source) const;
    bool TangentsFit(TangentState& state, const TangentSource& source, std::uint64_t revision);
    void PoseTangents(TangentState& state, const TangentSource& source, std::vector<float>* out);
    void BoneTangents(const TangentSource& source, std::vector<float>* out);
    TangentState* TangentsFor(const TangentSource& source, std::uint64_t layout);
    bool WantsTangent(const VertexDeclaration9& decl) const;
    TangentState* SplitFor(D3DPRIMITIVETYPE type, INT baseVertex, UINT startIndex);
    HRESULT DrawSplit(TangentState& state, UINT startIndex, UINT primitiveCount);
    TangentState* splitDraw_ = nullptr; // the current draw reads its buffers
    void DrawList(const std::vector<std::uint32_t>& list);
    std::uint64_t tangentSerial_ = 0;
    PreTessellator preTessellator_;
    Skinner skinner_;
    PreTessState* preTessDraw_ = nullptr; // the current draw reads its buffers
    int preTessStream_ = 0;               // 0 main, 1 edge
    bool BindTargets();
    void UploadConstants(bool ffpVertex, bool ffpPixel);
    void BindTexturesAndSamplers(bool ffpPixel);
    rhi::PipelineDesc HostPipelineDesc(rhi::Topology topology) const;
    rhi::Pipeline* ResolvePipeline(rhi::Shader* vs, rhi::Shader* ps,
                                   const std::vector<rhi::VertexElement>& layout,
                                   std::uint64_t layoutId, rhi::Topology topology,
                                   rhi::Shader* lineShader);
    // Expands lines on a multisampled target; nullptr when `type` needs none.
    rhi::Shader* LineShader(D3DPRIMITIVETYPE type);
    rhi::Shader* FfpVertexShader(const FfpVertexKey& key);
    rhi::Shader* FfpPixelShader(const FfpPixelKey& key);
    rhi::Shader* InternalShader(const char* source, rhi::ShaderStage stage);
    VertexDeclaration9* CurrentDeclaration();
    HRESULT DrawConverted(D3DPRIMITIVETYPE type, UINT count, bool indexed, INT baseVertex,
                          UINT startIndex, UINT startVertex);
    // `width` x `height` is the size of the targets (the mip / face size).
    HRESULT ClearRegion(const RECT& rect, DWORD flags, D3DCOLOR color, float z, DWORD stencil,
                        const rhi::RenderTargetRef* colors, std::uint32_t colorCount,
                        rhi::Texture* depth, UINT width, UINT height);
    // Rebuilds the mip chains of bound D3DUSAGE_AUTOGENMIPMAP textures that
    // changed; must run before targets and pipeline are bound for a draw.
    void ResolveAutoGenMips();
    // Instances of the next indexed draw when stream 0 is marked
    // D3DSTREAMSOURCE_INDEXEDDATA (0: not instanced).
    UINT InstanceCount() const {
        const UINT f = state_.streams[0].frequency;
        return (f & D3DSTREAMSOURCE_INDEXEDDATA) ? (f & 0x3FFFFFFFu) : 0;
    }
    std::vector<rhi::VertexElement> instancedLayout_;
    // Supplies `attribute` for the current draw in `binding`, leaving it unset
    // when the geometry cannot.  `type`: the shader input's component type.
    void Derive(DerivedAttribute attribute, int type, const VertexDeclaration9& decl,
                DerivedBinding* binding);
    void AppendDerived(const DerivedBinding& binding, std::vector<rhi::VertexElement>* layout) const;
    void BindDerived(const DerivedBinding& binding);
    bool triangleListDraw_ = false; // inside an indexed triangle-list draw
    INT drawBaseVertex_ = 0;
    std::uint64_t frameNumber_ = 1; // advances at Present
    std::vector<float> derivedScratch_;
    std::vector<rhi::VertexElement> derivedLayout_;
    // GPU timing per pass.
    std::unordered_map<std::uint64_t, std::string> shaderLabels_;
    bool timingEnabled_ = false;
    std::string timingKey_;
    void TimeSection(const std::string& label);

public:
    void RegisterShaderLabel(std::uint64_t hash, const char* label) { shaderLabels_[hash] = label; }
    void SetTimingEnabled(bool enabled);
    bool LatestTimings(std::vector<rhi::GpuTiming>* out) { return Context().LatestTimings(out); }

private:
    // StretchRect from cube faces / mip levels goes through these.
    std::map<std::tuple<UINT, UINT, int>, std::unique_ptr<rhi::Texture>> blitScratch_;
    rhi::Texture* DepthFor(std::uint32_t width, std::uint32_t height, std::uint32_t samples);
    // Draws `source` (a level-0 2D surface) into `dest` (any face / mip).
    // output != nullptr: the present-time output transform (HDR scRGB and /
    // or tone mapping, see kBlitHdrPs for the constant layout).
    HRESULT BlitTexture(rhi::Texture* source, const RECT& sourceRect,
                        const rhi::RenderTargetRef& dest, const RECT& destRect, bool linear,
                        const rhi::Float4* output = nullptr);
    rhi::Texture* ScratchTexture(UINT width, UINT height, rhi::Format format);
    HRESULT Blit(Surface9* source, const RECT& sourceRect, const rhi::RenderTargetRef& dest,
                 const RECT& destRect, bool linear, const rhi::Float4* output = nullptr);

    std::atomic<ULONG> refs_{1};
    Direct3D9* parent_;
    std::unique_ptr<rhi::Device> rhi_; // ~Device9 releases whatever it made first
    HWND window_;
    D3DPRESENT_PARAMETERS pp_;
    EmulationStats stats_;
    double statsStart_ = 0, lastPresentEnd_ = 0;
    void ReportStats();
    DWORD behavior_;
    D3DDEVTYPE type_;
    D3DCAPS9 caps_{};

    DeviceState state_;
    StateBlock9* recording_ = nullptr;
    Ref<Surface9> renderTargets_[4];
    Ref<Surface9> depthStencil_;
    Ref<Surface9> backBuffer_;
    Ref<Surface9> autoDepth_;

    struct SwapChainEntry {
        // Flip-model swap chains always cover their whole window, while D3D9
        // Present only touches the destination rectangle.  The swap chain
        // therefore lives on a click-through child window placed over that
        // rectangle, leaving GDI-painted parts of the parent (timeline,
        // panels) visible.
        HWND overlay = nullptr;
        std::unique_ptr<rhi::SwapChain> swapChain;
        UINT width = 0, height = 0;
        ~SwapChainEntry();
        SwapChainEntry() = default;
        SwapChainEntry(const SwapChainEntry&) = delete;
        SwapChainEntry& operator=(const SwapChainEntry&) = delete;
        float peakNits = 0.0f; // monitor peak luminance (HDR tone mapping)
    };
    std::map<HWND, SwapChainEntry> swapChains_;

    std::unordered_map<std::string, std::unique_ptr<rhi::Shader>> ffpShaders_;
    std::unordered_map<std::uint64_t, std::unique_ptr<rhi::Pipeline>> pipelines_;
    std::set<std::string> reportedSkips_; // PrepareDraw diagnostics, once per reason
    std::map<DWORD, Ref<VertexDeclaration9>> fvfDeclarations_;
    std::unique_ptr<rhi::Shader> blitVs_, blitPs_, clearVs_, clearPs_, lineGs_;
    bool lineGsFailed_ = false;
    std::unique_ptr<rhi::Shader> blitHdrPs_;
    // MIKUDANCESTUDIO_OUTPUT (File > Render settings > Output): 8 / 10 / hdr.
    enum class OutputMode { Sdr8, Sdr10, Hdr };
    OutputMode outputMode_ = OutputMode::Sdr8;
    float hdrScale_ = 2.5f; // SDR white in scRGB units (nits / 80)
    int tonemap_ = 0;          // 0 none, 1 soft knee, 2 ACES (MIKUDANCESTUDIO_TONEMAP)
    bool deviceLostReported_ = false;
    float hdrPeakNits_ = 0.0f; // MIKUDANCESTUDIO_HDR_PEAK; 0 = ask the monitor
    std::unique_ptr<rhi::Buffer> upVertices_, upIndices_;
    std::size_t upVertexCapacity_ = 0, upIndexCapacity_ = 0;
    rhi::Float4 lastConstants_[2][rhi::kMaxConstantRegisters] = {};
    bool constantsValid_[2] = {false, false};
    // State changes the context has not seen yet (kChanged*).  Without any, the
    // registers and samplers of the last draw still hold.
    std::uint32_t changes_ = kChangedAll;
    bool samplersValid_ = false;
    // The last few fixed-function shaders: a scene switches between a handful.
    template <typename Key> struct RecentShaders {
        std::pair<Key, rhi::Shader*> entries[8] = {};
        int next = 0;
        rhi::Shader* Find(const Key& key) const {
            for (const auto& e : entries)
                if (e.second != nullptr && e.first == key)
                    return e.second;
            return nullptr;
        }
        rhi::Shader* Add(const Key& key, rhi::Shader* shader) {
            if (shader != nullptr) {
                entries[next] = {key, shader};
                next = (next + 1) % 8;
            }
            return shader;
        }
    };
    RecentShaders<FfpVertexKey> lastFfpVertex_;
    RecentShaders<FfpPixelKey> lastFfpPixel_;
    std::vector<InputKind> inputKinds_; // scratch of PrepareDraw
    int uploadedFfp_ = -1;
    bool bindingsValid_ = false;
    std::uint64_t idCounter_ = 0;
    bool inScene_ = false;
    std::atomic<ULONG> liveResources_{0};
    bool released_ = false;
    bool releasingInternal_ = false;
    // What is currently bound on the RHI context (to skip redundant calls).
    rhi::Texture* boundColors_[4] = {};
    rhi::RenderTargetRef boundRefs_[4] = {}; // face / mip of each bound target
    UINT boundWidth_ = 0, boundHeight_ = 0;  // size of the bound targets
    rhi::Texture* boundDepth_ = nullptr;
    std::uint32_t boundTargetCount_ = 0;
    D3DVIEWPORT9 boundViewport_{};
    RECT boundScissor_{};
    bool boundViewportValid_ = false;
    rhi::Texture* boundTextures_[kMaxSamplers] = {};
    bool texturesValid_ = false;
    NativePass* nativePass_ = nullptr;
    bool upActive_ = false; // stream 0 comes from upVertices_ (DrawPrimitiveUP)
    UINT upStride_ = 0;
    const std::uint8_t* upData_ = nullptr; // the current UP draw's vertices
    std::size_t upDataBytes_ = 0;
    // Index lists with adjacency, by the hash of the triangle list.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> adjacency_;
    bool RebuildsIndices(D3DPRIMITIVETYPE type) const;
    void BuildIndexList(D3DPRIMITIVETYPE type, const std::vector<std::uint32_t>& source,
                        const std::uint8_t* vertices, std::size_t vertexBytes, UINT stride,
                        INT baseVertex, std::vector<std::uint32_t>* out);
    std::map<std::tuple<Surface9*, std::uint32_t, std::uint32_t>, std::unique_ptr<rhi::Texture>>
        proxyDepths_;
    void ReleaseInternalObjects();
};

class Direct3D9 final : public IDirect3D9 {
public:
    Direct3D9(rhi::Backend backend, const rhi::DeviceOptions& options)
        : backend_(backend), options_(options) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void* init) override;
    UINT STDMETHODCALLTYPE GetAdapterCount() override;
    HRESULT STDMETHODCALLTYPE GetAdapterIdentifier(UINT adapter, DWORD flags,
                                                   D3DADAPTER_IDENTIFIER9* id) override;
    UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT adapter, D3DFORMAT format) override;
    HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT adapter, D3DFORMAT format, UINT mode,
                                               D3DDISPLAYMODE* out) override;
    HRESULT STDMETHODCALLTYPE GetAdapterDisplayMode(UINT adapter, D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT adapter, D3DDEVTYPE type, D3DFORMAT display,
                                              D3DFORMAT backBuffer, BOOL windowed) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT adapter, D3DDEVTYPE type, D3DFORMAT display,
                                                DWORD usage, D3DRESOURCETYPE resource,
                                                D3DFORMAT format) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT adapter, D3DDEVTYPE type,
                                                         D3DFORMAT format, BOOL windowed,
                                                         D3DMULTISAMPLE_TYPE samples,
                                                         DWORD* quality) override;
    HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT adapter, D3DDEVTYPE type,
                                                     D3DFORMAT display, D3DFORMAT renderTarget,
                                                     D3DFORMAT depthStencil) override;
    HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(UINT adapter, D3DDEVTYPE type,
                                                          D3DFORMAT source,
                                                          D3DFORMAT target) override;
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT adapter, D3DDEVTYPE type, D3DCAPS9* caps) override;
    HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT adapter) override;
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT adapter, D3DDEVTYPE type, HWND focus,
                                           DWORD behavior, D3DPRESENT_PARAMETERS* pp,
                                           IDirect3DDevice9** device) override;

    static void FillCaps(D3DCAPS9* caps);

private:
    std::atomic<ULONG> refs_{1};
    rhi::Backend backend_;
    rhi::DeviceOptions options_;
    // Created on the first capability query and handed to the first
    // CreateDevice, so querying MSAA support does not cost a second device.
    std::unique_ptr<rhi::Device> probe_;
    rhi::Device* Probe();
};

} // namespace mikudancestudio::d3d9rhi

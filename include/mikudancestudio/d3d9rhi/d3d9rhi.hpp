// ===========================================================================
// MikuDanceStudio D3D9 emulation on the RHI (native DX11 / DX12)
// ===========================================================================
// Not part of the original MikuMikuDance binary.  CreateDirect3D9OnRhi()
// returns an IDirect3D9 whose devices implement IDirect3DDevice9 on top of
// rhi::Device.  The existing renderer, D3DX (textures, meshes, fonts,
// sprites, ID3DXEffect) and the embedded MMEffect keep calling the D3D9 API
// unchanged; underneath:
//
//   * D3D9 shader bytecode (vs_1_1..vs_3_0, ps_2_0..ps_3_0) is translated to
//     HLSL and compiled to SM5 (src/d3d9rhi/sm3_translator.*);
//   * fixed-function state becomes generated shaders (src/d3d9rhi/ffp.*);
//   * resources keep a CPU copy in their D3D9 format for Lock/Unlock and are
//     uploaded (converted where DXGI has no equivalent) before use;
//   * Present blits the D3D9 back buffer (screen-sized in MikuMikuDance) to a
//     flip-model swap chain sized to the window.
//
// Not emulated: cube/volume textures, multisampling (reported unsupported, so
// MikuMikuDance falls back to no MSAA), fog, user clip planes, point sprites,
// ps_1_x, NVIDIA 3D Vision.
// ===========================================================================
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <Windows.h>
#include <d3d9.h>

#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::d3d9rhi {

// Returns nullptr and fills `error` when the backend cannot be created.
IDirect3D9* CreateDirect3D9OnRhi(rhi::Backend backend, const rhi::DeviceOptions& options,
                                 std::string* error);

// Interop for code that mixes D3D9 calls with native RHI work (SM6 effects).
// All return nullptr when the object does not belong to an emulated device.
rhi::Device* GetRhiDevice(IDirect3DDevice9* device);
rhi::Texture* GetRhiTexture(IDirect3DBaseTexture9* texture);
rhi::Texture* GetRhiSurfaceTexture(IDirect3DSurface9* surface);
// Uploads pending CPU writes and binds the device's current render targets,
// viewport and vertex/index streams to the RHI context, so native draws can
// be interleaved with D3D9 draws.  Returns the context to draw with.
rhi::Context* PrepareNativeDraw(IDirect3DDevice9* device);
// After native draws: forget cached state so the next D3D9 draw rebinds.
void EndNativeDraw(IDirect3DDevice9* device);

// A native pass replaces shaders, pipeline state, constants, textures and
// samplers of the following D3D9 draws (an ID3DXEffect pass whose shaders are
// native RHI shaders, e.g. SM6 effects).  Render targets, viewport, vertex and
// index streams still come from the D3D9 state.
class NativePass {
public:
    virtual ~NativePass() = default;
    // `hostState` carries the current D3D9 render states and target formats;
    // `layout` the vertex declaration of the draw.
    virtual bool Apply(rhi::Context& context, const rhi::PipelineDesc& hostState,
                       const std::vector<rhi::VertexElement>& layout) = 0;
    // Name of the pass for the GPU timing window ("file.fx  Technique/Pass").
    virtual const char* Label() const { return nullptr; }
    // Component type (0 float, 1 uint, 2 int) of a vertex input the pass reads,
    // -1 when it does not.  Inputs the layout lacks may then be derived
    // (tangents, vertex index, ...).  `semantic` is upper case.
    virtual int InputType(const char* /*semantic*/, unsigned /*index*/) const { return -1; }
    // Whether the pass has a geometry / hull / domain shader.  Those stages
    // have no D3D9 state of their own; they get the pixel stage's textures and
    // samplers for the slots the pass does not bind itself.
    virtual bool UsesStage(rhi::ShaderStage /*stage*/) const { return false; }
    // Triangle draws are turned into triangle lists with adjacency.
    virtual bool NeedsAdjacency() const { return false; }
    // InputPatch size of the hull shader (0: no tessellation). 3 takes the
    // host's triangles; other sizes take the draw's vertices as submitted.
    virtual unsigned PatchPoints() const { return 0; }
};
// Per-vertex edge scale of a model's vertex buffer (one float per vertex, the
// PMX value), attached with IDirect3DVertexBuffer9::SetPrivateData.  Effects
// read it as PSIZE14 (_EDGESCALE).
inline constexpr GUID kVertexEdgeScaleData = {
    0x6b1f3c52, 0x9a0d, 0x4e57, {0x9c, 0x31, 0x2d, 0x7a, 0x55, 0x10, 0xe4, 0x8b}};

// How the vertices of a skinned mesh turn.  With it the tangents are computed
// once, in the rest pose, and then rotated like the normals; without it they
// are recomputed from the vertices of every frame.
class VertexFrames {
public:
    virtual ~VertexFrames() = default;
    // The rest pose without any morph: position and normal, 6 floats per vertex.
    virtual bool Rest(float* out) const = 0;
    // The direction of the bones moving each vertex in the rest pose: 3 floats
    // per vertex, any length, 0 when there is none.
    virtual bool BoneAxes(float* out) const = 0;
    // Turns vectors (4 floats each, w is kept) as the vertices' normals were
    // turned for the current contents of the vertex buffer.  Vector i belongs to
    // vertex origin[i], or i when `origin` is null.
    virtual bool Rotate(const float* in, const std::uint32_t* origin, std::size_t count, float* out) const = 0;
    // Normals of the rest pose that are the same for all vertices at one point of
    // a surface: 3 floats per vertex (NORMAL1).  False: computed from the vertices.
    virtual bool SmoothNormals(float* /*out*/) const { return false; }
};
// `vertices` starts with `vertexCount` vertices described by `frames` (nullptr:
// none).  Returns false for non-emulated devices.
bool SetVertexFrames(IDirect3DDevice9* device, IDirect3DVertexBuffer9* vertices, UINT vertexCount,
                     std::shared_ptr<const VertexFrames> frames);

// Skinning with a compute shader: fills the GPU copies of a model's two vertex
// buffers.  Draws use them; the CPU copies follow only when something reads them
// (Lock, tangents, pre-tessellation), through `cpu`.
struct SkinVertex {
    float normal[3];
    float smoothNormal[3];
    std::int32_t bone[4];
    float weight[4];
    float center[3], r0[3], r1[3]; // SDEF
    float unused;                  // keeps edgeScale at 96
    float edgeScale;
    std::uint32_t material;
    std::uint32_t kind; // 1 BDEF1, 2 BDEF2, 3 BDEF4, 4 SDEF; + 0x100: has an outline
};
struct SkinningInput {
    UINT vertexCount = 0, boneCount = 0, materialCount = 0;
    const SkinVertex* vertices = nullptr;
    std::uint64_t vertexRevision = 0; // uploaded again when it changes (0: always)
    // Per vertex what morphs move: position, uv, then the additional uvs.
    const float* moving = nullptr;
    UINT movingFloats = 5;
    std::uint64_t movingRevision = 0;
    // boneCount + 1 bones of 16 floats: the matrix rows' xyz, w = its rotation as a
    // quaternion.  The last one stands for bones the model does not have.
    const float* bones = nullptr;
    const std::uint32_t* materials = nullptr; // edge size (float), packed edge colour
    float edgeDistance = 0;
    bool smoothOutline = false; // the outline follows smoothNormal instead of normal
    bool keepEdgeColor = false; // colour every vertex like the first one already is
    std::function<bool(void* main, void* edge)> cpu; // the same result from the CPU
};
// `main` holds position, normal, uv and the additional uvs, `edge` position and
// colour.  False: not done, the CPU has to fill the buffers (non-emulated devices,
// errors, or while something reads the CPU copies every frame).
bool SkinVertices(IDirect3DDevice9* device, IDirect3DVertexBuffer9* main, IDirect3DVertexBuffer9* edge,
                  const SkinningInput& input);

// nullptr ends the native pass.  Returns false for non-emulated devices.
bool SetNativePass(IDirect3DDevice9* device, NativePass* pass);

// Pre-tessellation of a mesh: a compute shader subdivides its triangles
// whenever the vertices change, and every triangle-list draw using `indices`
// with `mainVertices` or `edgeVertices` in stream 0 draws the result instead
// (effects, shadow and edge passes alike; CPU reads of the buffers still see the
// originals).  `mainVertices` hold a float3 position at 0 and normal at 12;
// `edgeVertices` (optional) a float3 position at 0 that follows the same
// surface.  Each range of indices is split `factor` (1..8) times per edge,
// bent along the normals when `pnTriangles`.  All factors 1 turns it off.
struct PreTessellationRange {
    UINT startIndex = 0;
    UINT indexCount = 0;
    UINT factor = 1;
};
bool SetPreTessellation(IDirect3DDevice9* device, IDirect3DIndexBuffer9* indices,
                        IDirect3DVertexBuffer9* mainVertices, IDirect3DVertexBuffer9* edgeVertices,
                        UINT vertexCount, const PreTessellationRange* ranges, std::size_t count,
                        bool pnTriangles);

// Compute work of a native effect pass (ComputeShader = compile cs_5_0 ...),
// run between draws: pending uploads / mip rebuilds happen first, `record`
// issues Context::Dispatch (it also gets the pixel stage's D3D9 bindings), then the `written` textures count as GPU-written
// and the device re-applies its targets and textures at the next draw.
bool RunCompute(IDirect3DDevice9* device, const char* label, IDirect3DBaseTexture9* const* written,
                std::size_t count,
                const std::function<bool(rhi::Context&, const rhi::HostSlots&)>& record);

// Makes a render-target texture writable by compute shaders.  This may
// replace its GPU texture (GetRhiTexture changes; TextureGeneration() moves
// on so holders of rhi::Texture pointers re-resolve them).  False when the
// texture cannot be written (not a render target, multisampled, format).
bool EnableUnorderedAccess(IDirect3DBaseTexture9* texture);
std::uint64_t TextureGeneration();

// The back buffer as linear RGBA floats (sRGB decoded; above 1.0 where the
// HDR / 10-bit back buffer holds it), for EXR capture.
bool CaptureBackBuffer(IDirect3DDevice9* device, std::vector<float>* rgba, std::uint32_t* width,
                       std::uint32_t* height);

// Called once when the DX11 / DX12 device behind an emulated D3D9 device is
// removed (TDR, driver crash or update): `report` is the removal reason with
// the backend's diagnostics.  Drawing continues but shows nothing; the work
// can still be saved.
using DeviceLostHandler = void (*)(const char* report);
void SetDeviceLostHandler(DeviceLostHandler handler);

// GPU timing per effect pass (File > Render settings > GPU time per pass).
// D3D9 shaders get their pass name from the effect that created them.
void RegisterShaderLabel(IDirect3DDevice9* device, const DWORD* function, const char* label);
bool SetGpuTimingEnabled(IDirect3DDevice9* device, bool enabled);
// Sections of the newest measured frame (false: nothing new yet / not emulated).
bool GetGpuTimings(IDirect3DDevice9* device, std::vector<rhi::GpuTiming>* out);

} // namespace mikudancestudio::d3d9rhi

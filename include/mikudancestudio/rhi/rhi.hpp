// ===========================================================================
// MikuDanceStudio RHI - thin render hardware interface for DX11 / DX12
// ===========================================================================
// Not part of the original MikuMikuDance binary.  The RHI is the target the
// Direct3D 9 renderer is ported onto, one feature at a time (see
// docs/DX11_DX12_PORTING.md).  Its vocabulary deliberately mirrors D3D9:
//
//   * shader constants are float4 "c registers" (c0..c255 per stage), so
//     MME/fx_2_0 parameters and the fixed-function emulation can keep their
//     register-based layouts; each backend uploads them as one cbuffer at b0;
//   * textures and samplers are bound per stage slot (s0..s15 pixel,
//     s0..s3 vertex) just like SetTexture / SetSamplerState;
//   * blend / raster / depth states use D3D9 enum meanings and are turned into
//     cached state objects (D3D11) or pipeline state objects (D3D12).
//
// Everything is immediate-mode on one context, like IDirect3DDevice9.
// ===========================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <Windows.h>
#include <unknwn.h>

namespace mikudancestudio::rhi {

enum class Backend : int { D3D11 = 0, D3D12 = 1 };

enum class Format : int {
    Unknown = 0,
    RGBA8_UNorm,
    BGRA8_UNorm,
    RGBA8_UInt,
    R32_Float,
    RG32_Float,
    RGB32_Float,
    RGBA32_Float,
    RGBA16_Float,
    D24_UNorm_S8_UInt,
    D32_Float,
    R16_UInt,
    R32_UInt,
    R8_UNorm,
    RG16_Float,
    D16_UNorm,
    BC1_UNorm, // DXT1
    BC2_UNorm, // DXT2/3
    BC3_UNorm, // DXT4/5
    // vertex-only formats (D3DDECLTYPE equivalents)
    RG16_SInt,
    RGBA16_SInt,
    RG16_SNorm,
    RGBA16_SNorm,
    RG16_UNorm,
    RGBA16_UNorm,
    // texture formats added for MME render targets (appended: values are
    // part of on-disk cache keys only through their DXGI equivalents)
    R16_Float,
    R16_UNorm,
    RGB10A2_UNorm,
    // typed buffers
    R32_SInt,
    RG32_UInt,
    RG32_SInt,
    RGBA32_UInt,
    RGBA32_SInt,
};

std::uint32_t FormatSize(Format format); // bytes per texel (per 4x4 block for BC), 0 for Unknown
bool IsBlockCompressed(Format format);
std::uint32_t RowPitch(Format format, std::uint32_t width);  // tightly packed bytes per row
std::uint32_t RowCount(Format format, std::uint32_t height); // rows (block rows for BC)

enum BindFlags : std::uint32_t {
    BindVertex = 1u << 0,
    BindIndex = 1u << 1,
    BindShaderResource = 1u << 2,
    BindRenderTarget = 1u << 3,
    BindDepthStencil = 1u << 4,
    // Writable from compute shaders (RWTexture2D).  Plain 2D, single-sample
    // textures only; the backend drops the flag (Desc() shows it) when the
    // format has no typed UAV store on the device.
    BindUnorderedAccess = 1u << 5,
    // Buffers: stream-output target of a geometry shader (D3D11 / D3D12).
    BindStreamOutput = 1u << 6,
    // Buffers: thread-group counts of Context::Dispatch (DispatchIndirect).
    // Raw buffers only (no structureStride, no format).
    BindIndirectArgs = 1u << 7,
};

// Hidden counter of a structured buffer's writable view: Append for
// AppendStructuredBuffer / ConsumeStructuredBuffer, Counter for
// RWStructuredBuffer::IncrementCounter / DecrementCounter.
enum class BufferCounter : int { None = 0, Append, Counter };

enum class Usage : int {
    Default = 0, // GPU resident, updated with UpdateBuffer through a copy
    Dynamic,     // rewritten often from the CPU (renamed every update)
    Immutable,   // initial data only
};

struct BufferDesc {
    std::size_t size = 0;
    std::uint32_t bindFlags = 0;
    Usage usage = Usage::Default;
    // Shader views (BindShaderResource / BindUnorderedAccess, Usage::Default):
    // structureStride > 0 makes a StructuredBuffer of size / stride elements,
    // otherwise the views are raw (ByteAddressBuffer, size a multiple of 4).
    std::uint32_t structureStride = 0;
    Format format = Format::Unknown; // typed views (Buffer<T> / RWBuffer<T>)
    BufferCounter counter = BufferCounter::None; // structured buffers only
};

// Cube: six square faces (slice = D3DCUBEMAP_FACES order +X -X +Y -Y +Z -Z).
// Volume: `depth` slices, sampled with Texture3D.
// BindUnorderedAccess views: Tex2D -> RWTexture2D, Cube -> RWTexture2DArray
// (6 slices), Volume -> RWTexture3D.
enum class TextureKind : int { Tex2D = 0, Cube = 1, Volume = 2 };

struct TextureDesc {
    TextureKind kind = TextureKind::Tex2D;
    std::uint32_t depth = 1; // Volume only
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t mipLevels = 1;
    Format format = Format::RGBA8_UNorm;
    std::uint32_t bindFlags = BindShaderResource;
    std::uint32_t sampleCount = 1;
};

enum class ShaderStage : int { Vertex = 0, Pixel = 1, Geometry = 2, Hull = 3, Domain = 4, Compute = 5 };
// Graphics stages (per-stage constants / textures); compute has its own
// bindings in ComputeDispatch.
constexpr int kShaderStageCount = 5;
// float4 registers per stage: c0..c255 (float), c256..c271 (int4 i0..i15),
// c272..c275 (bool b0..b15 packed 4 per register), c276..c287 reserved for
// the D3D9 emulation (viewport half-pixel offset, alpha test, ...).
constexpr std::uint32_t kMaxConstantRegisters = 304;
constexpr std::uint32_t kMaxPixelTextures = 32; // SRV slots (textures / buffers)
constexpr std::uint32_t kMaxSamplers = 16;      // D3D's limit
constexpr std::uint32_t kHostTextureSlots = 16; // the D3D9 host's sampler stages
constexpr std::uint32_t kMaxVertexTextures = 4;
// Texture / sampler slots per stage (vertex: D3D9's 4 vertex textures).
constexpr std::uint32_t MaxStageTextures(ShaderStage stage) {
    return stage == ShaderStage::Vertex ? kMaxVertexTextures : kMaxPixelTextures;
}
constexpr std::uint32_t kMaxRenderTargets = 4;
constexpr std::uint32_t kMaxVertexStreams = 11; // D3D9's 4 streams + zero + 6 derived
constexpr std::uint32_t kZeroVertexStream = 4;  // stride-0 zeros for inputs a layout lacks
constexpr std::uint32_t kDerivedStream = 5;     // first of the derived vertex attributes
constexpr std::uint32_t kDerivedStreamCount = 6;

// ---- fixed-function state, D3D9 meanings -----------------------------------
enum class Blend : int {
    Zero = 1, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DestAlpha, InvDestAlpha,
    DestColor, InvDestColor, SrcAlphaSat, BlendFactor = 14, InvBlendFactor,
};
enum class BlendOp : int { Add = 1, Subtract, RevSubtract, Min, Max };
enum class Cull : int { None = 1, Clockwise = 2, CounterClockwise = 3 }; // D3DCULL
enum class Fill : int { Point = 1, Wireframe = 2, Solid = 3 };            // D3DFILLMODE
enum class Compare : int {
    Never = 1, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always,
};
enum class StencilOp : int { Keep = 1, Zero, Replace, IncrSat, DecrSat, Invert, Incr, Decr };
enum class Topology : int {
    PointList = 1, LineList, LineStrip, TriangleList, TriangleStrip,
    PatchList3, // 3-control-point patches (tessellation: hull + domain shaders)
    TriangleListAdj, // 6 indices per triangle (geometry shaders: triangleadj)
};
enum class Filter : int { Point = 1, Linear = 2, Anisotropic = 3 };
enum class Address : int { Wrap = 1, Mirror, Clamp, Border, MirrorOnce };

struct BlendState {
    bool enable = false;
    Blend src = Blend::One, dst = Blend::Zero;
    BlendOp op = BlendOp::Add;
    bool separateAlpha = false;
    Blend srcAlpha = Blend::One, dstAlpha = Blend::Zero;
    BlendOp opAlpha = BlendOp::Add;
    std::uint8_t writeMask = 0x0F; // D3DCOLORWRITEENABLE_*
};

struct RasterState {
    Cull cull = Cull::CounterClockwise; // D3D9 default
    Fill fill = Fill::Solid;
    std::int32_t depthBias = 0; // integer units (D3D9 float bias is converted by the caller)
    float slopeScaledDepthBias = 0.0f;
    bool scissor = false;
    bool multisample = true;
};

struct DepthStencilState {
    bool depthEnable = true;
    bool depthWrite = true;
    Compare depthFunc = Compare::LessEqual; // D3D9 default
    bool stencilEnable = false;
    std::uint8_t stencilReadMask = 0xFF;
    std::uint8_t stencilWriteMask = 0xFF;
    Compare stencilFunc = Compare::Always;
    StencilOp stencilFail = StencilOp::Keep;
    StencilOp stencilDepthFail = StencilOp::Keep;
    StencilOp stencilPass = StencilOp::Keep;
};

struct SamplerDesc {
    Filter minFilter = Filter::Point, magFilter = Filter::Point, mipFilter = Filter::Point;
    bool mipmaps = false; // D3DTEXF_NONE when false
    Address addressU = Address::Wrap, addressV = Address::Wrap, addressW = Address::Wrap;
    std::uint32_t maxAnisotropy = 1;
    float mipLodBias = 0.0f;
    float borderColor[4] = {0, 0, 0, 0};
    // SamplerComparisonState (SM4+ shadow maps); comparison is ignored unless set.
    bool comparisonEnable = false;
    Compare comparison = Compare::LessEqual;
};

struct VertexElement {
    const char* semantic = "POSITION";
    std::uint32_t semanticIndex = 0;
    Format format = Format::RGB32_Float;
    std::uint32_t offset = 0;
    std::uint32_t stream = 0;
    std::uint32_t instanceStep = 0; // 0: per vertex; n: per instance, advancing every n instances
};

class Shader;

constexpr std::uint32_t kMaxStreamOutputs = 4; // streams and buffer slots
constexpr std::uint32_t kMaxViewports = 8;

// One stream-output element (D3D11_SO_DECLARATION_ENTRY): component range of
// an output of `stream`, written to buffer `slot`.
// semantic == nullptr writes a gap of componentCount floats.
struct StreamOutputElement {
    const char* semantic = nullptr;
    std::uint32_t semanticIndex = 0;
    std::uint8_t startComponent = 0;
    std::uint8_t componentCount = 4;
    std::uint8_t stream = 0;
    std::uint8_t slot = 0;
};

struct PipelineDesc {
    Shader* vertexShader = nullptr;
    Shader* pixelShader = nullptr;
    Shader* geometryShader = nullptr; // optional (SM4+)
    Shader* hullShader = nullptr;     // optional (SM5+), with domainShader and PatchList3
    Shader* domainShader = nullptr;
    std::vector<VertexElement> inputLayout;
    BlendState blend;
    RasterState raster;
    DepthStencilState depthStencil;
    Topology topology = Topology::TriangleList;
    std::uint32_t patchControlPoints = 3; // with Topology::PatchList3: 1..32
    Format renderTargetFormats[kMaxRenderTargets] = {Format::RGBA8_UNorm};
    std::uint32_t renderTargetCount = 1;
    Format depthStencilFormat = Format::D24_UNorm_S8_UInt;
    std::uint32_t sampleCount = 1;
    // Stream output of the geometry shader (or vertex / domain shader when
    // there is none) into the buffer of Context::SetStreamOutput.  Without a
    // pixel shader nothing is rasterized.
    std::vector<StreamOutputElement> streamOutput;
    std::uint32_t streamOutputStrides[kMaxStreamOutputs] = {}; // bytes per vertex of each slot
    std::uint32_t rasterizedStream = 0; // the stream that reaches the pixel shader
};

struct Viewport {
    float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1;
};

struct GpuTiming {
    std::string label;
    double milliseconds = 0;
};

struct Float4 {
    float x, y, z, w;
};

// ---- objects --------------------------------------------------------------
class Buffer {
public:
    virtual ~Buffer() = default;
    virtual const BufferDesc& Desc() const = 0;
};

class Texture {
public:
    virtual ~Texture() = default;
    virtual const TextureDesc& Desc() const = 0;
};

class Shader {
public:
    virtual ~Shader() = default;
    virtual ShaderStage Stage() const = 0;
    virtual const std::vector<std::uint8_t>& Bytecode() const = 0;
};

class Pipeline {
public:
    virtual ~Pipeline() = default;
    virtual const PipelineDesc& Desc() const = 0;
};

class SwapChain {
public:
    virtual ~SwapChain() = default;
    virtual Texture* BackBuffer() = 0; // valid until the next Present/Resize
    virtual void Present(std::uint32_t syncInterval) = 0;
    virtual bool Resize(std::uint32_t width, std::uint32_t height) = 0;
    // HDR: present an RGBA16_Float swap chain as scRGB (linear, 1.0 = 80 nits).
    virtual bool SetColorSpaceScRgb() { return false; }
    // Peak luminance (nits) of the monitor showing the window, 0 when unknown.
    virtual float MaxLuminance() { return 0.0f; }
    // The last Present reported that the GPU was removed / reset (TDR).
    virtual bool Lost() const { return false; }
};

// One render-target view: a cube face (slice) and/or a mip level.
struct RenderTargetRef {
    Texture* texture = nullptr;
    std::uint32_t slice = 0;
    std::uint32_t mip = 0;
};

constexpr std::uint32_t kMaxComputeUavs = 8;

// One compute shader run (Context::Dispatch): b0 constants, t0..t31,
// s0..s15, u0..u7 (RWTexture2D: a texture with BindUnorderedAccess + mip).
struct ComputeDispatch {
    Shader* shader = nullptr; // ShaderStage::Compute
    const Float4* constants = nullptr;
    std::uint32_t constantCount = 0; // float4 registers
    Texture* textures[kMaxPixelTextures] = {};
    Buffer* buffers[kMaxPixelTextures] = {}; // StructuredBuffer / ByteAddressBuffer at tN (instead of textures[N])
    SamplerDesc samplers[kMaxSamplers];
    Texture* uavs[kMaxComputeUavs] = {};
    std::uint32_t uavMips[kMaxComputeUavs] = {};
    Buffer* uavBuffers[kMaxComputeUavs] = {}; // RWStructuredBuffer / RWByteAddressBuffer at uN
    std::uint32_t groups[3] = {1, 1, 1};
    // Group counts read from the buffer (BindIndirectArgs) instead of `groups`.
    // It must not also be bound to this dispatch.
    Buffer* indirectArgs = nullptr;
    std::uint32_t indirectOffset = 0;
    std::uint32_t iterations = 1;   // runs back to back; each sees the last one's writes
    std::uint32_t resetCounters = 0; // bit N: the counter of uavBuffers[N] starts at 0
};

// Writable resources of the graphics stages (RW declarations in vertex ...
// pixel shaders). u0 belongs to render target 0: slots start above the bound
// color targets.
struct GraphicsUavs {
    Texture* textures[kMaxComputeUavs] = {};
    std::uint32_t mips[kMaxComputeUavs] = {};
    Buffer* buffers[kMaxComputeUavs] = {};
};

// Changes to the draws of one effect pass (until the next SetPipeline).
struct DrawOverride {
    // Every draw call becomes a non-indexed indirect draw: 4 uints {vertices,
    // instances, start vertex, start instance} at `indirectOffset`.
    Buffer* indirectArgs = nullptr;
    std::uint32_t indirectOffset = 0;
    // Every draw call draws what stream output captured into this buffer
    // (BindVertex | BindStreamOutput), bound as vertex buffer 0.
    Buffer* capturedVertices = nullptr;
    std::uint32_t capturedStride = 0;
    // SV_ViewportArrayIndex: x, y, width, height as fractions of the viewport.
    std::uint32_t viewportCount = 0;
    float viewports[kMaxViewports][4] = {};
    // SV_RenderTargetArrayIndex: all six faces of a cube render target (with a
    // depth buffer of its own) replace the bound targets.
    Texture* layeredTarget = nullptr;
    std::uint32_t layeredMip = 0;
};

// What the host has bound to the pixel stage's slots. Compute shaders read it
// for `register(tN)` / `register(sN)` declarations the effect leaves to the host.
struct HostSlots {
    Texture* textures[kHostTextureSlots] = {};
    SamplerDesc samplers[kHostTextureSlots];
};

class Context {
public:
    virtual ~Context() = default;

    // Like SetRenderTargets, but each colour target may name a cube face and
    // a mip level (D3D9 GetCubeMapSurface / GetSurfaceLevel(n) targets).
    virtual void SetRenderTargetRefs(const RenderTargetRef* colors, std::uint32_t count,
                                     Texture* depthStencil) = 0;
    virtual void ClearColorRef(const RenderTargetRef& target, const float rgba[4]) = 0;
    // Uploads a region of one mip of one cube face; for a volume the whole
    // depth of the mip is written and `slicePitch` separates its slices.
    virtual void UpdateTextureSlice(Texture* texture, std::uint32_t slice, std::uint32_t mip,
                                    const RECT* rect, const void* data, std::uint32_t rowPitch,
                                    std::uint32_t slicePitch) = 0;
    // Rebuilds mips 1..n of every face from mip 0 (D3DUSAGE_AUTOGENMIPMAP /
    // GenerateMipSubLevels).  Clobbers pipeline, targets and bindings.
    virtual void GenerateMips(Texture* texture) = 0;

    virtual void SetRenderTargets(Texture* const* colors, std::uint32_t count,
                                  Texture* depthStencil) = 0;
    virtual void ClearColor(Texture* target, const float rgba[4]) = 0;
    virtual void ClearDepthStencil(Texture* target, float depth, std::uint8_t stencil) = 0;
    virtual void SetViewport(const Viewport& viewport) = 0;
    virtual void SetScissor(const RECT& rect) = 0;

    virtual void SetPipeline(Pipeline* pipeline) = 0;
    virtual void SetBlendFactor(const float rgba[4]) = 0;
    virtual void SetStencilRef(std::uint32_t ref) = 0;
    virtual void SetVertexBuffer(std::uint32_t stream, Buffer* buffer, std::uint32_t stride,
                                 std::uint32_t offset) = 0;
    virtual void SetIndexBuffer(Buffer* buffer, Format format, std::uint32_t offset) = 0;

    // D3D9 SetVertexShaderConstantF / SetPixelShaderConstantF.
    virtual void SetConstants(ShaderStage stage, std::uint32_t startRegister, const Float4* data,
                              std::uint32_t count) = 0;
    virtual void SetTexture(ShaderStage stage, std::uint32_t slot, Texture* texture) = 0;
    virtual void SetSampler(ShaderStage stage, std::uint32_t slot, const SamplerDesc& desc) = 0;
    // StructuredBuffer / ByteAddressBuffer at tN of a graphics stage (a buffer
    // with BindShaderResource); replaces the texture of that slot.
    virtual void SetShaderBuffer(ShaderStage /*stage*/, std::uint32_t /*slot*/, Buffer* /*buffer*/) {}
    // Geometry-shader stream output into `buffer` (BindStreamOutput) for the
    // next draws: from byte 0, or `append` after what earlier draws wrote
    // since the last reset.  nullptr stops.  Only pipelines with a
    // stream-output declaration write.
    void SetStreamOutput(Buffer* buffer, bool append) { SetStreamOutputs(&buffer, 1, append); }
    virtual void SetStreamOutputs(Buffer* const* /*buffers*/, std::uint32_t /*count*/, bool /*append*/) {}
    virtual void SetDrawOverride(const DrawOverride& /*draw*/) {}
    // Colour 0 and depth 1 of a DrawOverride::layeredTarget.
    virtual void ClearLayeredTarget(Texture* /*target*/, std::uint32_t /*mip*/) {}

    // Rewrites the whole buffer (Dynamic: renamed, Default: copied).
    virtual void UpdateBuffer(Buffer* buffer, const void* data, std::size_t size) = 0;
    // Rewrites bytes [offset, offset + size) of a Default buffer and keeps the
    // rest.  Dynamic buffers are always replaced whole: use UpdateBuffer.
    virtual void UpdateBufferRange(Buffer* buffer, std::size_t offset, const void* data,
                                   std::size_t size) = 0;
    // Uploads a region of one mip level.  `rect` == nullptr means the whole
    // mip; for BC formats the rect must be 4-aligned or the whole level.  `rowPitch` is the
    // source pitch in bytes (0 = tightly packed).
    virtual void UpdateTexture(Texture* texture, std::uint32_t mip, const RECT* rect,
                               const void* data, std::uint32_t rowPitch) = 0;
    // Copies all of `source` into `destination` (same size and format); an
    // MSAA source is resolved into a single-sample destination.
    virtual void CopyTexture(Texture* destination, Texture* source) = 0;
    // Copies one subresource (array slice / cube face and mip) of the same
    // size and format; an MSAA source is resolved.
    virtual void CopyTextureSubresource(Texture* destination, std::uint32_t destSlice,
                                        std::uint32_t destMip, Texture* source,
                                        std::uint32_t sourceSlice, std::uint32_t sourceMip) = 0;

    virtual void Draw(std::uint32_t vertexCount, std::uint32_t startVertex) = 0;
    virtual void DrawIndexed(std::uint32_t indexCount, std::uint32_t startIndex,
                             std::int32_t baseVertex) = 0;
    // Instanced draw (D3D9 SetStreamSourceFreq instancing).
    virtual void DrawIndexedInstanced(std::uint32_t indexCount, std::uint32_t instanceCount,
                                      std::uint32_t startIndex, std::int32_t baseVertex) = 0;

    // Runs a compute shader (SM5 cs_5_0 / SM6 cs_6_x on D3D12).  Graphics
    // bindings may be clobbered (D3D11 unbinds render targets that become
    // UAVs): callers re-apply their targets and textures afterwards.
    virtual bool Dispatch(const ComputeDispatch& /*dispatch*/) { return false; }
    // For the draws that follow, until the next SetPipeline.
    virtual void SetGraphicsUavs(const GraphicsUavs& /*uavs*/) {}
    // Sets the hidden counter of a counter / append buffer to 0.
    virtual bool ResetCounter(Buffer* /*buffer*/) { return false; }
    // Copies the hidden counter of `source` (BufferDesc::counter) as a uint
    // into `target` at byte `offset`.
    virtual bool CopyCounter(Buffer* /*source*/, Buffer* /*target*/, std::uint32_t /*offset*/) {
        return false;
    }

    // GPU timing (timestamp queries): sections between BeginTiming and the
    // next BeginTiming / EndTiming, collected per frame (EndTimingFrame,
    // before Present).  Results arrive a few frames late via LatestTimings.
    virtual void SetTimingEnabled(bool) {}
    virtual void BeginTiming(const char* /*label*/) {}
    virtual void EndTiming() {}
    virtual void EndTimingFrame() {}
    // Sections of the newest completed frame; false when none is ready.
    virtual bool LatestTimings(std::vector<GpuTiming>* /*out*/) { return false; }
};

struct DeviceOptions {
    bool debugLayer = false;
    IUnknown* adapter = nullptr; // IDXGIAdapter to create the device on (nullptr: system default)
    IUnknown* sharedD3D12Device = nullptr; // reuse e.g. the D3D9On12 device
};

class Device {
public:
    virtual ~Device() = default;
    virtual Backend GetBackend() const = 0;
    virtual const char* Description() const = 0; // "D3D11 FL 11_0", ...
    // Why the GPU device was removed (TDR, driver update, ...) with whatever
    // the backend can tell (D3D12: DRED breadcrumbs / page fault); "" while the
    // device is fine.
    virtual std::string RemovedReason() { return std::string(); }
    // Highest shader model the device accepts, as 0xMm: 0x50 for D3D11,
    // 0x51..0x68 for D3D12.  DXIL (SM6) bytecode needs >= 0x60.
    virtual std::uint32_t MaxShaderModel() const = 0;
    // Largest MSAA sample count (1, 2, 4, 8, ...) usable for render targets
    // or depth buffers of `format`; 1 when multisampling is unsupported.
    virtual std::uint32_t MaxSampleCount(Format format) const = 0;

    virtual std::unique_ptr<Buffer> CreateBuffer(const BufferDesc& desc,
                                                 const void* initialData) = 0;
    // `initialData` holds mip 0 only, tightly packed rows unless rowPitch != 0.
    virtual std::unique_ptr<Texture> CreateTexture(const TextureDesc& desc,
                                                   const void* initialData,
                                                   std::uint32_t rowPitch) = 0;
    virtual std::unique_ptr<Shader> CreateShader(ShaderStage stage, const void* bytecode,
                                                 std::size_t size) = 0;
    virtual std::unique_ptr<Pipeline> CreatePipeline(const PipelineDesc& desc) = 0;
    virtual std::unique_ptr<SwapChain> CreateSwapChain(HWND hwnd, std::uint32_t width,
                                                       std::uint32_t height,
                                                       Format format) = 0;

    virtual Context& ImmediateContext() = 0;

    // Submits pending work (D3D12) - D3D11 flushes.  Called by Present too.
    virtual void Flush() = 0;
    // Blocks until the GPU is idle.
    virtual void WaitIdle() = 0;
    // Synchronous copy of mip 0 into `out` (tightly packed rows), for
    // AVI capture and tests.
    virtual bool ReadTexture(Texture* texture, std::vector<std::uint8_t>* out) = 0;
    // The contents of a default-usage buffer.  Waits for the GPU.
    virtual bool ReadBuffer(Buffer* buffer, std::vector<std::uint8_t>* out) = 0;
};

// Returns nullptr and fills `error` when the backend is unavailable.
std::unique_ptr<Device> CreateDevice(Backend backend, const DeviceOptions& options,
                                     std::string* error);

// ---- shader compilation ------------------------------------------------------
// Targets "vs_6_0".."ps_6_8" (any *_6_*) are compiled with DXC
// (dxcompiler.dll + dxil.dll next to the EXE, see docs/DX11_DX12_PORTING.md)
// into signed DXIL that only the D3D12 backend can use.  All other targets go
// through d3dcompiler_47.dll (FXC) into DXBC.
struct ShaderDefine {
    std::string name;
    std::string value;
};

struct ShaderCompileRequest {
    const char* source = nullptr;
    std::size_t length = 0;
    const char* sourceName = "shader"; // file path: #include resolves relative to it
    const char* entryPoint = "main";
    const char* target = "ps_5_0";
    bool legacySyntax = false;     // FXC: D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY
    bool rowMajorMatrices = false; // -Zpr / D3DCOMPILE_PACK_MATRIX_ROW_MAJOR
    int hlslVersion = 0;           // DXC -HV (2016/2017/2018/2021); 0 = DXC default
    std::vector<ShaderDefine> defines;
};

struct ShaderCompileResult {
    std::vector<std::uint8_t> bytecode;
    std::string messages; // warnings or errors
    bool dxil = false;
};

bool IsShaderModel6Target(const char* target);
bool IsDxilBytecode(const void* bytecode, std::size_t size);
bool DxcAvailable(std::string* error); // loads dxcompiler.dll on first use

bool CompileShaderEx(const ShaderCompileRequest& request, ShaderCompileResult* result);

// Runs only the preprocessor (#include/#define).  `useDxc` selects DXC's
// preprocessor (SM6 effects) instead of D3DPreprocess.
bool PreprocessShader(const char* source, std::size_t length, const char* sourceName,
                      const std::vector<ShaderDefine>& defines, bool useDxc,
                      std::string* output, std::string* errors);

// D3DCompile through d3dcompiler_47.dll (loaded on first use).
// `target` like "vs_5_0" / "ps_5_0".  `legacySyntax` enables
// D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY so SM2/SM3-era HLSL
// (tex2D, sampler without SamplerState, ...) compiles to SM5.
bool CompileShader(const char* source, std::size_t length, const char* sourceName,
                   const char* entryPoint, const char* target, bool legacySyntax,
                   std::vector<std::uint8_t>* bytecode, std::string* errors);

// Diagnostics: always sent to OutputDebugString; also printed to stderr when
// MIKUDANCESTUDIO_RHI_DEBUG=1 (or MIKUDANCESTUDIO_RHI_LOG=1) is set.
void DebugLog(const std::string& message);

} // namespace mikudancestudio::rhi

// ===========================================================================
// MikuDanceStudio RHI - Direct3D 12 backend
// ===========================================================================
// Emulates the immediate D3D9/D3D11-style context on top of D3D12:
//
//   * one direct command list, kFrameCount frames in flight, a per-frame
//     upload ring for constants / dynamic buffers / texture uploads;
//   * fixed root signature:
//       0  root CBV b0 (vertex)     - D3D9 c registers of the vertex stage
//       1  root CBV b0 (pixel)      - D3D9 c registers of the pixel stage
//       2  SRV table  t0..t15 (pixel)      3  sampler table s0..s15 (pixel)
//       4  SRV table  t0..t3  (vertex)     5  sampler table s0..s3  (vertex)
//   * pipeline state objects are built lazily per render-target format
//     combination, so a Pipeline behaves like D3D9 state that works with
//     whatever targets are bound;
//   * resource states are tracked per resource and transitioned at draw.
//
// D3D12 entry points are resolved at runtime so the EXE still loads on
// systems without d3d12.dll.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <unordered_map>

#include "rhi_cache.hpp"
#include "rhi_dxgi.hpp"

namespace mikudancestudio::rhi {
namespace {

using Microsoft::WRL::ComPtr;
using namespace detail;

constexpr std::uint32_t kFrameCount = 2;

// Texture dimension a shader declares for an SRV slot. An empty slot must be
// filled with a null descriptor of the same dimension: D3D12 leaves a
// mismatched null view undefined (unlike D3D11's null binding).
enum SrvKind : std::uint8_t { kSrv2D = 0, kSrvCube = 1, kSrv3D = 2, kSrvKindCount = 3 };
constexpr std::uint32_t kSrvSlots = 32;

// Root signature: 0 VS CBV, 1 PS CBV, 2 PS SRVs, 3 PS samplers, 4 VS SRVs,
// 5 VS samplers, then CBV / SRVs / samplers for GS (6..8), HS (9..11), DS (12..14).
constexpr UINT kRootUavTable = 15; // writable resources of the graphics stages
constexpr UINT kRootParameterCount = 16;
UINT RootCbv(int stage) {
    return stage == 0 ? 0 : stage == 1 ? 1 : 6 + 3 * (stage - 2);
}
UINT RootSrvTable(int stage) {
    return stage == 0 ? 4 : stage == 1 ? 2 : 7 + 3 * (stage - 2);
}
UINT RootSamplerTable(int stage) {
    return stage == 0 ? 5 : stage == 1 ? 3 : 8 + 3 * (stage - 2);
}

std::uint32_t ReadU32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// Reads SRV dimensions from a DXBC (RDEF chunk, FXC) or DXIL (PSV0 chunk,
// DXC) container. Slots that cannot be read stay 2D.
void ParseSrvKinds(const std::uint8_t* code, std::size_t size, std::uint8_t kinds[kSrvSlots]) {
    std::fill(kinds, kinds + kSrvSlots, kSrv2D);
    if (size < 32 || std::memcmp(code, "DXBC", 4) != 0)
        return;
    const std::uint32_t chunkCount = ReadU32(code + 28);
    for (std::uint32_t c = 0; c < chunkCount && 32 + c * 4 + 4 <= size; ++c) {
        const std::uint32_t off = ReadU32(code + 32 + c * 4);
        if (off + 8 > size)
            continue;
        const std::uint8_t* chunk = code + off + 8;
        const std::uint32_t chunkSize = ReadU32(code + off + 4);
        if (off + 8 + static_cast<std::size_t>(chunkSize) > size)
            continue;
        if (std::memcmp(code + off, "RDEF", 4) == 0 && chunkSize >= 28) {
            const std::uint32_t count = ReadU32(chunk + 8), first = ReadU32(chunk + 12);
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::size_t e = first + static_cast<std::size_t>(i) * 32;
                if (e + 32 > chunkSize)
                    break;
                const std::uint32_t type = ReadU32(chunk + e + 4);      // D3D_SHADER_INPUT_TYPE
                const std::uint32_t dim = ReadU32(chunk + e + 12);      // D3D_SRV_DIMENSION
                const std::uint32_t point = ReadU32(chunk + e + 20), n = ReadU32(chunk + e + 24);
                if (type != 2 /* D3D_SIT_TEXTURE */)
                    continue;
                const std::uint8_t kind = dim == 9 /* TEXTURECUBE */ ? kSrvCube
                                          : dim == 8 /* TEXTURE3D */ ? kSrv3D
                                                                     : kSrv2D;
                for (std::uint32_t k = point; k < point + n && k < kSrvSlots; ++k)
                    kinds[k] = kind;
            }
        } else if (std::memcmp(code + off, "PSV0", 4) == 0 && chunkSize >= 4) {
            const std::uint32_t runtimeSize = ReadU32(chunk);
            std::size_t p = 4 + static_cast<std::size_t>(runtimeSize);
            if (p + 4 > chunkSize)
                continue;
            const std::uint32_t count = ReadU32(chunk + p);
            p += 4;
            if (count == 0 || p + 4 > chunkSize)
                continue;
            const std::uint32_t stride = ReadU32(chunk + p);
            p += 4;
            if (stride < 24) // PSVResourceBindInfo1 carries the resource kind
                continue;
            for (std::uint32_t i = 0; i < count && p + stride <= chunkSize; ++i, p += stride) {
                const std::uint32_t type = ReadU32(chunk + p), space = ReadU32(chunk + p + 4);
                const std::uint32_t lower = ReadU32(chunk + p + 8), upper = ReadU32(chunk + p + 12);
                const std::uint32_t kind = ReadU32(chunk + p + 16); // DXIL ResourceKind
                if (type != 2 /* SRVTyped */ || space != 0)
                    continue;
                const std::uint8_t k = kind == 5 ? kSrvCube : kind == 4 ? kSrv3D : kSrv2D;
                for (std::uint32_t s = lower; s <= upper && s < kSrvSlots; ++s)
                    kinds[s] = k;
            }
        }
    }
}
constexpr std::uint64_t kUploadRingSize = 32ull << 20; // per frame
// Texture uploads beyond the ring use temporary buffers that live until the
// frame ends; loading many large textures between two frames is submitted in
// batches of this size so they do not all stay in memory at once.
constexpr std::uint64_t kMaxTemporaryUploads = 256ull << 20;
constexpr std::uint32_t kShaderVisibleDescriptors = 65536;
constexpr std::uint32_t kDescriptorsPerFrame = kShaderVisibleDescriptors / kFrameCount;
constexpr std::uint32_t kSamplerHeapSize = 2048;
constexpr std::uint32_t kConstantBytes = kMaxConstantRegisters * sizeof(Float4); // 4 KiB

using PFN_CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
using PFN_SerializeRootSignature = HRESULT(WINAPI*)(const D3D12_ROOT_SIGNATURE_DESC*,
                                                    D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**,
                                                    ID3DBlob**);
using PFN_GetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);

class D3D12Device;

// ---- CPU-only descriptor heap with a free list ------------------------------
class CpuDescriptorHeap {
public:
    bool Init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, std::uint32_t capacity) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = type;
        hd.NumDescriptors = capacity;
        if (FAILED(device->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap),
                                                reinterpret_cast<void**>(heap_.GetAddressOf()))))
            return false;
        increment_ = device->GetDescriptorHandleIncrementSize(type);
        start_ = heap_->GetCPUDescriptorHandleForHeapStart();
        capacity_ = capacity;
        return true;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE Allocate() {
        std::uint32_t index;
        if (!free_.empty()) {
            index = free_.back();
            free_.pop_back();
        } else if (next_ < capacity_) {
            index = next_++;
        } else {
            return {0};
        }
        return {start_.ptr + static_cast<SIZE_T>(index) * increment_};
    }
    void Free(D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        if (handle.ptr == 0)
            return;
        free_.push_back(static_cast<std::uint32_t>((handle.ptr - start_.ptr) / increment_));
    }

private:
    ComPtr<ID3D12DescriptorHeap> heap_;
    D3D12_CPU_DESCRIPTOR_HANDLE start_{0};
    std::uint32_t increment_ = 0;
    std::uint32_t capacity_ = 0;
    std::uint32_t next_ = 0;
    std::vector<std::uint32_t> free_;
};

struct UploadAllocation {
    void* cpu = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
    ID3D12Resource* resource = nullptr;
    std::uint64_t offset = 0;
};

class D3D12Buffer final : public Buffer {
public:
    D3D12Device* owner = nullptr;
    BufferDesc desc;
    ComPtr<ID3D12Resource> resource; // Default/Immutable only
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    // Dynamic buffers live in the upload ring; the CPU copy re-uploads them
    // when they are used in a later frame than their last update.
    std::vector<std::uint8_t> shadow;
    D3D12_GPU_VIRTUAL_ADDRESS dynamicAddress = 0;
    std::uint64_t dynamicSerial = ~0ull;
    D3D12_CPU_DESCRIPTOR_HANDLE srv{0}, uav{0}; // structured / raw views
    std::uint64_t filledSizeOffset = 0;         // stream output: UINT64 counter after the data
    ComPtr<ID3D12Resource> counter;             // BufferDesc::counter
    D3D12_RESOURCE_STATES counterState = D3D12_RESOURCE_STATE_COMMON;
    ~D3D12Buffer() override;
    const BufferDesc& Desc() const override { return desc; }
};

class D3D12Texture final : public Texture {
public:
    D3D12Device* owner = nullptr;
    TextureDesc desc;
    ComPtr<ID3D12Resource> resource;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_CPU_DESCRIPTOR_HANDLE srv{0}, rtv{0}, dsv{0};
    // Extra render-target views of cube faces / mips, (slice << 8) | mip.
    std::map<std::uint32_t, D3D12_CPU_DESCRIPTOR_HANDLE> subRtvs;
    std::map<std::uint32_t, D3D12_CPU_DESCRIPTOR_HANDLE> uavs; // per mip (compute)
    bool ownsDescriptors = true;
    ~D3D12Texture() override;
    const TextureDesc& Desc() const override { return desc; }
};

class D3D12Shader final : public Shader {
public:
    D3D12Device* owner = nullptr;
    ComPtr<ID3D12PipelineState> computePso; // ShaderStage::Compute, created on first use
    ~D3D12Shader() override;
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<std::uint8_t> bytecode;
    ShaderStage Stage() const override { return stage; }
    const std::vector<std::uint8_t>& Bytecode() const override { return bytecode; }
    std::uint8_t srvKinds[kSrvSlots] = {};
};

struct TargetKey {
    DXGI_FORMAT rtv[kMaxRenderTargets];
    std::uint32_t count;
    DXGI_FORMAT dsv;
    std::uint32_t samples;
};

class D3D12Pipeline final : public Pipeline {
public:
    D3D12Device* owner = nullptr;
    PipelineDesc desc;
    ~D3D12Pipeline() override;
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    std::unordered_map<std::uint64_t, ComPtr<ID3D12PipelineState>> variants;
    std::uint8_t srvKinds[kShaderStageCount][kSrvSlots] = {}; // per stage, from the shaders
    const PipelineDesc& Desc() const override { return desc; }
};

class D3D12SwapChain final : public SwapChain {
public:
    D3D12Device* owner = nullptr;
    ComPtr<IDXGISwapChain3> swapChain;
    D3D12Texture buffers[kFrameCount];
    ~D3D12SwapChain() override;
    Texture* BackBuffer() override {
        return &buffers[swapChain->GetCurrentBackBufferIndex()];
    }
    void Present(std::uint32_t syncInterval) override;
    bool Resize(std::uint32_t width, std::uint32_t height) override;
    bool Lost() const override { return lost; }
    bool lost = false;
    bool SetColorSpaceScRgb() override {
        return SUCCEEDED(swapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709));
    }
    float MaxLuminance() override {
        ComPtr<IDXGIOutput> output;
        ComPtr<IDXGIOutput6> output6;
        DXGI_OUTPUT_DESC1 desc{};
        if (FAILED(swapChain->GetContainingOutput(&output)) || FAILED(output.As(&output6)) ||
            FAILED(output6->GetDesc1(&desc)))
            return 0.0f;
        return desc.MaxLuminance;
    }
    bool AcquireBuffers();
    void ReleaseBuffers();
};

struct StageBindings {
    Float4 constants[kMaxConstantRegisters] = {};
    bool constantsDirty = true;
    D3D12_GPU_VIRTUAL_ADDRESS constantAddress = 0;
    D3D12Texture* textures[kMaxPixelTextures] = {};
    D3D12Buffer* buffers[kMaxPixelTextures] = {}; // StructuredBuffer / ByteAddressBuffer slots
    bool texturesDirty = true;
    D3D12_GPU_DESCRIPTOR_HANDLE textureTable{0};
    SamplerDesc samplers[kMaxPixelTextures];
    bool samplersDirty = true;
    D3D12_GPU_DESCRIPTOR_HANDLE samplerTable{0};
};

class D3D12Context final : public Context {
public:
    explicit D3D12Context(D3D12Device& device) : device_(device) {}

    void SetRenderTargets(Texture* const* colors, std::uint32_t count,
                          Texture* depthStencil) override;
    void SetRenderTargetRefs(const RenderTargetRef* colors, std::uint32_t count,
                             Texture* depthStencil) override;
    void ClearColorRef(const RenderTargetRef& target, const float rgba[4]) override;
    void UpdateTextureSlice(Texture* texture, std::uint32_t slice, std::uint32_t mip,
                            const RECT* rect, const void* data, std::uint32_t rowPitch,
                            std::uint32_t slicePitch) override;
    void GenerateMips(Texture* texture) override;
    void ClearColor(Texture* target, const float rgba[4]) override;
    void ClearDepthStencil(Texture* target, float depth, std::uint8_t stencil) override;
    void SetViewport(const Viewport& viewport) override;
    void SetScissor(const RECT& rect) override;
    void SetPipeline(Pipeline* pipeline) override;
    void SetBlendFactor(const float rgba[4]) override;
    void SetStencilRef(std::uint32_t ref) override;
    void SetVertexBuffer(std::uint32_t stream, Buffer* buffer, std::uint32_t stride,
                         std::uint32_t offset) override;
    void SetIndexBuffer(Buffer* buffer, Format format, std::uint32_t offset) override;
    void SetConstants(ShaderStage stage, std::uint32_t startRegister, const Float4* data,
                      std::uint32_t count) override;
    void SetTexture(ShaderStage stage, std::uint32_t slot, Texture* texture) override;
    void SetSampler(ShaderStage stage, std::uint32_t slot, const SamplerDesc& desc) override;
    void UpdateBuffer(Buffer* buffer, const void* data, std::size_t size) override;
    void UpdateBufferRange(Buffer* buffer, std::size_t offset, const void* data,
                           std::size_t size) override;
    void UpdateTexture(Texture* texture, std::uint32_t mip, const RECT* rect, const void* data,
                       std::uint32_t rowPitch) override;
    void CopyTexture(Texture* destination, Texture* source) override;
    void CopyTextureSubresource(Texture* destination, std::uint32_t destSlice,
                                std::uint32_t destMip, Texture* source, std::uint32_t sourceSlice,
                                std::uint32_t sourceMip) override;
    void DrawIndexedInstanced(std::uint32_t indexCount, std::uint32_t instanceCount,
                              std::uint32_t startIndex, std::int32_t baseVertex) override;
    void SetTimingEnabled(bool enabled) override { timingEnabled_ = enabled; }
    void BeginTiming(const char* label) override;
    void EndTiming() override;
    void EndTimingFrame() override;
    bool LatestTimings(std::vector<GpuTiming>* out) override;
    void Draw(std::uint32_t vertexCount, std::uint32_t startVertex) override;
    void DrawIndexed(std::uint32_t indexCount, std::uint32_t startIndex,
                     std::int32_t baseVertex) override;

    bool Dispatch(const ComputeDispatch& dispatch) override;
    bool CopyCounter(Buffer* source, Buffer* target, std::uint32_t offset) override;
    void SetGraphicsUavs(const GraphicsUavs& uavs) override;
    bool ResetCounter(Buffer* buffer) override;
    void SetShaderBuffer(ShaderStage stage, std::uint32_t slot, Buffer* buffer) override;
    void SetStreamOutputs(Buffer* const* buffers, std::uint32_t count, bool append) override;
    void SetDrawOverride(const DrawOverride& draw) override;
    void ClearLayeredTarget(Texture* target, std::uint32_t mip) override;

    // Called when a new command list starts: everything must be re-applied.
    void InvalidateAll();
    void Forget(D3D12Texture* texture);
    void Forget(D3D12Buffer* buffer);

private:
    bool PrepareDraw();
    // Bound as a colour target or the depth buffer: such a texture cannot be
    // read by the same draw (D3D11 unbinds it by itself, D3D12 does not).
    bool IsBoundTarget(const D3D12Texture* texture) const {
        if (texture == depth_)
            return true;
        for (std::uint32_t i = 0; i < colorCount_; ++i)
            if (texture == colors_[i])
                return true;
        return false;
    }

    D3D12Device& device_;
    D3D12Texture* colors_[kMaxRenderTargets] = {};
    std::uint32_t colorSlices_[kMaxRenderTargets] = {};
    std::uint32_t colorMips_[kMaxRenderTargets] = {};
    std::uint32_t colorCount_ = 0;
    D3D12Texture* depth_ = nullptr;
    bool targetsDirty_ = true;
    D3D12_VIEWPORT viewport_{};
    D3D12_RECT scissor_{};
    bool viewportDirty_ = true;
    bool scissorSet_ = false;
    D3D12Pipeline* pipeline_ = nullptr;
    ID3D12PipelineState* appliedPso_ = nullptr;
    Topology appliedTopology_ = static_cast<Topology>(0);
    float blendFactor_[4] = {0, 0, 0, 0};
    std::uint32_t stencilRef_ = 0;
    bool appliedScissorFlag_ = false;
    bool dynamicStateDirty_ = true;
    struct Stream {
        D3D12Buffer* buffer = nullptr;
        std::uint32_t stride = 0;
        std::uint32_t offset = 0;
    } streams_[kMaxVertexStreams];
    bool streamsDirty_ = true;
    D3D12Buffer* indexBuffer_ = nullptr;
    Format indexFormat_ = Format::R16_UInt;
    std::uint32_t indexOffset_ = 0;
    bool indexDirty_ = true;
    StageBindings stages_[kShaderStageCount];
    std::uint8_t boundSrvKinds_[kShaderStageCount][kSrvSlots] = {};
    // GPU timing: kTimingFrames slots of kMaxTimings sections in one query
    // heap, resolved into a readback buffer at the end of each frame.
    static constexpr std::uint32_t kTimingFrames = 4, kMaxTimings = 256;
    bool EnsureTimingResources();
    bool timingEnabled_ = false, timingOpen_ = false;
    ComPtr<ID3D12QueryHeap> timingHeap_;
    ComPtr<ID3D12Resource> timingReadback_;
    std::vector<std::string> timingLabels_[kTimingFrames];
    std::uint32_t timingCount_[kTimingFrames] = {};
    std::uint32_t timingAge_[kTimingFrames] = {}; // frames since resolved (0 = unused)
    std::uint32_t timingIndex_ = 0;
    std::vector<GpuTiming> latestTimings_;
    bool latestReady_ = false;
    bool rootSignatureSet_ = false;
    D3D12Buffer* streamOut_[kMaxStreamOutputs] = {}; // current targets (kept in STREAM_OUT)
    bool streamOutRebind_ = false;     // a new command list started while it was bound
    // Unbinds the slot.  Windows also takes a null pointer, VKD3D-Proton does not.
    static constexpr D3D12_STREAM_OUTPUT_BUFFER_VIEW kNoStreamOut[kMaxStreamOutputs]{};
    bool HasStreamOutput() const {
        for (auto* b : streamOut_)
            if (b != nullptr)
                return true;
        return false;
    }
    bool IsStreamTarget(const D3D12Buffer* buffer) const {
        for (auto* b : streamOut_)
            if (buffer != nullptr && b == buffer)
                return true;
        return false;
    }
    void StopStreamOutput();
    void BindStreamTargets();
    // Draw override: the captured vertex count becomes indirect arguments.
    bool PrepareCapturedArgs();
    D3D12_CPU_DESCRIPTOR_HANDLE LayeredRtv(D3D12Texture& texture, std::uint32_t mip);
    D3D12_CPU_DESCRIPTOR_HANDLE LayeredDsv(std::uint32_t size);
    // Draws and returns true when the override replaces the caller's draw.
    bool IssueOverride();
    DrawOverride override_;
    std::map<std::uint32_t, D3D12_CPU_DESCRIPTOR_HANDLE> layeredDepthViews_; // by cube size
    std::vector<ComPtr<ID3D12Resource>> layeredDepth_;
    std::unique_ptr<Shader> countShader_; // bytes captured -> vertices
    std::unique_ptr<Buffer> countBuffer_, countArgs_;
    static D3D12_STREAM_OUTPUT_BUFFER_VIEW StreamOutView(const D3D12Buffer& b) {
        D3D12_STREAM_OUTPUT_BUFFER_VIEW view{};
        view.BufferLocation = b.resource->GetGPUVirtualAddress();
        view.SizeInBytes = b.filledSizeOffset;
        view.BufferFilledSizeLocation = view.BufferLocation + b.filledSizeOffset;
        return view;
    }
    bool HasGraphicsUavs() const;
    bool BindGraphicsUavs();
    void UavBarrierIfWritten();
    GraphicsUavs graphicsUavs_;
    bool graphicsUavWritten_ = false;
};

class D3D12Device final : public Device {
public:
    HMODULE d3d12Module = nullptr;
    HMODULE dxgiModule = nullptr;
    ComPtr<ID3D12Device> device;
    LUID adapterLuid{}; // part of the on-disk PSO cache key
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12RootSignature> rootSignature;
    // Compute: 0 CBV b0, 1 SRV table t0..t15, 2 sampler table s0..s15, 3 UAV table u0..u7.
    ComPtr<ID3D12RootSignature> computeRootSignature;
    ComPtr<ID3D12CommandSignature> dispatchSignature; // DispatchIndirect, on first use
    ComPtr<ID3D12CommandSignature> drawSignature;     // indirect draws, on first use
    D3D12_CPU_DESCRIPTOR_HANDLE nullUav{0}; // RWTexture2D
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fenceEvent = nullptr;
    std::uint64_t fenceValue = 0;
    std::string description;

    struct Frame {
        ComPtr<ID3D12CommandAllocator> allocator;
        std::uint64_t fenceValue = 0;
        ComPtr<ID3D12Resource> upload;
        std::uint8_t* uploadCpu = nullptr;
        std::uint64_t uploadOffset = 0;
        std::uint32_t descriptorOffset = 0;
        std::vector<ComPtr<IUnknown>> deferredRelease; // resources, PSOs
        std::uint64_t temporaryUploadBytes = 0; // upload buffers outside the ring
    } frames[kFrameCount];
    std::uint32_t frameIndex = 0;
    std::uint64_t frameSerial = 0; // increments every frame advance

    CpuDescriptorHeap rtvHeap, dsvHeap, srvHeap;
    D3D12_CPU_DESCRIPTOR_HANDLE nullSrv{0};               // 2D
    D3D12_CPU_DESCRIPTOR_HANDLE nullSrvs[kSrvKindCount]{}; // 2D, cube, 3D
    ComPtr<ID3D12DescriptorHeap> gpuHeap;    // CBV/SRV/UAV, shader visible
    ComPtr<ID3D12DescriptorHeap> samplerHeap; // shader visible
    std::uint32_t srvIncrement = 0, samplerIncrement = 0;
    std::unordered_map<std::uint64_t, std::uint32_t> samplerTables; // hash -> first index
    std::uint32_t samplerNext = 0;

    std::unique_ptr<D3D12Context> immediate;

    ~D3D12Device() override;
    Backend GetBackend() const override { return Backend::D3D12; }
    const char* Description() const override { return description.c_str(); }
    std::string RemovedReason() override;
    std::uint32_t MaxShaderModel() const override { return shaderModel; }
    std::uint32_t MaxSampleCount(Format format) const override {
        std::uint32_t best = 1;
        for (UINT count = 2; count <= 8; count *= 2) {
            D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{};
            levels.Format = ToDxgi(format);
            levels.SampleCount = count;
            if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS,
                                                      &levels, sizeof(levels))) &&
                levels.NumQualityLevels > 0)
                best = count;
        }
        return best;
    }
    std::uint32_t shaderModel = 0x51;

    std::unique_ptr<Buffer> CreateBuffer(const BufferDesc& desc, const void* initialData) override;
    std::unique_ptr<Texture> CreateTexture(const TextureDesc& desc, const void* initialData,
                                           std::uint32_t rowPitch) override;
    std::unique_ptr<Shader> CreateShader(ShaderStage stage, const void* bytecode,
                                         std::size_t size) override;
    std::unique_ptr<Pipeline> CreatePipeline(const PipelineDesc& desc) override;
    std::unique_ptr<SwapChain> CreateSwapChain(HWND hwnd, std::uint32_t width,
                                               std::uint32_t height, Format format) override;
    Context& ImmediateContext() override { return *immediate; }
    void Flush() override;
    void WaitIdle() override;
    bool ReadTexture(Texture* texture, std::vector<std::uint8_t>* out) override;
    bool ReadBuffer(Buffer* buffer, std::vector<std::uint8_t>* out) override;

    bool Initialize(const DeviceOptions& options, std::string* error);
    bool InitFrameResources();
    UploadAllocation AllocateUpload(std::uint64_t size, std::uint64_t alignment);
    // Returns the first CPU/GPU handle of `count` contiguous shader-visible descriptors.
    void ReserveForDraw();
    bool AllocateDescriptors(std::uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                             D3D12_GPU_DESCRIPTOR_HANDLE* gpu);
    D3D12_GPU_DESCRIPTOR_HANDLE SamplerTable(const SamplerDesc* descs, std::uint32_t count);
    // Averages the samples of `source` into subresource `d` of `target`.
    void Resolve(D3D12Texture& target, UINT d, D3D12Texture& source, UINT s);
    ComPtr<ID3D12Resource> resolveTarget; // sRGB resolves go through this one
    D3D12_RESOURCE_STATES resolveState = D3D12_RESOURCE_STATE_RESOLVE_DEST;
    void Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& state,
                    D3D12_RESOURCE_STATES target);
    void Submit();
    void WaitForFence(std::uint64_t value);
    void BeginFrame(std::uint32_t index);
    void AdvanceFrame();
    void DeferRelease(ComPtr<ID3D12Resource> resource);
    void DeferRelease(ComPtr<ID3D12PipelineState> pso);
    bool CreateTextureViews(D3D12Texture& texture);
    // Typed UAV of one mip (compute), created on first use.
    D3D12_CPU_DESCRIPTOR_HANDLE TextureUav(D3D12Texture& texture, std::uint32_t mip);
    ID3D12PipelineState* ComputePipeline(D3D12Shader& shader);
    // Render-target view of one cube face / mip (created on first use).
    D3D12_CPU_DESCRIPTOR_HANDLE TextureRtv(D3D12Texture& texture, std::uint32_t slice,
                                           std::uint32_t mip);
    // Internal full-screen downsample used by GenerateMips.
    std::unique_ptr<Shader> mipVs, mipPs;
    std::map<Format, std::unique_ptr<Pipeline>> mipPipelines;
    ID3D12PipelineState* ResolvePipeline(D3D12Pipeline& pipeline, const TargetKey& key);
    // Prints (and clears) the debug-layer messages; no-op without the debug layer.
    void DumpInfoQueue();
};

// ---- helpers -------------------------------------------------------------------

D3D12_HEAP_PROPERTIES HeapProps(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    props.CreationNodeMask = 1;
    props.VisibleNodeMask = 1;
    return props;
}

D3D12_RESOURCE_DESC BufferResourceDesc(std::uint64_t size) {
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return rd;
}

D3D12_FILTER ToFilter12(const SamplerDesc& desc) {
    if (desc.minFilter == Filter::Anisotropic || desc.magFilter == Filter::Anisotropic)
        return D3D12_FILTER_ANISOTROPIC;
    int bits = 0;
    if (desc.mipmaps && desc.mipFilter == Filter::Linear)
        bits |= 0x01;
    if (desc.magFilter == Filter::Linear)
        bits |= 0x04;
    if (desc.minFilter == Filter::Linear)
        bits |= 0x10;
    return static_cast<D3D12_FILTER>(bits);
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE TopologyType(Topology topology) {
    switch (topology) {
    case Topology::PointList:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    case Topology::LineList:
    case Topology::LineStrip:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    case Topology::PatchList3:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    default:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

// ---- resources -----------------------------------------------------------------

D3D12Buffer::~D3D12Buffer() {
    if (owner != nullptr) {
        if (owner->immediate != nullptr)
            owner->immediate->Forget(this);
        owner->srvHeap.Free(srv);
        owner->srvHeap.Free(uav);
        if (resource != nullptr)
            owner->DeferRelease(std::move(resource));
    }
}

D3D12Pipeline::~D3D12Pipeline() {
    // PSOs may still be referenced by command lists in flight.
    if (owner != nullptr) {
        for (auto& variant : variants)
            owner->DeferRelease(std::move(variant.second));
    }
}

D3D12Texture::~D3D12Texture() {
    if (owner == nullptr)
        return;
    if (owner->immediate != nullptr)
        owner->immediate->Forget(this);
    if (ownsDescriptors) {
        owner->srvHeap.Free(srv);
        owner->rtvHeap.Free(rtv);
        owner->dsvHeap.Free(dsv);
        for (auto& view : subRtvs)
            owner->rtvHeap.Free(view.second);
        for (auto& view : uavs)
            owner->srvHeap.Free(view.second);
    }
    if (resource != nullptr)
        owner->DeferRelease(std::move(resource));
}

D3D12Shader::~D3D12Shader() {
    if (owner != nullptr && computePso != nullptr)
        owner->DeferRelease(std::move(computePso)); // may still be in flight
}

// ---- device ------------------------------------------------------------------

std::string D3D12Device::RemovedReason() {
    const HRESULT hr = device->GetDeviceRemovedReason();
    if (hr == S_OK)
        return std::string();
    std::string text = "D3D12: " + RemovedReasonName(hr);
#if defined(__ID3D12DeviceRemovedExtendedData_INTERFACE_DEFINED__)
    ComPtr<ID3D12DeviceRemovedExtendedData> dred;
    if (SUCCEEDED(device.As(&dred))) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT crumbs{};
        if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&crumbs))) {
            // Command lists the GPU had not finished: the last completed
            // operation and the ones after it.
            for (const D3D12_AUTO_BREADCRUMB_NODE* node = crumbs.pHeadAutoBreadcrumbNode; node != nullptr;
                 node = node->pNext) {
                if (node->pLastBreadcrumbValue == nullptr || node->pCommandHistory == nullptr)
                    continue;
                const UINT done = *node->pLastBreadcrumbValue;
                if (done >= node->BreadcrumbCount)
                    continue;
                char line[160];
                std::snprintf(line, sizeof(line), "\nunfinished command list: %u of %u operations done; next:",
                              done, node->BreadcrumbCount);
                text += line;
                // D3D12_AUTO_BREADCRUMB_OP values 0..15.
                static const char* const kOps[] = {
                    "SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced",
                    "ExecuteIndirect", "Dispatch", "CopyBufferRegion", "CopyTextureRegion", "CopyResource",
                    "CopyTiles", "ResolveSubresource", "ClearRenderTargetView", "ClearUnorderedAccessView",
                    "ClearDepthStencilView", "ResourceBarrier"};
                for (UINT i = done; i < node->BreadcrumbCount && i < done + 8; ++i) {
                    const int op = static_cast<int>(node->pCommandHistory[i]);
                    if (op >= 0 && op < static_cast<int>(sizeof(kOps) / sizeof(kOps[0])))
                        std::snprintf(line, sizeof(line), " %s", kOps[op]);
                    else
                        std::snprintf(line, sizeof(line), " op%d", op);
                    text += line;
                }
            }
        }
        D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
        if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA != 0) {
            char line[96];
            std::snprintf(line, sizeof(line), "\npage fault at GPU address 0x%llX",
                          static_cast<unsigned long long>(fault.PageFaultVA));
            text += line;
        }
    }
#endif
    return text;
}

D3D12Device::~D3D12Device() {
    if (queue != nullptr && fence != nullptr)
        WaitIdle();
    immediate.reset();
    for (auto& frame : frames)
        frame.deferredRelease.clear();
    if (fenceEvent != nullptr)
        CloseHandle(fenceEvent);
}

bool D3D12Device::Initialize(const DeviceOptions& options, std::string* error) {
    const auto fail = [&](const char* message) {
        if (error != nullptr)
            *error = message;
        return false;
    };
    d3d12Module = LoadLibraryA("d3d12.dll");
    dxgiModule = LoadLibraryA("dxgi.dll");
    if (d3d12Module == nullptr || dxgiModule == nullptr)
        return fail("d3d12.dll / dxgi.dll not found (Windows 10 or later is required)");
    auto createDevice =
        reinterpret_cast<PFN_CreateDevice>(GetProcAddress(d3d12Module, "D3D12CreateDevice"));
    auto serialize = reinterpret_cast<PFN_SerializeRootSignature>(
        GetProcAddress(d3d12Module, "D3D12SerializeRootSignature"));
    auto createFactory = reinterpret_cast<PFN_CreateDXGIFactory1>(
        GetProcAddress(dxgiModule, "CreateDXGIFactory1"));
    if (createDevice == nullptr || serialize == nullptr || createFactory == nullptr)
        return fail("D3D12 entry points are missing");

    // DRED: when the GPU is removed (TDR), the breadcrumbs say which command
    // it was executing and the page fault which allocation it touched.  Low
    // cost; MIKUDANCESTUDIO_DRED=0 turns it off.
    {
        char dred[8] = {};
        const bool off = GetEnvironmentVariableA("MIKUDANCESTUDIO_DRED", dred, sizeof(dred)) > 0 &&
                         dred[0] == '0';
        auto getDebug = reinterpret_cast<PFN_GetDebugInterface>(
            GetProcAddress(d3d12Module, "D3D12GetDebugInterface"));
        ComPtr<ID3D12DeviceRemovedExtendedDataSettings> settings;
        if (!off && options.sharedD3D12Device == nullptr && getDebug != nullptr &&
            SUCCEEDED(getDebug(__uuidof(ID3D12DeviceRemovedExtendedDataSettings),
                               reinterpret_cast<void**>(settings.GetAddressOf())))) {
            settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        }
    }
    if (options.debugLayer) {
        auto getDebug = reinterpret_cast<PFN_GetDebugInterface>(
            GetProcAddress(d3d12Module, "D3D12GetDebugInterface"));
        ComPtr<ID3D12Debug> debug;
        if (getDebug != nullptr &&
            SUCCEEDED(getDebug(__uuidof(ID3D12Debug),
                               reinterpret_cast<void**>(debug.GetAddressOf()))))
            debug->EnableDebugLayer();
    }
    if (FAILED(createFactory(__uuidof(IDXGIFactory4),
                             reinterpret_cast<void**>(factory.GetAddressOf()))))
        return fail("CreateDXGIFactory1(IDXGIFactory4) failed");

    if (options.sharedD3D12Device != nullptr) {
        if (FAILED(options.sharedD3D12Device->QueryInterface(
                __uuidof(ID3D12Device), reinterpret_cast<void**>(device.GetAddressOf()))))
            return fail("sharedD3D12Device is not an ID3D12Device");
    } else if (FAILED(createDevice(options.adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                   reinterpret_cast<void**>(device.GetAddressOf())))) {
        return fail("D3D12CreateDevice(FL 11_0) failed");
    }

    adapterLuid = device->GetAdapterLuid();
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(device->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue),
                                          reinterpret_cast<void**>(queue.GetAddressOf()))))
        return fail("CreateCommandQueue failed");
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence),
                                   reinterpret_cast<void**>(fence.GetAddressOf()))))
        return fail("CreateFence failed");
    fenceEvent = CreateEventA(nullptr, FALSE, FALSE, nullptr);

    // Root signature (see file header).
    D3D12_DESCRIPTOR_RANGE ranges[10]{};
    const auto range = [](D3D12_DESCRIPTOR_RANGE& r, D3D12_DESCRIPTOR_RANGE_TYPE type,
                          std::uint32_t count) {
        r.RangeType = type;
        r.NumDescriptors = count;
        r.BaseShaderRegister = 0;
        r.RegisterSpace = 0;
        r.OffsetInDescriptorsFromTableStart = 0;
    };
    range(ranges[0], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxPixelTextures);
    range(ranges[1], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kMaxSamplers);
    range(ranges[2], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxVertexTextures);
    range(ranges[3], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kMaxVertexTextures);
    D3D12_ROOT_PARAMETER params[kRootParameterCount]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    for (int i = 0; i < 4; ++i) {
        auto& p = params[2 + i];
        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        p.DescriptorTable.NumDescriptorRanges = 1;
        p.DescriptorTable.pDescriptorRanges = &ranges[i];
        p.ShaderVisibility =
            i < 2 ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_VERTEX;
    }
    // Geometry / hull / domain: CBV, SRV table, sampler table each (6..14).
    const D3D12_SHADER_VISIBILITY extra[3] = {D3D12_SHADER_VISIBILITY_GEOMETRY,
                                              D3D12_SHADER_VISIBILITY_HULL,
                                              D3D12_SHADER_VISIBILITY_DOMAIN};
    for (int k = 0; k < 3; ++k) {
        range(ranges[4 + 2 * k], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxPixelTextures);
        range(ranges[5 + 2 * k], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kMaxSamplers);
        auto& cbv = params[6 + 3 * k];
        cbv.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        cbv.ShaderVisibility = extra[k];
        for (int t = 0; t < 2; ++t) {
            auto& p = params[7 + 3 * k + t];
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            p.DescriptorTable.NumDescriptorRanges = 1;
            p.DescriptorTable.pDescriptorRanges = &ranges[4 + 2 * k + t];
            p.ShaderVisibility = extra[k];
        }
    }
    D3D12_ROOT_SIGNATURE_DESC rsd{};
    D3D12_DESCRIPTOR_RANGE graphicsUavRange{};
    range(graphicsUavRange, D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kMaxComputeUavs);
    params[kRootUavTable].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[kRootUavTable].DescriptorTable.NumDescriptorRanges = 1;
    params[kRootUavTable].DescriptorTable.pDescriptorRanges = &graphicsUavRange;
    params[kRootUavTable].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rsd.NumParameters = kRootParameterCount;
    rsd.pParameters = params;
    rsd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                D3D12_ROOT_SIGNATURE_FLAG_ALLOW_STREAM_OUTPUT; // effect passes with ConstructGSWithSO
    ComPtr<ID3DBlob> blob, messages;
    if (FAILED(serialize(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &messages)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                           __uuidof(ID3D12RootSignature),
                                           reinterpret_cast<void**>(rootSignature.GetAddressOf()))))
        return fail("root signature creation failed");

    {
        D3D12_DESCRIPTOR_RANGE cr[3]{};
        range(cr[0], D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kMaxPixelTextures);
        range(cr[1], D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, kMaxSamplers);
        range(cr[2], D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kMaxComputeUavs);
        D3D12_ROOT_PARAMETER cp[4]{};
        cp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        cp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        for (int i = 0; i < 3; ++i) {
            cp[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            cp[1 + i].DescriptorTable.NumDescriptorRanges = 1;
            cp[1 + i].DescriptorTable.pDescriptorRanges = &cr[i];
            cp[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        }
        D3D12_ROOT_SIGNATURE_DESC crsd{};
        crsd.NumParameters = 4;
        crsd.pParameters = cp;
        ComPtr<ID3DBlob> cblob, cmessages;
        if (FAILED(serialize(&crsd, D3D_ROOT_SIGNATURE_VERSION_1, &cblob, &cmessages)) ||
            FAILED(device->CreateRootSignature(0, cblob->GetBufferPointer(), cblob->GetBufferSize(),
                                               __uuidof(ID3D12RootSignature),
                                               reinterpret_cast<void**>(computeRootSignature.GetAddressOf()))))
            computeRootSignature.Reset(); // compute effects then report an error; graphics still work
    }

    if (!rtvHeap.Init(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1024) ||
        !dsvHeap.Init(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 256) ||
        !srvHeap.Init(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 16384))
        return fail("descriptor heap creation failed");
    nullSrv = srvHeap.Allocate();
    D3D12_SHADER_RESOURCE_VIEW_DESC nd{};
    nd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    nd.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &nd, nullSrv);
    nullSrvs[kSrv2D] = nullSrv;
    nullSrvs[kSrvCube] = srvHeap.Allocate();
    nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
    nd.TextureCube = {};
    nd.TextureCube.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &nd, nullSrvs[kSrvCube]);
    nullSrvs[kSrv3D] = srvHeap.Allocate();
    nd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    nd.Texture3D = {};
    nd.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &nd, nullSrvs[kSrv3D]);
    nullUav = srvHeap.Allocate();
    D3D12_UNORDERED_ACCESS_VIEW_DESC nu{};
    nu.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    nu.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device->CreateUnorderedAccessView(nullptr, nullptr, &nu, nullUav);

    D3D12_DESCRIPTOR_HEAP_DESC gd{};
    gd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    gd.NumDescriptors = kShaderVisibleDescriptors;
    gd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&gd, __uuidof(ID3D12DescriptorHeap),
                                            reinterpret_cast<void**>(gpuHeap.GetAddressOf()))))
        return fail("shader-visible descriptor heap creation failed");
    gd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    gd.NumDescriptors = kSamplerHeapSize;
    if (FAILED(device->CreateDescriptorHeap(&gd, __uuidof(ID3D12DescriptorHeap),
                                            reinterpret_cast<void**>(samplerHeap.GetAddressOf()))))
        return fail("sampler heap creation failed");
    srvIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    samplerIncrement = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

    if (!InitFrameResources())
        return fail("frame resource creation failed");

    D3D12_FEATURE_DATA_FEATURE_LEVELS levels{};
    const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                                           D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    levels.NumFeatureLevels = 4;
    levels.pFeatureLevelsRequested = requested;
    device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &levels, sizeof(levels));
    const char* name = "11_0";
    switch (levels.MaxSupportedFeatureLevel) {
    case D3D_FEATURE_LEVEL_12_1:
        name = "12_1";
        break;
    case D3D_FEATURE_LEVEL_12_0:
        name = "12_0";
        break;
    case D3D_FEATURE_LEVEL_11_1:
        name = "11_1";
        break;
    default:
        break;
    }
    // Highest supported shader model; runtimes reject models they do not
    // know with E_INVALIDARG, so walk down from the newest.
    for (std::uint32_t model : {0x68u, 0x67u, 0x66u, 0x65u, 0x64u, 0x63u, 0x62u, 0x61u, 0x60u}) {
        D3D12_FEATURE_DATA_SHADER_MODEL sm{};
        sm.HighestShaderModel = static_cast<D3D_SHADER_MODEL>(model);
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
            shaderModel = static_cast<std::uint32_t>(sm.HighestShaderModel);
            break;
        }
    }
    char smName[16];
    std::snprintf(smName, sizeof(smName), ", SM %u.%u", shaderModel >> 4, shaderModel & 0xF);
    description = std::string("D3D12 FL ") + name + smName;
    return true;
}

bool D3D12Device::InitFrameResources() {
    for (auto& frame : frames) {
        if (FAILED(device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator),
                reinterpret_cast<void**>(frame.allocator.GetAddressOf()))))
            return false;
        const auto heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
        const auto rd = BufferResourceDesc(kUploadRingSize);
        if (FAILED(device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                __uuidof(ID3D12Resource), reinterpret_cast<void**>(frame.upload.GetAddressOf()))))
            return false;
        D3D12_RANGE none{0, 0};
        if (FAILED(frame.upload->Map(0, &none, reinterpret_cast<void**>(&frame.uploadCpu))))
            return false;
    }
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         frames[0].allocator.Get(), nullptr,
                                         __uuidof(ID3D12GraphicsCommandList),
                                         reinterpret_cast<void**>(list.GetAddressOf()))))
        return false;
    immediate = std::make_unique<D3D12Context>(*this);
    frameIndex = 0;
    BeginFrame(0);
    return true;
}

void D3D12Device::BeginFrame(std::uint32_t index) {
    auto& frame = frames[index];
    frame.uploadOffset = 0;
    frame.descriptorOffset = 0;
    frame.temporaryUploadBytes = 0;
    frame.deferredRelease.clear();
    ID3D12DescriptorHeap* heaps[] = {gpuHeap.Get(), samplerHeap.Get()};
    list->SetDescriptorHeaps(2, heaps);
    immediate->InvalidateAll();
}

UploadAllocation D3D12Device::AllocateUpload(std::uint64_t size, std::uint64_t alignment) {
    auto& frame = frames[frameIndex];
    std::uint64_t offset = (frame.uploadOffset + alignment - 1) & ~(alignment - 1);
    UploadAllocation result;
    if (offset + size <= kUploadRingSize) {
        frame.uploadOffset = offset + size;
        result.cpu = frame.uploadCpu + offset;
        result.gpu = frame.upload->GetGPUVirtualAddress() + offset;
        result.resource = frame.upload.Get();
        result.offset = offset;
        return result;
    }
    // Oversized request: a temporary upload buffer released with the frame.
    ComPtr<ID3D12Resource> temp;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_UPLOAD);
    const auto rd = BufferResourceDesc(size);
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               __uuidof(ID3D12Resource),
                                               reinterpret_cast<void**>(temp.GetAddressOf()))))
        return result;
    D3D12_RANGE none{0, 0};
    if (FAILED(temp->Map(0, &none, &result.cpu)) || result.cpu == nullptr) {
        result.cpu = nullptr;
        return result;
    }
    frame.temporaryUploadBytes += size;
    result.gpu = temp->GetGPUVirtualAddress();
    result.resource = temp.Get();
    frame.deferredRelease.push_back(ComPtr<IUnknown>(temp.Get()));
    return result;
}

void D3D12Device::ReserveForDraw() {
    // Must run before any per-draw state is recorded: WaitIdle starts a new
    // command list and invalidates everything applied so far.
    constexpr std::uint32_t worstCase = kMaxPixelTextures * 5 + kMaxVertexTextures + kMaxComputeUavs * 2;
    if (frames[frameIndex].descriptorOffset + worstCase > kDescriptorsPerFrame)
        WaitIdle(); // per-frame descriptor budget exhausted
    if (samplerNext + worstCase > kSamplerHeapSize) {
        WaitIdle(); // cached sampler tables may be referenced by in-flight work
        samplerTables.clear();
        samplerNext = 0;
    }
}

bool D3D12Device::AllocateDescriptors(std::uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                      D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    auto& frame = frames[frameIndex];
    if (frame.descriptorOffset + count > kDescriptorsPerFrame)
        return false; // ReserveForDraw guarantees this does not happen
    const std::uint32_t index = frameIndex * kDescriptorsPerFrame + frame.descriptorOffset;
    frame.descriptorOffset += count;
    cpu->ptr = gpuHeap->GetCPUDescriptorHandleForHeapStart().ptr +
               static_cast<SIZE_T>(index) * srvIncrement;
    gpu->ptr = gpuHeap->GetGPUDescriptorHandleForHeapStart().ptr +
               static_cast<UINT64>(index) * srvIncrement;
    return true;
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12Device::SamplerTable(const SamplerDesc* descs,
                                                       std::uint32_t count) {
    std::uint64_t hash = 1469598103934665603ull;
    for (std::uint32_t i = 0; i < count; ++i)
        hash = HashSampler(descs[i], hash);
    hash ^= count;
    auto found = samplerTables.find(hash);
    std::uint32_t first;
    if (found != samplerTables.end()) {
        first = found->second;
    } else {
        first = samplerNext; // capacity reserved by ReserveForDraw
        samplerNext += count;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto& d = descs[i];
            D3D12_SAMPLER_DESC sd{};
            sd.Filter = ToFilter12(d);
            sd.AddressU = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(static_cast<int>(d.addressU));
            sd.AddressV = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(static_cast<int>(d.addressV));
            sd.AddressW = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(static_cast<int>(d.addressW));
            sd.MipLODBias = d.mipLodBias;
            sd.MaxAnisotropy = std::min<std::uint32_t>(16, std::max<std::uint32_t>(1, d.maxAnisotropy));
            if (d.comparisonEnable)
                sd.Filter = static_cast<D3D12_FILTER>(sd.Filter | 0x80); // COMPARISON_*
            sd.ComparisonFunc = d.comparisonEnable
                                    ? static_cast<D3D12_COMPARISON_FUNC>(ToCompareValue(d.comparison))
                                    : D3D12_COMPARISON_FUNC_NEVER;
            std::memcpy(sd.BorderColor, d.borderColor, sizeof(sd.BorderColor));
            sd.MinLOD = 0;
            sd.MaxLOD = d.mipmaps ? D3D12_FLOAT32_MAX : 0.0f;
            D3D12_CPU_DESCRIPTOR_HANDLE handle;
            handle.ptr = samplerHeap->GetCPUDescriptorHandleForHeapStart().ptr +
                         static_cast<SIZE_T>(first + i) * samplerIncrement;
            device->CreateSampler(&sd, handle);
        }
        samplerTables.emplace(hash, first);
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    gpu.ptr = samplerHeap->GetGPUDescriptorHandleForHeapStart().ptr +
              static_cast<UINT64>(first) * samplerIncrement;
    return gpu;
}

void D3D12Device::Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& state,
                             D3D12_RESOURCE_STATES target) {
    if (resource == nullptr || state == target)
        return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = state;
    barrier.Transition.StateAfter = target;
    list->ResourceBarrier(1, &barrier);
    state = target;
}

void D3D12Device::Resolve(D3D12Texture& target, UINT d, D3D12Texture& source, UINT s) {
    Transition(source.resource.Get(), source.state, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
    const TextureDesc& desc = source.desc;
    const DXGI_FORMAT srgb = ResolveFormat(desc.format);
    if (srgb != DXGI_FORMAT_UNKNOWN) {
        D3D12_RESOURCE_DESC rd{};
        if (resolveTarget != nullptr)
            rd = resolveTarget->GetDesc();
        if (rd.Width != desc.width || rd.Height != desc.height || rd.Format != ResolveStorage(desc.format)) {
            if (resolveTarget != nullptr)
                DeferRelease(std::move(resolveTarget));
            resolveTarget.Reset();
            rd = {};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = desc.width;
            rd.Height = desc.height;
            rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Format = ResolveStorage(desc.format);
            rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            resolveState = D3D12_RESOURCE_STATE_RESOLVE_DEST;
            const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
            if (FAILED(device->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &rd, resolveState, nullptr, __uuidof(ID3D12Resource),
                    reinterpret_cast<void**>(resolveTarget.GetAddressOf()))))
                resolveTarget.Reset();
        }
        if (resolveTarget != nullptr) {
            Transition(resolveTarget.Get(), resolveState, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            list->ResolveSubresource(resolveTarget.Get(), 0, source.resource.Get(), s, srgb);
            Transition(resolveTarget.Get(), resolveState, D3D12_RESOURCE_STATE_COPY_SOURCE);
            Transition(target.resource.Get(), target.state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION to{}, from{};
            to.pResource = target.resource.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = d;
            from.pResource = resolveTarget.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            return;
        }
    }
    Transition(target.resource.Get(), target.state, D3D12_RESOURCE_STATE_RESOLVE_DEST);
    list->ResolveSubresource(target.resource.Get(), d, source.resource.Get(), s, ToDxgi(desc.format));
}

void D3D12Device::Submit() {
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    frames[frameIndex].fenceValue = ++fenceValue;
    queue->Signal(fence.Get(), fenceValue);
    // Keep recording into the same frame; the allocator is reset only once
    // its fence has passed (AdvanceFrame / WaitIdle).
    list->Reset(frames[frameIndex].allocator.Get(), nullptr);
    ID3D12DescriptorHeap* heaps[] = {gpuHeap.Get(), samplerHeap.Get()};
    list->SetDescriptorHeaps(2, heaps);
    immediate->InvalidateAll();
}

void D3D12Device::WaitForFence(std::uint64_t value) {
    if (value == 0 || fence->GetCompletedValue() >= value)
        return;
    fence->SetEventOnCompletion(value, fenceEvent);
    WaitForSingleObject(fenceEvent, INFINITE);
}

void D3D12Device::AdvanceFrame() {
    Submit();
    list->Close(); // Submit reopened it on the old allocator; reopen below
    ++frameSerial;
    frameIndex = (frameIndex + 1) % kFrameCount;
    auto& frame = frames[frameIndex];
    WaitForFence(frame.fenceValue);
    frame.allocator->Reset();
    list->Reset(frame.allocator.Get(), nullptr);
    BeginFrame(frameIndex);
}

void D3D12Device::Flush() {
    Submit();
}

void D3D12Device::WaitIdle() {
    Submit();
    WaitForFence(fenceValue);
    // Everything is idle: recycle the current frame's transient memory.
    list->Close();
    ++frameSerial;
    for (auto& frame : frames)
        frame.allocator->Reset();
    list->Reset(frames[frameIndex].allocator.Get(), nullptr);
    for (std::uint32_t i = 0; i < kFrameCount; ++i) {
        if (i != frameIndex)
            frames[i].deferredRelease.clear();
    }
    BeginFrame(frameIndex);
}

void D3D12Device::DeferRelease(ComPtr<ID3D12Resource> resource) {
    frames[frameIndex].deferredRelease.push_back(ComPtr<IUnknown>(resource.Get()));
}

void D3D12Device::DeferRelease(ComPtr<ID3D12PipelineState> pso) {
    frames[frameIndex].deferredRelease.push_back(ComPtr<IUnknown>(pso.Get()));
}

std::unique_ptr<Buffer> D3D12Device::CreateBuffer(const BufferDesc& desc,
                                                  const void* initialData) {
    auto result = std::make_unique<D3D12Buffer>();
    result->owner = this;
    result->desc = desc;
    if (desc.usage == Usage::Dynamic) {
        result->shadow.assign(desc.size, 0);
        if (initialData != nullptr)
            std::memcpy(result->shadow.data(), initialData, desc.size);
        return result;
    }
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    const std::uint64_t dataSize = (desc.size + 255) & ~std::uint64_t(255);
    // Stream output keeps its filled-size counter right after the data.
    auto rd = BufferResourceDesc(dataSize + ((desc.bindFlags & BindStreamOutput) ? 256 : 0));
    if (desc.bindFlags & BindUnorderedAccess)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
            __uuidof(ID3D12Resource), reinterpret_cast<void**>(result->resource.GetAddressOf()))))
        return nullptr;
    result->state = D3D12_RESOURCE_STATE_COMMON;
    result->filledSizeOffset = dataSize;
    const bool typed = desc.format != Format::Unknown;
    const bool structured = !typed && desc.structureStride != 0;
    const UINT elements = static_cast<UINT>(typed        ? desc.size / FormatSize(desc.format)
                                            : structured ? desc.size / desc.structureStride
                                                         : desc.size / 4);
    if (desc.bindFlags & BindShaderResource) {
        result->srv = srvHeap.Allocate();
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Buffer.NumElements = elements;
        sd.Buffer.StructureByteStride = typed ? 0 : desc.structureStride;
        sd.Buffer.Flags = structured ? D3D12_BUFFER_SRV_FLAG_NONE : D3D12_BUFFER_SRV_FLAG_RAW;
        if (typed) {
            sd.Format = ToDxgi(desc.format);
            sd.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
        }
        if (result->srv.ptr == 0)
            return nullptr;
        device->CreateShaderResourceView(result->resource.Get(), &sd, result->srv);
    }
    if (desc.bindFlags & BindUnorderedAccess) {
        result->uav = srvHeap.Allocate();
        D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = elements;
        ud.Buffer.StructureByteStride = typed ? 0 : desc.structureStride;
        ud.Buffer.Flags = structured ? D3D12_BUFFER_UAV_FLAG_NONE : D3D12_BUFFER_UAV_FLAG_RAW;
        if (typed) {
            ud.Format = ToDxgi(desc.format);
            ud.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_NONE;
        }
        if (structured && desc.counter != BufferCounter::None) {
            auto cd = BufferResourceDesc(256);
            cd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            if (FAILED(device->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &cd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                    __uuidof(ID3D12Resource),
                    reinterpret_cast<void**>(result->counter.GetAddressOf()))))
                return nullptr;
        }
        if (result->uav.ptr == 0)
            return nullptr;
        device->CreateUnorderedAccessView(result->resource.Get(), result->counter.Get(), &ud,
                                          result->uav);
    }
    if (initialData != nullptr)
        immediate->UpdateBuffer(result.get(), initialData, desc.size);
    return result;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Device::TextureRtv(D3D12Texture& t, std::uint32_t slice,
                                                    std::uint32_t mip) {
    if (slice == 0 && mip == 0)
        return t.rtv;
    const std::uint32_t slices = t.desc.kind == TextureKind::Cube ? 6u : 1u;
    if ((t.desc.bindFlags & BindRenderTarget) == 0 || slice >= slices || mip >= t.desc.mipLevels ||
        t.desc.sampleCount > 1)
        return D3D12_CPU_DESCRIPTOR_HANDLE{0};
    auto found = t.subRtvs.find((slice << 8) | mip);
    if (found != t.subRtvs.end())
        return found->second;
    D3D12_CPU_DESCRIPTOR_HANDLE handle = rtvHeap.Allocate();
    if (handle.ptr == 0)
        return handle;
    D3D12_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = ToDxgi(t.desc.format);
    rd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    rd.Texture2DArray.MipSlice = mip;
    rd.Texture2DArray.FirstArraySlice = slice;
    rd.Texture2DArray.ArraySize = 1;
    device->CreateRenderTargetView(t.resource.Get(), &rd, handle);
    t.subRtvs.emplace((slice << 8) | mip, handle);
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Device::TextureUav(D3D12Texture& t, std::uint32_t mip) {
    if ((t.desc.bindFlags & BindUnorderedAccess) == 0 || mip >= t.desc.mipLevels)
        return {0};
    auto found = t.uavs.find(mip);
    if (found != t.uavs.end())
        return found->second;
    D3D12_CPU_DESCRIPTOR_HANDLE handle = srvHeap.Allocate();
    if (handle.ptr == 0)
        return {0};
    D3D12_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = ToDxgi(t.desc.format);
    if (t.desc.kind == TextureKind::Volume) {
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        ud.Texture3D.MipSlice = mip;
        ud.Texture3D.WSize = static_cast<UINT>(-1);
    } else if (t.desc.kind == TextureKind::Cube) {
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        ud.Texture2DArray.MipSlice = mip;
        ud.Texture2DArray.ArraySize = 6;
    } else {
        ud.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        ud.Texture2D.MipSlice = mip;
    }
    device->CreateUnorderedAccessView(t.resource.Get(), nullptr, &ud, handle);
    t.uavs.emplace(mip, handle);
    return handle;
}

ID3D12PipelineState* D3D12Device::ComputePipeline(D3D12Shader& shader) {
    if (shader.computePso == nullptr && computeRootSignature != nullptr) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
        cd.pRootSignature = computeRootSignature.Get();
        cd.CS = {shader.bytecode.data(), shader.bytecode.size()};
        if (FAILED(device->CreateComputePipelineState(
                &cd, __uuidof(ID3D12PipelineState),
                reinterpret_cast<void**>(shader.computePso.GetAddressOf()))))
            shader.computePso.Reset();
    }
    return shader.computePso.Get();
}

bool D3D12Device::CreateTextureViews(D3D12Texture& t) {
    const auto& desc = t.desc;
    if (desc.bindFlags & BindShaderResource) {
        t.srv = srvHeap.Allocate();
        if (t.srv.ptr == 0)
            return false;
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = ToDxgiShaderView(desc.format);
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (desc.sampleCount > 1) {
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        } else if (desc.kind == TextureKind::Cube) {
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
            sd.TextureCube.MipLevels = desc.mipLevels;
        } else if (desc.kind == TextureKind::Volume) {
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            sd.Texture3D.MipLevels = desc.mipLevels;
        } else {
            sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = desc.mipLevels;
        }
        device->CreateShaderResourceView(t.resource.Get(), &sd, t.srv);
    }
    if (desc.bindFlags & BindRenderTarget) {
        t.rtv = rtvHeap.Allocate();
        if (t.rtv.ptr == 0)
            return false;
        D3D12_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = ToDxgi(desc.format);
        rd.ViewDimension = desc.sampleCount > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS
                                                : D3D12_RTV_DIMENSION_TEXTURE2D;
        if (desc.kind == TextureKind::Cube) {
            rd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            rd.Texture2DArray.FirstArraySlice = 0;
            rd.Texture2DArray.ArraySize = 1;
        }
        device->CreateRenderTargetView(t.resource.Get(), &rd, t.rtv);
    }
    if (desc.bindFlags & BindDepthStencil) {
        t.dsv = dsvHeap.Allocate();
        if (t.dsv.ptr == 0)
            return false;
        D3D12_DEPTH_STENCIL_VIEW_DESC dd{};
        dd.Format = ToDxgi(desc.format);
        dd.ViewDimension = desc.sampleCount > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS
                                                : D3D12_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(t.resource.Get(), &dd, t.dsv);
    }
    return true;
}

std::unique_ptr<Texture> D3D12Device::CreateTexture(const TextureDesc& desc,
                                                    const void* initialData,
                                                    std::uint32_t rowPitch) {
    auto result = std::make_unique<D3D12Texture>();
    result->owner = this;
    result->desc = desc;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc.width;
    rd.Height = desc.height;
    rd.DepthOrArraySize = 1;
    if (desc.kind == TextureKind::Cube) {
        rd.DepthOrArraySize = 6;
    } else if (desc.kind == TextureKind::Volume) {
        // Sampled only: D3D9 has no render targets of volume textures.
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        rd.DepthOrArraySize = static_cast<UINT16>((std::max)(1u, desc.depth));
        result->desc.bindFlags = BindShaderResource | (desc.bindFlags & BindUnorderedAccess);
    }
    rd.MipLevels = static_cast<UINT16>(desc.mipLevels);
    rd.Format = IsDepthFormat(desc.format) && (desc.bindFlags & BindShaderResource)
                    ? ToDxgiTypeless(desc.format)
                    : ToDxgi(desc.format);
    rd.SampleDesc.Count = (std::max)(1u, desc.sampleCount);
    if (rd.SampleDesc.Count > 1 && !IsDepthFormat(desc.format))
        rd.Format = ResolveStorage(desc.format);
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (desc.bindFlags & BindRenderTarget)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (desc.bindFlags & BindDepthStencil)
        rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    if (desc.bindFlags & BindUnorderedAccess) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT fs{};
        fs.Format = ToDxgi(desc.format);
        if (desc.sampleCount <= 1 && !IsDepthFormat(desc.format) &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs))) &&
            (fs.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0 &&
            (fs.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0)
            rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        else
            result->desc.bindFlags &= ~static_cast<std::uint32_t>(BindUnorderedAccess);
    }
    D3D12_CLEAR_VALUE clear{};
    const D3D12_CLEAR_VALUE* clearPtr = nullptr;
    if (desc.bindFlags & (BindRenderTarget | BindDepthStencil)) {
        clear.Format = ToDxgi(desc.format);
        if (desc.bindFlags & BindDepthStencil)
            clear.DepthStencil.Depth = 1.0f;
        clearPtr = &clear;
    }
    D3D12_RESOURCE_STATES initial = D3D12_RESOURCE_STATE_COMMON;
    if (desc.bindFlags & BindDepthStencil)
        initial = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    else if (desc.bindFlags & BindRenderTarget)
        initial = D3D12_RESOURCE_STATE_RENDER_TARGET;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    if (FAILED(device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &rd, initial, clearPtr, __uuidof(ID3D12Resource),
            reinterpret_cast<void**>(result->resource.GetAddressOf()))))
        return nullptr;
    result->state = initial;

    if (initialData != nullptr && !IsDepthFormat(desc.format) && rd.SampleDesc.Count == 1 &&
        desc.kind == TextureKind::Tex2D) {
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT rows = 0;
        UINT64 rowSize = 0, total = 0;
        device->GetCopyableFootprints(&rd, 0, 1, 0, &footprint, &rows, &rowSize, &total);
        UploadAllocation upload = AllocateUpload(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        if (upload.cpu == nullptr)
            return nullptr;
        const std::uint32_t srcPitch =
            rowPitch != 0 ? rowPitch : RowPitch(desc.format, desc.width);
        for (UINT y = 0; y < rows; ++y)
            std::memcpy(static_cast<std::uint8_t*>(upload.cpu) +
                            static_cast<std::size_t>(y) * footprint.Footprint.RowPitch,
                        static_cast<const std::uint8_t*>(initialData) +
                            static_cast<std::size_t>(y) * srcPitch,
                        static_cast<std::size_t>(rowSize));
        footprint.Offset = upload.offset;
        Transition(result->resource.Get(), result->state, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = result->resource.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = upload.resource;
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    if (!CreateTextureViews(*result))
        return nullptr;
    return result;
}

std::unique_ptr<Shader> D3D12Device::CreateShader(ShaderStage stage, const void* bytecode,
                                                  std::size_t size) {
    auto result = std::make_unique<D3D12Shader>();
    result->stage = stage;
    if (stage == ShaderStage::Compute)
        result->owner = this;
    const auto* bytes = static_cast<const std::uint8_t*>(bytecode);
    result->bytecode.assign(bytes, bytes + size);
    ParseSrvKinds(bytes, size, result->srvKinds);
    return result;
}

std::unique_ptr<Pipeline> D3D12Device::CreatePipeline(const PipelineDesc& desc) {
    auto result = std::make_unique<D3D12Pipeline>();
    result->owner = this;
    result->desc = desc;
    if (desc.vertexShader != nullptr)
        std::memcpy(result->srvKinds[static_cast<int>(ShaderStage::Vertex)],
                    static_cast<D3D12Shader*>(desc.vertexShader)->srvKinds, kSrvSlots);
    if (desc.pixelShader != nullptr)
        std::memcpy(result->srvKinds[static_cast<int>(ShaderStage::Pixel)],
                    static_cast<D3D12Shader*>(desc.pixelShader)->srvKinds, kSrvSlots);
    if (desc.geometryShader != nullptr)
        std::memcpy(result->srvKinds[static_cast<int>(ShaderStage::Geometry)],
                    static_cast<D3D12Shader*>(desc.geometryShader)->srvKinds, kSrvSlots);
    if (desc.hullShader != nullptr)
        std::memcpy(result->srvKinds[static_cast<int>(ShaderStage::Hull)],
                    static_cast<D3D12Shader*>(desc.hullShader)->srvKinds, kSrvSlots);
    if (desc.domainShader != nullptr)
        std::memcpy(result->srvKinds[static_cast<int>(ShaderStage::Domain)],
                    static_cast<D3D12Shader*>(desc.domainShader)->srvKinds, kSrvSlots);
    for (const auto& e : desc.inputLayout) {
        D3D12_INPUT_ELEMENT_DESC d{};
        d.SemanticName = e.semantic;
        d.SemanticIndex = e.semanticIndex;
        d.Format = ToDxgi(e.format);
        d.InputSlot = e.stream;
        d.AlignedByteOffset = e.offset;
        d.InputSlotClass = e.instanceStep != 0 ? D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA
                                               : D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
        d.InstanceDataStepRate = e.instanceStep;
        result->elements.push_back(d);
    }
    // Warm the variant described by the desc so invalid states fail early.
    TargetKey key{};
    key.count = (std::min)(desc.renderTargetCount, kMaxRenderTargets);
    for (std::uint32_t i = 0; i < key.count; ++i)
        key.rtv[i] = ToDxgi(desc.renderTargetFormats[i]);
    key.dsv = ToDxgi(desc.depthStencilFormat);
    key.samples = (std::max)(1u, desc.sampleCount);
    if (ResolvePipeline(*result, key) == nullptr)
        return nullptr;
    return result;
}

void D3D12Device::DumpInfoQueue() {
    ComPtr<ID3D12InfoQueue> info;
    if (FAILED(device.As(&info)))
        return;
    const UINT64 count = info->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        info->GetMessage(i, nullptr, &size);
        std::vector<char> storage(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        if (size != 0 && SUCCEEDED(info->GetMessage(i, message, &size)) &&
            message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
            DebugLog(std::string("D3D12: ") + message->pDescription);
    }
    info->ClearStoredMessages();
}

ID3D12PipelineState* D3D12Device::ResolvePipeline(D3D12Pipeline& pipeline, const TargetKey& key) {
    const std::uint64_t hash = HashBytes(key);
    auto found = pipeline.variants.find(hash);
    if (found != pipeline.variants.end())
        return found->second.Get();

    const auto& desc = pipeline.desc;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = rootSignature.Get();
    if (desc.vertexShader != nullptr) {
        const auto& code = desc.vertexShader->Bytecode();
        pd.VS = {code.data(), code.size()};
    }
    if (desc.geometryShader != nullptr) {
        const auto& code = desc.geometryShader->Bytecode();
        pd.GS = {code.data(), code.size()};
    }
    if (desc.hullShader != nullptr) {
        const auto& code = desc.hullShader->Bytecode();
        pd.HS = {code.data(), code.size()};
    }
    if (desc.domainShader != nullptr) {
        const auto& code = desc.domainShader->Bytecode();
        pd.DS = {code.data(), code.size()};
    }
    if (desc.pixelShader != nullptr) {
        const auto& code = desc.pixelShader->Bytecode();
        pd.PS = {code.data(), code.size()};
    }
    auto& rt = pd.BlendState.RenderTarget[0];
    rt.BlendEnable = desc.blend.enable;
    rt.SrcBlend = static_cast<D3D12_BLEND>(ToBlendValue(desc.blend.src));
    rt.DestBlend = static_cast<D3D12_BLEND>(ToBlendValue(desc.blend.dst));
    rt.BlendOp = static_cast<D3D12_BLEND_OP>(ToBlendOpValue(desc.blend.op));
    const auto alphaOnly = [](Blend b) {
        switch (b) {
        case Blend::SrcColor:
            return Blend::SrcAlpha;
        case Blend::InvSrcColor:
            return Blend::InvSrcAlpha;
        case Blend::DestColor:
            return Blend::DestAlpha;
        case Blend::InvDestColor:
            return Blend::InvDestAlpha;
        default:
            return b;
        }
    };
    rt.SrcBlendAlpha = static_cast<D3D12_BLEND>(
        ToBlendValue(alphaOnly(desc.blend.separateAlpha ? desc.blend.srcAlpha : desc.blend.src)));
    rt.DestBlendAlpha = static_cast<D3D12_BLEND>(
        ToBlendValue(alphaOnly(desc.blend.separateAlpha ? desc.blend.dstAlpha : desc.blend.dst)));
    rt.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(
        ToBlendOpValue(desc.blend.separateAlpha ? desc.blend.opAlpha : desc.blend.op));
    rt.LogicOp = D3D12_LOGIC_OP_NOOP;
    rt.RenderTargetWriteMask = desc.blend.writeMask;
    for (std::uint32_t i = 1; i < kMaxRenderTargets; ++i)
        pd.BlendState.RenderTarget[i] = rt;
    pd.SampleMask = 0xFFFFFFFFu;
    pd.RasterizerState.FillMode =
        desc.raster.fill == Fill::Wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = static_cast<D3D12_CULL_MODE>(static_cast<int>(desc.raster.cull));
    pd.RasterizerState.FrontCounterClockwise = FALSE;
    pd.RasterizerState.DepthBias = desc.raster.depthBias;
    pd.RasterizerState.SlopeScaledDepthBias = desc.raster.slopeScaledDepthBias;
    pd.RasterizerState.DepthClipEnable = TRUE;
    pd.RasterizerState.MultisampleEnable = desc.raster.multisample;
    const auto& ds = desc.depthStencil;
    auto& dd = pd.DepthStencilState;
    dd.DepthEnable = ds.depthEnable && key.dsv != DXGI_FORMAT_UNKNOWN;
    dd.DepthWriteMask = ds.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(ToCompareValue(ds.depthFunc));
    dd.StencilEnable = ds.stencilEnable && key.dsv != DXGI_FORMAT_UNKNOWN;
    dd.StencilReadMask = ds.stencilReadMask;
    dd.StencilWriteMask = ds.stencilWriteMask;
    dd.FrontFace.StencilFunc = static_cast<D3D12_COMPARISON_FUNC>(ToCompareValue(ds.stencilFunc));
    dd.FrontFace.StencilFailOp = static_cast<D3D12_STENCIL_OP>(ToStencilOpValue(ds.stencilFail));
    dd.FrontFace.StencilDepthFailOp =
        static_cast<D3D12_STENCIL_OP>(ToStencilOpValue(ds.stencilDepthFail));
    dd.FrontFace.StencilPassOp = static_cast<D3D12_STENCIL_OP>(ToStencilOpValue(ds.stencilPass));
    dd.BackFace = dd.FrontFace;
    pd.InputLayout = {pipeline.elements.data(), static_cast<UINT>(pipeline.elements.size())};
    pd.PrimitiveTopologyType = TopologyType(desc.topology);
    pd.NumRenderTargets = key.count;
    for (std::uint32_t i = 0; i < key.count; ++i)
        pd.RTVFormats[i] = key.rtv[i];
    pd.DSVFormat = key.dsv;
    pd.SampleDesc.Count = key.samples;
    std::vector<D3D12_SO_DECLARATION_ENTRY> soEntries;
    if (!desc.streamOutput.empty()) {
        for (const auto& e : desc.streamOutput) {
            D3D12_SO_DECLARATION_ENTRY so{};
            so.SemanticName = e.semantic;
            so.SemanticIndex = e.semanticIndex;
            so.StartComponent = e.startComponent;
            so.ComponentCount = e.componentCount;
            so.Stream = e.stream;
            so.OutputSlot = e.slot;
            soEntries.push_back(so);
        }
        pd.StreamOutput.pSODeclaration = soEntries.data();
        pd.StreamOutput.NumEntries = static_cast<UINT>(soEntries.size());
        pd.StreamOutput.pBufferStrides = desc.streamOutputStrides;
        pd.StreamOutput.NumStrides = 1;
        for (UINT i = 0; i < kMaxStreamOutputs; ++i)
            if (desc.streamOutputStrides[i] != 0)
                pd.StreamOutput.NumStrides = i + 1;
        pd.StreamOutput.RasterizedStream =
            desc.pixelShader != nullptr ? desc.rasterizedStream : D3D12_SO_NO_RASTERIZED_STREAM;
    }

    // Driver-compiled PSOs are cached on disk (ID3D12PipelineState cached
    // blobs).  The runtime rejects a blob from another driver or adapter, in
    // which case the PSO is created from scratch and the entry rewritten.
    cache::Key psoKey;
    const bool usePsoCache = cache::Enabled();
    if (usePsoCache) {
        psoKey.Add("mds-pso-v2"); // v2: root signature allows stream output
        psoKey.AddValue(adapterLuid);
        psoKey.Add(pd.VS.pShaderBytecode, pd.VS.BytecodeLength);
        psoKey.AddValue(pd.VS.BytecodeLength);
        psoKey.Add(pd.PS.pShaderBytecode, pd.PS.BytecodeLength);
        psoKey.AddValue(pd.PS.BytecodeLength);
        for (const auto* code : {&pd.GS, &pd.HS, &pd.DS}) {
            psoKey.Add(code->pShaderBytecode, code->BytecodeLength);
            psoKey.AddValue(code->BytecodeLength);
        }
        for (const auto& t : pd.BlendState.RenderTarget) {
            psoKey.AddValue(t.BlendEnable);
            psoKey.AddValue(t.SrcBlend);
            psoKey.AddValue(t.DestBlend);
            psoKey.AddValue(t.BlendOp);
            psoKey.AddValue(t.SrcBlendAlpha);
            psoKey.AddValue(t.DestBlendAlpha);
            psoKey.AddValue(t.BlendOpAlpha);
            psoKey.AddValue(t.RenderTargetWriteMask);
        }
        psoKey.AddValue(pd.SampleMask);
        const auto& r = pd.RasterizerState;
        psoKey.AddValue(r.FillMode);
        psoKey.AddValue(r.CullMode);
        psoKey.AddValue(r.FrontCounterClockwise);
        psoKey.AddValue(r.DepthBias);
        psoKey.AddValue(r.SlopeScaledDepthBias);
        psoKey.AddValue(r.DepthClipEnable);
        psoKey.AddValue(r.MultisampleEnable);
        const auto& z = pd.DepthStencilState;
        psoKey.AddValue(z.DepthEnable);
        psoKey.AddValue(z.DepthWriteMask);
        psoKey.AddValue(z.DepthFunc);
        psoKey.AddValue(z.StencilEnable);
        psoKey.AddValue(z.StencilReadMask);
        psoKey.AddValue(z.StencilWriteMask);
        for (const auto* face : {&z.FrontFace, &z.BackFace}) {
            psoKey.AddValue(face->StencilFailOp);
            psoKey.AddValue(face->StencilDepthFailOp);
            psoKey.AddValue(face->StencilPassOp);
            psoKey.AddValue(face->StencilFunc);
        }
        for (UINT i = 0; i < pd.InputLayout.NumElements; ++i) {
            const auto& e = pd.InputLayout.pInputElementDescs[i];
            psoKey.Add(e.SemanticName);
            psoKey.AddValue(e.SemanticIndex);
            psoKey.AddValue(e.Format);
            psoKey.AddValue(e.InputSlot);
            psoKey.AddValue(e.AlignedByteOffset);
            psoKey.AddValue(e.InputSlotClass);
            psoKey.AddValue(e.InstanceDataStepRate);
        }
        psoKey.AddValue(pd.PrimitiveTopologyType);
        psoKey.AddValue(pd.NumRenderTargets);
        for (UINT i = 0; i < pd.NumRenderTargets; ++i)
            psoKey.AddValue(pd.RTVFormats[i]);
        psoKey.AddValue(pd.DSVFormat);
        psoKey.AddValue(pd.SampleDesc.Count);
        for (const auto& e : soEntries) {
            psoKey.Add(e.SemanticName != nullptr ? e.SemanticName : "");
            psoKey.AddValue(e.SemanticIndex);
            psoKey.AddValue(e.StartComponent);
            psoKey.AddValue(e.ComponentCount);
            psoKey.AddValue(e.Stream);
            psoKey.AddValue(e.OutputSlot);
        }
        for (const UINT stride : desc.streamOutputStrides)
            psoKey.AddValue(stride);
        psoKey.AddValue(pd.StreamOutput.RasterizedStream);
    }
    ComPtr<ID3D12PipelineState> pso;
    std::vector<std::uint8_t> cachedBlob;
    HRESULT hr = E_FAIL;
    if (usePsoCache && cache::Load("pso", psoKey, &cachedBlob)) {
        pd.CachedPSO = {cachedBlob.data(), cachedBlob.size()};
        hr = device->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState),
                                                 reinterpret_cast<void**>(pso.GetAddressOf()));
        pd.CachedPSO = {};
        if (FAILED(hr))
            pso.Reset();
    }
    const bool fromCache = SUCCEEDED(hr);
    if (!fromCache)
        hr = device->CreateGraphicsPipelineState(&pd, __uuidof(ID3D12PipelineState),
                                                 reinterpret_cast<void**>(pso.GetAddressOf()));
    if (SUCCEEDED(hr) && usePsoCache && !fromCache) {
        ComPtr<ID3DBlob> blob;
        if (SUCCEEDED(pso->GetCachedBlob(&blob)) && blob != nullptr)
            cache::Store("pso", psoKey, blob->GetBufferPointer(), blob->GetBufferSize());
    }
    if (FAILED(hr)) {
        char text[96];
        std::snprintf(text, sizeof(text), "D3D12 CreateGraphicsPipelineState failed (hr=0x%08lX)",
                      static_cast<unsigned long>(hr));
        DebugLog(text);
        DumpInfoQueue();
        return nullptr;
    }
    auto* raw = pso.Get();
    pipeline.variants.emplace(hash, std::move(pso));
    return raw;
}

std::unique_ptr<SwapChain> D3D12Device::CreateSwapChain(HWND hwnd, std::uint32_t width,
                                                        std::uint32_t height, Format format) {
    auto result = std::make_unique<D3D12SwapChain>();
    result->owner = this;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width;
    sd.Height = height;
    sd.Format = ToDxgi(format);
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = kFrameCount;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swapChain1;
    if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sd, nullptr, nullptr,
                                               &swapChain1)) ||
        FAILED(swapChain1.As(&result->swapChain)))
        return nullptr;
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    for (auto& buffer : result->buffers) {
        buffer.desc.width = width;
        buffer.desc.height = height;
        buffer.desc.format = format;
        buffer.desc.bindFlags = BindRenderTarget;
    }
    if (!result->AcquireBuffers())
        return nullptr;
    return result;
}

bool D3D12Device::ReadBuffer(Buffer* buffer, std::vector<std::uint8_t>* out) {
    auto* b = static_cast<D3D12Buffer*>(buffer);
    if (b == nullptr || b->resource == nullptr)
        return false;
    ComPtr<ID3D12Resource> readback;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_READBACK);
    const auto bd = BufferResourceDesc(b->desc.size);
    if (FAILED(device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
            __uuidof(ID3D12Resource), reinterpret_cast<void**>(readback.GetAddressOf()))))
        return false;
    Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback.Get(), 0, b->resource.Get(), 0, b->desc.size);
    WaitIdle();
    void* mapped = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(b->desc.size)};
    if (FAILED(readback->Map(0, &range, &mapped)))
        return false;
    out->resize(b->desc.size);
    std::memcpy(out->data(), mapped, out->size());
    D3D12_RANGE none{0, 0};
    readback->Unmap(0, &none);
    return true;
}

bool D3D12Device::ReadTexture(Texture* texture, std::vector<std::uint8_t>* out) {
    auto* t = static_cast<D3D12Texture*>(texture);
    if (t == nullptr || t->resource == nullptr || IsDepthFormat(t->desc.format) ||
        t->desc.sampleCount > 1)
        return false; // TODO(rhi): resolve MSAA before readback
    const D3D12_RESOURCE_DESC rd = t->resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows = 0;
    UINT64 rowSize = 0, total = 0;
    device->GetCopyableFootprints(&rd, 0, 1, 0, &footprint, &rows, &rowSize, &total);
    ComPtr<ID3D12Resource> readback;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_READBACK);
    const auto bd = BufferResourceDesc(total);
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               __uuidof(ID3D12Resource),
                                               reinterpret_cast<void**>(readback.GetAddressOf()))))
        return false;
    Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = t->resource.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = readback.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    WaitIdle();
    void* mapped = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(total)};
    if (FAILED(readback->Map(0, &range, &mapped)))
        return false;
    const std::uint32_t rowBytes = t->desc.width * FormatSize(t->desc.format);
    out->resize(static_cast<std::size_t>(rowBytes) * t->desc.height);
    for (UINT y = 0; y < rows; ++y)
        std::memcpy(out->data() + static_cast<std::size_t>(y) * rowBytes,
                    static_cast<const std::uint8_t*>(mapped) +
                        static_cast<std::size_t>(y) * footprint.Footprint.RowPitch,
                    rowBytes);
    D3D12_RANGE none{0, 0};
    readback->Unmap(0, &none);
    return true;
}

// ---- swap chain --------------------------------------------------------------

D3D12SwapChain::~D3D12SwapChain() {
    if (owner != nullptr) {
        owner->WaitIdle();
        ReleaseBuffers();
    }
}

void D3D12SwapChain::ReleaseBuffers() {
    for (auto& buffer : buffers) {
        owner->immediate->Forget(&buffer);
        buffer.resource.Reset();
        owner->rtvHeap.Free(buffer.rtv);
        buffer.rtv = {0};
    }
}

bool D3D12SwapChain::AcquireBuffers() {
    for (std::uint32_t i = 0; i < kFrameCount; ++i) {
        auto& buffer = buffers[i];
        buffer.owner = nullptr; // owned by the swap chain, not deferred-released
        if (FAILED(swapChain->GetBuffer(i, __uuidof(ID3D12Resource),
                                        reinterpret_cast<void**>(buffer.resource.GetAddressOf()))))
            return false;
        buffer.state = D3D12_RESOURCE_STATE_PRESENT;
        buffer.rtv = owner->rtvHeap.Allocate();
        owner->device->CreateRenderTargetView(buffer.resource.Get(), nullptr, buffer.rtv);
    }
    return true;
}

void D3D12SwapChain::Present(std::uint32_t syncInterval) {
    auto& current = buffers[swapChain->GetCurrentBackBufferIndex()];
    owner->Transition(current.resource.Get(), current.state, D3D12_RESOURCE_STATE_PRESENT);
    owner->Submit();
    if (IsDeviceLostResult(swapChain->Present(syncInterval, 0)))
        lost = true;
    owner->AdvanceFrame();
}

bool D3D12SwapChain::Resize(std::uint32_t width, std::uint32_t height) {
    owner->WaitIdle();
    ReleaseBuffers();
    const HRESULT hr = swapChain->ResizeBuffers(kFrameCount, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        lost = lost || IsDeviceLostResult(hr);
        return false;
    }
    for (auto& buffer : buffers) {
        buffer.desc.width = width;
        buffer.desc.height = height;
    }
    return AcquireBuffers();
}

// ---- context -----------------------------------------------------------------

void D3D12Context::InvalidateAll() {
    targetsDirty_ = viewportDirty_ = streamsDirty_ = indexDirty_ = dynamicStateDirty_ = true;
    appliedPso_ = nullptr;
    appliedTopology_ = static_cast<Topology>(0);
    rootSignatureSet_ = false;
    streamOutRebind_ = HasStreamOutput(); // SO targets do not survive a new command list
    for (auto& stage : stages_) {
        stage.constantsDirty = stage.texturesDirty = stage.samplersDirty = true;
    }
}

void D3D12Context::Forget(D3D12Texture* texture) {
    for (auto& color : colors_) {
        if (color == texture) {
            color = nullptr;
            targetsDirty_ = true;
        }
    }
    if (depth_ == texture) {
        depth_ = nullptr;
        targetsDirty_ = true;
    }
    for (auto& stage : stages_) {
        for (auto& bound : stage.textures) {
            if (bound == texture) {
                bound = nullptr;
                stage.texturesDirty = true;
            }
        }
    }
}

void D3D12Context::Forget(D3D12Buffer* buffer) {
    for (auto& stream : streams_) {
        if (stream.buffer == buffer) {
            stream.buffer = nullptr;
            streamsDirty_ = true;
        }
    }
    if (indexBuffer_ == buffer) {
        indexBuffer_ = nullptr;
        indexDirty_ = true;
    }
    for (auto& stage : stages_) {
        for (auto& bound : stage.buffers) {
            if (bound == buffer) {
                bound = nullptr;
                stage.texturesDirty = true;
            }
        }
    }
    for (auto& target : streamOut_)
        if (target == buffer) {
            StopStreamOutput();
            break;
        }
}

void D3D12Context::SetRenderTargets(Texture* const* colors, std::uint32_t count,
                                    Texture* depthStencil) {
    RenderTargetRef refs[kMaxRenderTargets];
    count = (std::min)(count, kMaxRenderTargets);
    for (std::uint32_t i = 0; i < count; ++i)
        refs[i].texture = colors[i];
    SetRenderTargetRefs(refs, count, depthStencil);
}

void D3D12Context::SetRenderTargetRefs(const RenderTargetRef* colors, std::uint32_t count,
                                       Texture* depthStencil) {
    colorCount_ = (std::min)(count, kMaxRenderTargets);
    for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i) {
        colors_[i] = i < colorCount_ ? static_cast<D3D12Texture*>(colors[i].texture) : nullptr;
        colorSlices_[i] = i < colorCount_ ? colors[i].slice : 0;
        colorMips_[i] = i < colorCount_ ? colors[i].mip : 0;
    }
    depth_ = static_cast<D3D12Texture*>(depthStencil);
    targetsDirty_ = true;
    // A texture cannot be read while it is a target (D3D9 leaves it undefined).
    for (auto& stage : stages_) {
        for (auto& bound : stage.textures) {
            if (bound != nullptr &&
                (bound == depth_ ||
                 std::find(colors_, colors_ + colorCount_, bound) != colors_ + colorCount_)) {
                bound = nullptr;
            }
        }
        stage.texturesDirty = true; // slots masked as targets depend on the targets
    }
}

void D3D12Context::ClearColorRef(const RenderTargetRef& target, const float rgba[4]) {
    auto* t = static_cast<D3D12Texture*>(target.texture);
    if (t == nullptr)
        return;
    const D3D12_CPU_DESCRIPTOR_HANDLE view = device_.TextureRtv(*t, target.slice, target.mip);
    if (view.ptr == 0)
        return;
    device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    device_.list->ClearRenderTargetView(view, rgba, 0, nullptr);
}

void D3D12Context::GenerateMips(Texture* texture) {
    auto* t = static_cast<D3D12Texture*>(texture);
    if (t == nullptr || t->resource == nullptr || t->desc.mipLevels <= 1 ||
        t->desc.kind == TextureKind::Volume || (t->desc.bindFlags & BindRenderTarget) == 0 ||
        t->desc.sampleCount > 1 || IsDepthFormat(t->desc.format))
        return;
    // D3D12 has no GenerateMips: each level is drawn from a copy of the level
    // above (a copy, because one resource cannot be read and rendered at once
    // with whole-resource state tracking).
    if (device_.mipVs == nullptr) {
        static const char kVs[] =
            "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
            "V main(uint id : SV_VertexID) { V o; float2 uv = float2((id << 1) & 2, id & 2);\n"
            "  o.uv = uv; o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
        static const char kPs[] =
            "Texture2D t0 : register(t0); SamplerState s0 : register(s0);\n"
            "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target\n"
            "{ return t0.SampleLevel(s0, uv, 0); }\n";
        std::vector<std::uint8_t> vs, ps;
        std::string errors;
        if (!CompileShader(kVs, sizeof(kVs) - 1, "mipgen_vs", "main", "vs_5_0", false, &vs,
                           &errors) ||
            !CompileShader(kPs, sizeof(kPs) - 1, "mipgen_ps", "main", "ps_5_0", false, &ps,
                           &errors)) {
            DebugLog("D3D12 mip generation shaders failed: " + errors);
            return;
        }
        device_.mipVs = device_.CreateShader(ShaderStage::Vertex, vs.data(), vs.size());
        device_.mipPs = device_.CreateShader(ShaderStage::Pixel, ps.data(), ps.size());
    }
    if (device_.mipVs == nullptr || device_.mipPs == nullptr)
        return;
    auto& pipeline = device_.mipPipelines[t->desc.format];
    if (pipeline == nullptr) {
        PipelineDesc pd;
        pd.vertexShader = device_.mipVs.get();
        pd.pixelShader = device_.mipPs.get();
        pd.raster.cull = Cull::None;
        pd.depthStencil.depthEnable = false;
        pd.depthStencil.depthWrite = false;
        pd.renderTargetFormats[0] = t->desc.format;
        pd.renderTargetCount = 1;
        pd.depthStencilFormat = Format::Unknown;
        pipeline = device_.CreatePipeline(pd);
        if (pipeline == nullptr)
            return;
    }
    SamplerDesc linear;
    linear.minFilter = linear.magFilter = Filter::Linear;
    linear.addressU = linear.addressV = linear.addressW = Address::Clamp;
    const std::uint32_t slices = t->desc.kind == TextureKind::Cube ? 6u : 1u;
    for (std::uint32_t slice = 0; slice < slices; ++slice) {
        for (std::uint32_t mip = 1; mip < t->desc.mipLevels; ++mip) {
            TextureDesc td;
            td.width = (std::max)(1u, t->desc.width >> (mip - 1));
            td.height = (std::max)(1u, t->desc.height >> (mip - 1));
            td.format = t->desc.format;
            td.bindFlags = BindShaderResource;
            auto source = device_.CreateTexture(td, nullptr, 0);
            auto* s = static_cast<D3D12Texture*>(source.get());
            if (s == nullptr)
                return;
            device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            device_.Transition(s->resource.Get(), s->state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = s->resource.Get();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = 0;
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = t->resource.Get();
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src.SubresourceIndex = (mip - 1) + slice * t->desc.mipLevels;
            device_.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

            RenderTargetRef target{t, slice, mip};
            SetRenderTargetRefs(&target, 1, nullptr);
            Viewport vp;
            vp.width = static_cast<float>((std::max)(1u, t->desc.width >> mip));
            vp.height = static_cast<float>((std::max)(1u, t->desc.height >> mip));
            SetViewport(vp);
            const RECT all{0, 0, static_cast<LONG>(vp.width), static_cast<LONG>(vp.height)};
            SetScissor(all);
            SetPipeline(pipeline.get());
            for (std::uint32_t stream = 0; stream < kMaxVertexStreams; ++stream)
                SetVertexBuffer(stream, nullptr, 0, 0);
            SetTexture(ShaderStage::Pixel, 0, source.get());
            SetSampler(ShaderStage::Pixel, 0, linear);
            Draw(3, 0);
            SetTexture(ShaderStage::Pixel, 0, nullptr);
            // `source` is released here; its resource is kept until the GPU
            // has finished this frame (deferred release).
        }
    }
}

void D3D12Context::ClearColor(Texture* target, const float rgba[4]) {
    auto* t = static_cast<D3D12Texture*>(target);
    if (t == nullptr || t->rtv.ptr == 0)
        return;
    device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    device_.list->ClearRenderTargetView(t->rtv, rgba, 0, nullptr);
}

void D3D12Context::ClearDepthStencil(Texture* target, float depth, std::uint8_t stencil) {
    auto* t = static_cast<D3D12Texture*>(target);
    if (t == nullptr || t->dsv.ptr == 0)
        return;
    device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    device_.list->ClearDepthStencilView(t->dsv,
                                        D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, depth,
                                        stencil, 0, nullptr);
}

void D3D12Context::SetViewport(const Viewport& v) {
    viewport_ = {v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
    viewportDirty_ = true;
}

void D3D12Context::SetScissor(const RECT& rect) {
    scissor_ = {rect.left, rect.top, rect.right, rect.bottom};
    scissorSet_ = true;
    viewportDirty_ = true;
}

void D3D12Context::SetPipeline(Pipeline* pipeline) {
    if (HasGraphicsUavs())
        SetGraphicsUavs(GraphicsUavs{});
    if (override_.layeredTarget != nullptr || override_.viewportCount != 0)
        targetsDirty_ = viewportDirty_ = true;
    override_ = DrawOverride{};
    pipeline_ = static_cast<D3D12Pipeline*>(pipeline);
    if (pipeline_ != nullptr && pipeline_->desc.raster.scissor != appliedScissorFlag_) {
        appliedScissorFlag_ = pipeline_->desc.raster.scissor;
        viewportDirty_ = true; // the scissor rectangle depends on it
    }
    // Empty slots are filled by dimension: rebuild tables when that changes.
    if (pipeline_ != nullptr)
        for (int stage = 0; stage < kShaderStageCount; ++stage)
            if (std::memcmp(boundSrvKinds_[stage], pipeline_->srvKinds[stage], kSrvSlots) != 0) {
                std::memcpy(boundSrvKinds_[stage], pipeline_->srvKinds[stage], kSrvSlots);
                stages_[stage].texturesDirty = true;
            }
}

void D3D12Context::SetBlendFactor(const float rgba[4]) {
    if (std::memcmp(blendFactor_, rgba, sizeof(blendFactor_)) == 0)
        return;
    std::memcpy(blendFactor_, rgba, sizeof(blendFactor_));
    dynamicStateDirty_ = true;
}

void D3D12Context::SetStencilRef(std::uint32_t ref) {
    if (stencilRef_ == ref)
        return;
    stencilRef_ = ref;
    dynamicStateDirty_ = true;
}

void D3D12Context::SetVertexBuffer(std::uint32_t stream, Buffer* buffer, std::uint32_t stride,
                                   std::uint32_t offset) {
    if (stream >= kMaxVertexStreams)
        return;
    auto& s = streams_[stream];
    if (s.buffer == static_cast<D3D12Buffer*>(buffer) && s.stride == stride && s.offset == offset)
        return;
    s = {static_cast<D3D12Buffer*>(buffer), stride, offset};
    streamsDirty_ = true;
}

void D3D12Context::SetIndexBuffer(Buffer* buffer, Format format, std::uint32_t offset) {
    if (indexBuffer_ == static_cast<D3D12Buffer*>(buffer) && indexFormat_ == format &&
        indexOffset_ == offset)
        return;
    indexBuffer_ = static_cast<D3D12Buffer*>(buffer);
    indexFormat_ = format;
    indexOffset_ = offset;
    indexDirty_ = true;
}

void D3D12Context::SetConstants(ShaderStage stage, std::uint32_t startRegister,
                                const Float4* data, std::uint32_t count) {
    if (startRegister >= kMaxConstantRegisters)
        return;
    count = (std::min)(count, kMaxConstantRegisters - startRegister);
    auto& s = stages_[static_cast<int>(stage)];
    std::memcpy(&s.constants[startRegister], data, count * sizeof(Float4));
    s.constantsDirty = true;
}

void D3D12Context::SetTexture(ShaderStage stage, std::uint32_t slot, Texture* texture) {
    const std::uint32_t limit =
        stage == ShaderStage::Vertex ? kMaxVertexTextures : kMaxPixelTextures;
    if (slot >= limit)
        return;
    auto& s = stages_[static_cast<int>(stage)];
    s.textures[slot] = static_cast<D3D12Texture*>(texture);
    s.buffers[slot] = nullptr;
    s.texturesDirty = true;
}

void D3D12Context::SetShaderBuffer(ShaderStage stage, std::uint32_t slot, Buffer* buffer) {
    if (slot >= MaxStageTextures(stage) || static_cast<int>(stage) >= kShaderStageCount)
        return;
    auto& s = stages_[static_cast<int>(stage)];
    s.textures[slot] = nullptr;
    s.buffers[slot] = static_cast<D3D12Buffer*>(buffer);
    s.texturesDirty = true;
}

void D3D12Context::StopStreamOutput() {
    device_.list->SOSetTargets(0, kMaxStreamOutputs, kNoStreamOut);
    for (auto& target : streamOut_)
        target = nullptr;
}

void D3D12Context::BindStreamTargets() {
    D3D12_STREAM_OUTPUT_BUFFER_VIEW views[kMaxStreamOutputs]{};
    for (std::uint32_t i = 0; i < kMaxStreamOutputs; ++i) {
        if (streamOut_[i] == nullptr)
            continue;
        device_.Transition(streamOut_[i]->resource.Get(), streamOut_[i]->state,
                           D3D12_RESOURCE_STATE_STREAM_OUT);
        views[i] = StreamOutView(*streamOut_[i]);
    }
    device_.list->SOSetTargets(0, kMaxStreamOutputs, views);
    streamOutRebind_ = false;
}

void D3D12Context::SetStreamOutputs(Buffer* const* buffers, std::uint32_t count, bool append) {
    auto* list = device_.list.Get();
    StopStreamOutput();
    for (std::uint32_t i = 0; i < (std::min)(count, kMaxStreamOutputs); ++i) {
        auto* b = static_cast<D3D12Buffer*>(buffers[i]);
        if (b == nullptr || b->resource == nullptr || (b->desc.bindFlags & BindStreamOutput) == 0)
            continue;
        if (!append) { // zero the filled-size counter
            UploadAllocation upload = device_.AllocateUpload(8, 16);
            if (upload.cpu == nullptr)
                return;
            std::memset(upload.cpu, 0, 8);
            device_.Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyBufferRegion(b->resource.Get(), b->filledSizeOffset, upload.resource,
                                   upload.offset, 8);
        }
        streamOut_[i] = b;
    }
    if (HasStreamOutput())
        BindStreamTargets();
}

void D3D12Context::SetDrawOverride(const DrawOverride& draw) {
    override_ = draw;
    targetsDirty_ = true;
    viewportDirty_ = true;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Context::LayeredRtv(D3D12Texture& t, std::uint32_t mip) {
    if (t.desc.kind != TextureKind::Cube || mip >= t.desc.mipLevels ||
        (t.desc.bindFlags & BindRenderTarget) == 0)
        return {0};
    const std::uint32_t key = 0x10000u | mip;
    auto found = t.subRtvs.find(key);
    if (found != t.subRtvs.end())
        return found->second;
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = device_.rtvHeap.Allocate();
    if (handle.ptr == 0)
        return handle;
    D3D12_RENDER_TARGET_VIEW_DESC rd{};
    rd.Format = ToDxgi(t.desc.format);
    rd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    rd.Texture2DArray.MipSlice = mip;
    rd.Texture2DArray.ArraySize = 6;
    device_.device->CreateRenderTargetView(t.resource.Get(), &rd, handle);
    t.subRtvs.emplace(key, handle);
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Context::LayeredDsv(std::uint32_t size) {
    auto found = layeredDepthViews_.find(size);
    if (found != layeredDepthViews_.end())
        return found->second;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = rd.Height = size;
    rd.DepthOrArraySize = 6;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = rd.Format;
    clear.DepthStencil.Depth = 1.0f;
    ComPtr<ID3D12Resource> depth;
    if (FAILED(device_.device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
            __uuidof(ID3D12Resource), reinterpret_cast<void**>(depth.GetAddressOf()))))
        return {0};
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = device_.dsvHeap.Allocate();
    if (handle.ptr == 0)
        return handle;
    device_.device->CreateDepthStencilView(depth.Get(), nullptr, handle);
    device_.list->ClearDepthStencilView(handle, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                        1.0f, 0, 0, nullptr);
    layeredDepth_.push_back(std::move(depth));
    layeredDepthViews_.emplace(size, handle);
    return handle;
}

void D3D12Context::ClearLayeredTarget(Texture* target, std::uint32_t mip) {
    auto* t = static_cast<D3D12Texture*>(target);
    if (t == nullptr)
        return;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = LayeredRtv(*t, mip);
    if (rtv.ptr != 0) {
        device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float zero[4] = {};
        device_.list->ClearRenderTargetView(rtv, zero, 0, nullptr);
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = LayeredDsv((std::max)(1u, t->desc.width >> mip));
    if (dsv.ptr != 0)
        device_.list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
                                            1.0f, 0, 0, nullptr);
}

// D3D12 has no DrawAuto: a compute shader turns the filled size of the
// captured buffer into the arguments of an indirect draw.
bool D3D12Context::PrepareCapturedArgs() {
    static const char kCount[] =
        "ByteAddressBuffer Filled : register(t0);\n"
        "RWByteAddressBuffer Args : register(u0);\n"
        "cbuffer C : register(b0) { float4 Stride; };\n"
        "[numthreads(1, 1, 1)] void main() {\n"
        "    Args.Store4(0, uint4(Filled.Load(0) / (uint)Stride.x, 1, 0, 0));\n"
        "}\n";
    auto* captured = static_cast<D3D12Buffer*>(override_.capturedVertices);
    if (captured == nullptr || captured->resource == nullptr || override_.capturedStride == 0)
        return false;
    if (countShader_ == nullptr) {
        std::vector<std::uint8_t> code;
        std::string errors;
        if (!CompileShader(kCount, sizeof(kCount) - 1, "drawauto_cs", "main", "cs_5_0", false, &code,
                           &errors))
            return false;
        countShader_ = device_.CreateShader(ShaderStage::Compute, code.data(), code.size());
        BufferDesc filled;
        filled.size = 16;
        filled.bindFlags = BindShaderResource;
        countBuffer_ = device_.CreateBuffer(filled, nullptr);
        BufferDesc args;
        args.size = 16;
        args.bindFlags = BindUnorderedAccess | BindIndirectArgs;
        countArgs_ = device_.CreateBuffer(args, nullptr);
    }
    if (countShader_ == nullptr || countBuffer_ == nullptr || countArgs_ == nullptr)
        return false;
    if (IsStreamTarget(captured))
        StopStreamOutput();
    auto* filled = static_cast<D3D12Buffer*>(countBuffer_.get());
    device_.Transition(captured->resource.Get(), captured->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    device_.Transition(filled->resource.Get(), filled->state, D3D12_RESOURCE_STATE_COPY_DEST);
    device_.list->CopyBufferRegion(filled->resource.Get(), 0, captured->resource.Get(),
                                   captured->filledSizeOffset, 4);
    const Float4 stride{static_cast<float>(override_.capturedStride), 0, 0, 0};
    ComputeDispatch d;
    d.shader = countShader_.get();
    d.constants = &stride;
    d.constantCount = 1;
    d.buffers[0] = countBuffer_.get();
    d.uavBuffers[0] = countArgs_.get();
    return Dispatch(d);
}

bool D3D12Context::IssueOverride() {
    auto* args = static_cast<D3D12Buffer*>(override_.indirectArgs);
    if (override_.capturedVertices != nullptr)
        args = static_cast<D3D12Buffer*>(countArgs_.get());
    if (args == nullptr)
        return override_.capturedVertices != nullptr; // nothing to draw
    if (device_.drawSignature == nullptr) {
        D3D12_INDIRECT_ARGUMENT_DESC argument{};
        argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
        D3D12_COMMAND_SIGNATURE_DESC sd{};
        sd.ByteStride = 4 * sizeof(UINT);
        sd.NumArgumentDescs = 1;
        sd.pArgumentDescs = &argument;
        if (FAILED(device_.device->CreateCommandSignature(
                &sd, nullptr, __uuidof(ID3D12CommandSignature),
                reinterpret_cast<void**>(device_.drawSignature.GetAddressOf()))))
            return true;
    }
    device_.Transition(args->resource.Get(), args->state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    const std::uint32_t offset = override_.capturedVertices != nullptr ? 0 : override_.indirectOffset;
    auto* captured = static_cast<D3D12Buffer*>(override_.capturedVertices);
    if (captured != nullptr) {
        device_.Transition(captured->resource.Get(), captured->state,
                           D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        D3D12_VERTEX_BUFFER_VIEW view{};
        view.BufferLocation = captured->resource->GetGPUVirtualAddress();
        view.SizeInBytes = static_cast<UINT>(captured->filledSizeOffset);
        view.StrideInBytes = override_.capturedStride;
        device_.list->IASetVertexBuffers(0, 1, &view);
        streamsDirty_ = true;
    }
    device_.list->ExecuteIndirect(device_.drawSignature.Get(), 1, args->resource.Get(), offset,
                                  nullptr, 0);
    return true;
}

void D3D12Context::SetSampler(ShaderStage stage, std::uint32_t slot, const SamplerDesc& desc) {
    const std::uint32_t limit =
        stage == ShaderStage::Vertex ? kMaxVertexTextures : kMaxSamplers;
    if (slot >= limit)
        return;
    auto& s = stages_[static_cast<int>(stage)];
    if (!SameSampler(s.samplers[slot], desc)) {
        s.samplers[slot] = desc;
        s.samplersDirty = true;
    }
}

void D3D12Context::UpdateBuffer(Buffer* buffer, const void* data, std::size_t size) {
    auto* b = static_cast<D3D12Buffer*>(buffer);
    if (b == nullptr)
        return;
    size = (std::min)(size, b->desc.size);
    if (b->desc.usage == Usage::Dynamic) {
        std::memcpy(b->shadow.data(), data, size);
        b->dynamicSerial = ~0ull; // re-uploaded at the next draw that uses it
        streamsDirty_ = indexDirty_ = true;
        return;
    }
    UploadAllocation upload = device_.AllocateUpload(size, 16);
    if (upload.cpu == nullptr)
        return;
    std::memcpy(upload.cpu, data, size);
    device_.Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_COPY_DEST);
    device_.list->CopyBufferRegion(b->resource.Get(), 0, upload.resource, upload.offset, size);
    streamsDirty_ = indexDirty_ = true;
}

void D3D12Context::UpdateBufferRange(Buffer* buffer, std::size_t offset, const void* data,
                                     std::size_t size) {
    auto* b = static_cast<D3D12Buffer*>(buffer);
    if (b == nullptr || offset >= b->desc.size)
        return;
    size = (std::min)(size, b->desc.size - offset);
    if (b->desc.usage == Usage::Dynamic) {
        // The shadow copy is uploaded whole at the next draw anyway.
        std::memcpy(b->shadow.data() + offset, data, size);
        b->dynamicSerial = ~0ull;
        streamsDirty_ = indexDirty_ = true;
        return;
    }
    UploadAllocation upload = device_.AllocateUpload(size, 16);
    if (upload.cpu == nullptr)
        return;
    std::memcpy(upload.cpu, data, size);
    device_.Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_COPY_DEST);
    device_.list->CopyBufferRegion(b->resource.Get(), offset, upload.resource, upload.offset, size);
    streamsDirty_ = indexDirty_ = true;
}

void D3D12Context::UpdateTexture(Texture* texture, std::uint32_t mip, const RECT* rect,
                                 const void* data, std::uint32_t rowPitch) {
    UpdateTextureSlice(texture, 0, mip, rect, data, rowPitch, 0);
}

void D3D12Context::UpdateTextureSlice(Texture* texture, std::uint32_t slice, std::uint32_t mip,
                                      const RECT* rect, const void* data, std::uint32_t rowPitch,
                                      std::uint32_t slicePitch) {
    auto* t = static_cast<D3D12Texture*>(texture);
    if (t == nullptr || t->resource == nullptr || mip >= t->desc.mipLevels ||
        t->desc.sampleCount > 1)
        return;
    if (device_.frames[device_.frameIndex].temporaryUploadBytes >= kMaxTemporaryUploads)
        device_.WaitIdle(); // releases the temporary upload buffers
    const bool volume = t->desc.kind == TextureKind::Volume;
    const std::uint32_t depth = volume ? (std::max)(1u, t->desc.depth >> mip) : 1u;
    const std::uint32_t arraySlice = t->desc.kind == TextureKind::Cube ? (std::min)(slice, 5u) : 0u;
    const std::uint32_t mipWidth = (std::max)(1u, t->desc.width >> mip);
    const std::uint32_t mipHeight = (std::max)(1u, t->desc.height >> mip);
    RECT region{0, 0, static_cast<LONG>(mipWidth), static_cast<LONG>(mipHeight)};
    if (rect != nullptr)
        region = *rect;
    const auto width = static_cast<std::uint32_t>(region.right - region.left);
    const auto height = static_cast<std::uint32_t>(region.bottom - region.top);
    if (width == 0 || height == 0)
        return;
    const Format format = t->desc.format;
    // Footprint of the region alone (block-aligned for BC formats).
    D3D12_RESOURCE_DESC rd = t->resource->GetDesc();
    rd.Width = IsBlockCompressed(format) ? (width + 3) & ~3u : width;
    rd.Height = IsBlockCompressed(format) ? (height + 3) & ~3u : height;
    rd.DepthOrArraySize = static_cast<UINT16>(depth);
    rd.MipLevels = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_NONE;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows = 0;
    UINT64 rowSize = 0, total = 0;
    device_.device->GetCopyableFootprints(&rd, 0, 1, 0, &footprint, &rows, &rowSize, &total);
    UploadAllocation upload =
        device_.AllocateUpload(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    if (upload.cpu == nullptr)
        return;
    const std::uint32_t srcPitch = rowPitch != 0 ? rowPitch : RowPitch(format, width);
    const std::uint32_t srcRows = RowCount(format, height);
    const std::size_t srcSlicePitch =
        slicePitch != 0 ? slicePitch : static_cast<std::size_t>(srcPitch) * srcRows;
    const std::size_t copyBytes = std::min<std::size_t>(rowSize, srcPitch);
    for (std::uint32_t z = 0; z < depth; ++z)
        for (UINT y = 0; y < rows && y < srcRows; ++y)
            std::memcpy(static_cast<std::uint8_t*>(upload.cpu) +
                            (static_cast<std::size_t>(z) * rows + y) * footprint.Footprint.RowPitch,
                        static_cast<const std::uint8_t*>(data) + z * srcSlicePitch +
                            static_cast<std::size_t>(y) * srcPitch,
                        copyBytes);
    footprint.Offset = upload.offset;
    device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = t->resource.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = mip + arraySlice * t->desc.mipLevels;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = upload.resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = footprint;
    // The footprint is exactly the region (whole blocks for BC formats, whose
    // small mips are narrower than a block), so no source box is needed; an
    // unaligned box would be rejected for BC formats.
    device_.list->CopyTextureRegion(&dst, static_cast<UINT>(region.left),
                                    static_cast<UINT>(region.top), 0, &src, nullptr);
}

void D3D12Context::CopyTexture(Texture* destination, Texture* source) {
    auto* dst = static_cast<D3D12Texture*>(destination);
    auto* src = static_cast<D3D12Texture*>(source);
    if (dst == nullptr || src == nullptr || dst->resource == nullptr || src->resource == nullptr)
        return;
    // Bound render targets stay bound (D3D9 StretchRect semantics); their
    // state is transitioned back at the next draw.
    targetsDirty_ = true;
    for (auto& stage : stages_)
        stage.texturesDirty = true;
    if (src->desc.sampleCount > 1 && dst->desc.sampleCount <= 1) {
        device_.Resolve(*dst, 0, *src, 0);
    } else {
        device_.Transition(src->resource.Get(), src->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        device_.Transition(dst->resource.Get(), dst->state, D3D12_RESOURCE_STATE_COPY_DEST);
        device_.list->CopyResource(dst->resource.Get(), src->resource.Get());
    }
}

bool D3D12Context::PrepareDraw() {
    if (pipeline_ == nullptr)
        return false;
    device_.ReserveForDraw();
    auto* list = device_.list.Get();
    // The captured vertex count is computed before any graphics state is set.
    if (override_.capturedVertices != nullptr && !PrepareCapturedArgs())
        return false;
    // Same pass, new command list: keep appending (the filled-size counter lives
    // in the buffer, so the offset carries over).
    if (streamOutRebind_ && HasStreamOutput())
        BindStreamTargets();
    streamOutRebind_ = false;
    auto* layered = static_cast<D3D12Texture*>(override_.layeredTarget);

    UavBarrierIfWritten();
    const bool writes = HasGraphicsUavs();
    const auto written = [&](const void* resource) {
        for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i)
            if (resource != nullptr &&
                (graphicsUavs_.textures[i] == resource || graphicsUavs_.buffers[i] == resource))
                return true;
        return false;
    };

    // Resource state transitions first.
    for (std::uint32_t i = 0; i < colorCount_; ++i) {
        if (colors_[i] != nullptr)
            device_.Transition(colors_[i]->resource.Get(), colors_[i]->state,
                               D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (depth_ != nullptr)
        device_.Transition(depth_->resource.Get(), depth_->state,
                           D3D12_RESOURCE_STATE_DEPTH_WRITE);
    for (int stage = 0; stage < kShaderStageCount; ++stage) {
        for (auto* t : stages_[stage].textures) {
            if (t != nullptr && !IsBoundTarget(t) && !written(t) && t != layered) // targets / UAVs keep their state
                device_.Transition(t->resource.Get(), t->state,
                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        for (auto* b : stages_[stage].buffers) {
            if (b != nullptr && b->resource != nullptr && !IsStreamTarget(b) && !written(b))
                device_.Transition(b->resource.Get(), b->state,
                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    }
    const auto bufferReadState =
        D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER;
    for (auto& stream : streams_) {
        if (stream.buffer != nullptr && stream.buffer->resource != nullptr)
            device_.Transition(stream.buffer->resource.Get(), stream.buffer->state,
                               bufferReadState);
    }
    if (indexBuffer_ != nullptr && indexBuffer_->resource != nullptr)
        device_.Transition(indexBuffer_->resource.Get(), indexBuffer_->state, bufferReadState);

    if (!rootSignatureSet_) {
        list->SetGraphicsRootSignature(device_.rootSignature.Get());
        rootSignatureSet_ = true;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE layeredRtv{0}, layeredDsv{0};
    std::uint32_t layeredSize = 0;
    if (layered != nullptr) {
        layeredSize = (std::max)(1u, layered->desc.width >> override_.layeredMip);
        layeredRtv = LayeredRtv(*layered, override_.layeredMip);
        layeredDsv = LayeredDsv(layeredSize);
        if (layeredRtv.ptr == 0 || layeredDsv.ptr == 0)
            return false;
        device_.Transition(layered->resource.Get(), layered->state,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    TargetKey key{};
    key.count = colorCount_;
    for (std::uint32_t i = 0; i < colorCount_; ++i)
        key.rtv[i] = colors_[i] != nullptr ? ToDxgi(colors_[i]->desc.format) : DXGI_FORMAT_UNKNOWN;
    key.dsv = depth_ != nullptr ? ToDxgi(depth_->desc.format) : DXGI_FORMAT_UNKNOWN;
    key.samples = colorCount_ > 0 && colors_[0] != nullptr
                      ? (std::max)(1u, colors_[0]->desc.sampleCount)
                      : (depth_ != nullptr ? (std::max)(1u, depth_->desc.sampleCount) : 1u);
    if (layered != nullptr) {
        key = {};
        key.count = 1;
        key.rtv[0] = ToDxgi(layered->desc.format);
        key.dsv = DXGI_FORMAT_D24_UNORM_S8_UINT;
        key.samples = 1;
    }
    ID3D12PipelineState* pso = device_.ResolvePipeline(*pipeline_, key);
    if (pso == nullptr)
        return false;
    if (pso != appliedPso_) {
        list->SetPipelineState(pso);
        appliedPso_ = pso;
    }
    if (appliedTopology_ != pipeline_->desc.topology || pipeline_->desc.topology == Topology::PatchList3) {
        list->IASetPrimitiveTopology(
            pipeline_->desc.topology == Topology::PatchList3
                ? static_cast<D3D_PRIMITIVE_TOPOLOGY>(32 + pipeline_->desc.patchControlPoints)
                : ToD3DTopology(pipeline_->desc.topology));
        appliedTopology_ = pipeline_->desc.topology;
    }

    if (layered != nullptr) {
        list->OMSetRenderTargets(1, &layeredRtv, FALSE, &layeredDsv);
        targetsDirty_ = true; // the host's targets come back with the next draw
    } else if (targetsDirty_) {
        D3D12_CPU_DESCRIPTOR_HANDLE rtvs[kMaxRenderTargets];
        for (std::uint32_t i = 0; i < colorCount_; ++i)
            rtvs[i] = colors_[i] != nullptr
                          ? device_.TextureRtv(*colors_[i], colorSlices_[i], colorMips_[i])
                          : D3D12_CPU_DESCRIPTOR_HANDLE{0};
        list->OMSetRenderTargets(colorCount_, rtvs, FALSE,
                                 depth_ != nullptr ? &depth_->dsv : nullptr);
        targetsDirty_ = false;
    }
    if (layered != nullptr || override_.viewportCount != 0) {
        D3D12_VIEWPORT base = viewport_;
        if (layered != nullptr)
            base = {0, 0, static_cast<float>(layeredSize), static_cast<float>(layeredSize), 0, 1};
        D3D12_VIEWPORT viewports[kMaxViewports];
        D3D12_RECT scissors[kMaxViewports];
        const std::uint32_t count = (std::max)(1u, override_.viewportCount);
        for (std::uint32_t i = 0; i < count; ++i) {
            auto& v = viewports[i];
            v = base;
            if (override_.viewportCount != 0) {
                v.TopLeftX = base.TopLeftX + override_.viewports[i][0] * base.Width;
                v.TopLeftY = base.TopLeftY + override_.viewports[i][1] * base.Height;
                v.Width = override_.viewports[i][2] * base.Width;
                v.Height = override_.viewports[i][3] * base.Height;
            }
            scissors[i] = {static_cast<LONG>(v.TopLeftX), static_cast<LONG>(v.TopLeftY),
                           static_cast<LONG>(v.TopLeftX + v.Width),
                           static_cast<LONG>(v.TopLeftY + v.Height)};
        }
        list->RSSetViewports(count, viewports);
        list->RSSetScissorRects(count, scissors);
        viewportDirty_ = true;
    } else if (viewportDirty_) {
        list->RSSetViewports(1, &viewport_);
        D3D12_RECT scissor = scissor_;
        if (!pipeline_->desc.raster.scissor || !scissorSet_) {
            scissor = {static_cast<LONG>(viewport_.TopLeftX), static_cast<LONG>(viewport_.TopLeftY),
                       static_cast<LONG>(viewport_.TopLeftX + viewport_.Width),
                       static_cast<LONG>(viewport_.TopLeftY + viewport_.Height)};
        }
        list->RSSetScissorRects(1, &scissor);
        viewportDirty_ = false;
    }
    if (dynamicStateDirty_) {
        list->OMSetBlendFactor(blendFactor_);
        list->OMSetStencilRef(stencilRef_);
        dynamicStateDirty_ = false;
    }

    // Dynamic buffers are re-uploaded when their ring copy is stale.
    const auto dynamicAddress = [&](D3D12Buffer* b) -> D3D12_GPU_VIRTUAL_ADDRESS {
        if (b->resource != nullptr)
            return b->resource->GetGPUVirtualAddress();
        if (b->dynamicSerial != device_.frameSerial) {
            UploadAllocation upload = device_.AllocateUpload(b->shadow.size(), 16);
            if (upload.cpu == nullptr)
                return 0;
            std::memcpy(upload.cpu, b->shadow.data(), b->shadow.size());
            b->dynamicAddress = upload.gpu;
            b->dynamicSerial = device_.frameSerial;
            streamsDirty_ = indexDirty_ = true;
        }
        return b->dynamicAddress;
    };
    D3D12_GPU_VIRTUAL_ADDRESS streamAddresses[kMaxVertexStreams] = {};
    for (std::uint32_t i = 0; i < kMaxVertexStreams; ++i) {
        if (streams_[i].buffer != nullptr)
            streamAddresses[i] = dynamicAddress(streams_[i].buffer);
    }
    D3D12_GPU_VIRTUAL_ADDRESS indexAddress =
        indexBuffer_ != nullptr ? dynamicAddress(indexBuffer_) : 0;
    if (streamsDirty_) {
        D3D12_VERTEX_BUFFER_VIEW views[kMaxVertexStreams] = {};
        for (std::uint32_t i = 0; i < kMaxVertexStreams; ++i) {
            const auto& s = streams_[i];
            if (s.buffer == nullptr || streamAddresses[i] == 0)
                continue;
            views[i].BufferLocation = streamAddresses[i] + s.offset;
            views[i].SizeInBytes = static_cast<UINT>(s.buffer->desc.size - s.offset);
            views[i].StrideInBytes = s.stride;
        }
        list->IASetVertexBuffers(0, kMaxVertexStreams, views);
        streamsDirty_ = false;
    }
    if (indexDirty_ && indexBuffer_ != nullptr && indexAddress != 0) {
        D3D12_INDEX_BUFFER_VIEW view{};
        view.BufferLocation = indexAddress + indexOffset_;
        view.SizeInBytes = static_cast<UINT>(indexBuffer_->desc.size - indexOffset_);
        view.Format = ToDxgi(indexFormat_);
        list->IASetIndexBuffer(&view);
        indexDirty_ = false;
    }

    for (int stage = 0; stage < kShaderStageCount; ++stage) {
        auto& s = stages_[stage];
        // Optional stages bind only when the pipeline uses them (they stay
        // dirty until then).
        if ((stage == 2 && pipeline_->desc.geometryShader == nullptr) ||
            (stage == 3 && pipeline_->desc.hullShader == nullptr) ||
            (stage == 4 && pipeline_->desc.domainShader == nullptr))
            continue;
        const std::uint32_t slots = MaxStageTextures(static_cast<ShaderStage>(stage));
        if (s.constantsDirty) {
            UploadAllocation upload =
                device_.AllocateUpload(kConstantBytes, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
            if (upload.cpu == nullptr)
                return false;
            std::memcpy(upload.cpu, s.constants, kConstantBytes);
            s.constantAddress = upload.gpu;
            list->SetGraphicsRootConstantBufferView(RootCbv(stage), upload.gpu);
            s.constantsDirty = false;
        }
        if (s.texturesDirty || writes) {
            D3D12_CPU_DESCRIPTOR_HANDLE cpu;
            D3D12_GPU_DESCRIPTOR_HANDLE gpu;
            if (!device_.AllocateDescriptors(slots, &cpu, &gpu))
                return false;
            for (std::uint32_t i = 0; i < slots; ++i) {
                D3D12_CPU_DESCRIPTOR_HANDLE dst{cpu.ptr + static_cast<SIZE_T>(i) * device_.srvIncrement};
                const auto* t = s.textures[i];
                const auto* buffer = s.buffers[i];
                device_.device->CopyDescriptorsSimple(
                    1, dst,
                    buffer != nullptr && buffer->srv.ptr != 0 && !written(buffer) ? buffer->srv
                    : t != nullptr && t->srv.ptr != 0 && !IsBoundTarget(t) && !written(t) &&
                            t != override_.layeredTarget
                        ? t->srv
                        : device_.nullSrvs[i < kSrvSlots ? boundSrvKinds_[stage][i] : kSrv2D],
                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            }
            s.textureTable = gpu;
            list->SetGraphicsRootDescriptorTable(RootSrvTable(stage), gpu);
            s.texturesDirty = writes; // the slots nulled for this draw come back
        }
        if (s.samplersDirty) {
            s.samplerTable = device_.SamplerTable(s.samplers, (std::min)(slots, kMaxSamplers));
            list->SetGraphicsRootDescriptorTable(RootSamplerTable(stage), s.samplerTable);
            s.samplersDirty = false;
        }
    }
    if (writes && !BindGraphicsUavs())
        return false;
    return true;
}

bool D3D12Context::HasGraphicsUavs() const {
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i)
        if (graphicsUavs_.textures[i] != nullptr || graphicsUavs_.buffers[i] != nullptr)
            return true;
    return false;
}

// Writes of the graphics stages become visible to whatever runs next.
void D3D12Context::UavBarrierIfWritten() {
    if (!graphicsUavWritten_)
        return;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    device_.list->ResourceBarrier(1, &barrier);
    graphicsUavWritten_ = false;
}

// Transitions the resources of SetGraphicsUavs and binds their table.
bool D3D12Context::BindGraphicsUavs() {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    if (!device_.AllocateDescriptors(kMaxComputeUavs, &cpu, &gpu))
        return false;
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE src = device_.nullUav;
        if (auto* b = static_cast<D3D12Buffer*>(graphicsUavs_.buffers[i])) {
            if (b->uav.ptr == 0)
                return false;
            src = b->uav;
            device_.Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (b->counter != nullptr)
                device_.Transition(b->counter.Get(), b->counterState,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        } else if (auto* t = static_cast<D3D12Texture*>(graphicsUavs_.textures[i])) {
            src = device_.TextureUav(*t, graphicsUavs_.mips[i]);
            if (src.ptr == 0)
                return false;
            device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE dst{cpu.ptr + static_cast<SIZE_T>(i) * device_.srvIncrement};
        device_.device->CopyDescriptorsSimple(1, dst, src, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    device_.list->SetGraphicsRootDescriptorTable(kRootUavTable, gpu);
    graphicsUavWritten_ = true; // barrier before the next draw / dispatch
    return true;
}

void D3D12Context::SetGraphicsUavs(const GraphicsUavs& uavs) {
    graphicsUavs_ = uavs;
    for (int stage = 0; stage < kShaderStageCount; ++stage)
        stages_[stage].texturesDirty = true;
}

bool D3D12Context::ResetCounter(Buffer* buffer) {
    auto* b = static_cast<D3D12Buffer*>(buffer);
    if (b == nullptr || b->counter == nullptr)
        return false;
    UploadAllocation zero = device_.AllocateUpload(4, 16);
    if (zero.cpu == nullptr)
        return false;
    std::memset(zero.cpu, 0, 4);
    device_.Transition(b->counter.Get(), b->counterState, D3D12_RESOURCE_STATE_COPY_DEST);
    device_.list->CopyBufferRegion(b->counter.Get(), 0, zero.resource, zero.offset, 4);
    return true;
}

bool D3D12Context::Dispatch(const ComputeDispatch& d) {
    auto* shader = static_cast<D3D12Shader*>(d.shader);
    if (shader == nullptr || shader->stage != ShaderStage::Compute)
        return false;
    device_.ReserveForDraw(); // may start a new command list: before recording anything
    ID3D12PipelineState* pso = device_.ComputePipeline(*shader);
    if (pso == nullptr)
        return false;
    auto* list = device_.list.Get();
    UavBarrierIfWritten();
    const auto isUav = [&](const Texture* t) {
        for (Texture* u : d.uavs)
            if (u != nullptr && u == t)
                return true;
        return false;
    };
    if (HasStreamOutput()) // a stream-output target may be read or written below
        StopStreamOutput();
    const auto isUavBuffer = [&](const Buffer* b) {
        for (Buffer* u : d.uavBuffers)
            if (u != nullptr && u == b)
                return true;
        return false;
    };
    D3D12_CPU_DESCRIPTOR_HANDLE uavViews[kMaxComputeUavs];
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i) {
        uavViews[i] = device_.nullUav;
        if (auto* b = static_cast<D3D12Buffer*>(d.uavBuffers[i])) {
            if (b->uav.ptr == 0)
                return false;
            uavViews[i] = b->uav;
            device_.Transition(b->resource.Get(), b->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (b->counter != nullptr) {
                if ((d.resetCounters >> i) & 1u) {
                    UploadAllocation zero = device_.AllocateUpload(4, 16);
                    if (zero.cpu == nullptr)
                        return false;
                    std::memset(zero.cpu, 0, 4);
                    device_.Transition(b->counter.Get(), b->counterState,
                                       D3D12_RESOURCE_STATE_COPY_DEST);
                    list->CopyBufferRegion(b->counter.Get(), 0, zero.resource, zero.offset, 4);
                }
                device_.Transition(b->counter.Get(), b->counterState,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            continue;
        }
        auto* t = static_cast<D3D12Texture*>(d.uavs[i]);
        if (t == nullptr)
            continue;
        uavViews[i] = device_.TextureUav(*t, d.uavMips[i]);
        if (uavViews[i].ptr == 0)
            return false;
        device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    for (Texture* texture : d.textures) {
        auto* t = static_cast<D3D12Texture*>(texture);
        if (t != nullptr && !isUav(t))
            device_.Transition(t->resource.Get(), t->state,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    for (Buffer* buffer : d.buffers) {
        auto* b = static_cast<D3D12Buffer*>(buffer);
        if (b != nullptr && b->resource != nullptr && !isUavBuffer(b))
            device_.Transition(b->resource.Get(), b->state,
                               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    if (!device_.AllocateDescriptors(kMaxPixelTextures + kMaxComputeUavs, &cpu, &gpu))
        return false;
    for (std::uint32_t i = 0; i < kMaxPixelTextures + kMaxComputeUavs; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE dst{cpu.ptr + static_cast<SIZE_T>(i) * device_.srvIncrement};
        D3D12_CPU_DESCRIPTOR_HANDLE src;
        if (i < kMaxPixelTextures) {
            const auto* t = static_cast<D3D12Texture*>(d.textures[i]);
            const auto* b = static_cast<D3D12Buffer*>(d.buffers[i]);
            src = b != nullptr && b->srv.ptr != 0 && !isUavBuffer(b) ? b->srv
                  : t != nullptr && t->srv.ptr != 0 && !isUav(t)
                      ? t->srv
                      : device_.nullSrvs[i < kSrvSlots ? shader->srvKinds[i] : kSrv2D];
        } else {
            src = uavViews[i - kMaxPixelTextures];
        }
        device_.device->CopyDescriptorsSimple(1, dst, src, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    D3D12_GPU_DESCRIPTOR_HANDLE uavTable{gpu.ptr + static_cast<UINT64>(kMaxPixelTextures) * device_.srvIncrement};
    const D3D12_GPU_DESCRIPTOR_HANDLE samplerTable = device_.SamplerTable(d.samplers, kMaxSamplers);

    list->SetComputeRootSignature(device_.computeRootSignature.Get());
    list->SetPipelineState(pso);
    appliedPso_ = nullptr; // the next draw sets its graphics PSO again
    UploadAllocation upload =
        device_.AllocateUpload(kConstantBytes, D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (upload.cpu == nullptr)
        return false;
    std::memset(upload.cpu, 0, kConstantBytes);
    if (d.constants != nullptr)
        std::memcpy(upload.cpu, d.constants,
                    (std::min)(d.constantCount, kMaxConstantRegisters) * sizeof(Float4));
    list->SetComputeRootConstantBufferView(0, upload.gpu);
    list->SetComputeRootDescriptorTable(1, gpu);
    list->SetComputeRootDescriptorTable(2, samplerTable);
    list->SetComputeRootDescriptorTable(3, uavTable);
    auto* args = static_cast<D3D12Buffer*>(d.indirectArgs);
    if (args != nullptr) {
        if (device_.dispatchSignature == nullptr) {
            D3D12_INDIRECT_ARGUMENT_DESC argument{};
            argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            D3D12_COMMAND_SIGNATURE_DESC sd{};
            sd.ByteStride = 3 * sizeof(UINT);
            sd.NumArgumentDescs = 1;
            sd.pArgumentDescs = &argument;
            if (FAILED(device_.device->CreateCommandSignature(
                    &sd, nullptr, __uuidof(ID3D12CommandSignature),
                    reinterpret_cast<void**>(device_.dispatchSignature.GetAddressOf()))))
                return false;
        }
        device_.Transition(args->resource.Get(), args->state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }
    for (std::uint32_t n = 0; n < (std::max)(1u, d.iterations); ++n) {
    if (args != nullptr)
        list->ExecuteIndirect(device_.dispatchSignature.Get(), 1, args->resource.Get(),
                              d.indirectOffset, nullptr, 0);
    else
        list->Dispatch(d.groups[0], d.groups[1], d.groups[2]);
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i) {
        ID3D12Resource* written = d.uavBuffers[i] != nullptr
                                      ? static_cast<D3D12Buffer*>(d.uavBuffers[i])->resource.Get()
                                  : d.uavs[i] != nullptr ? static_cast<D3D12Texture*>(d.uavs[i])->resource.Get()
                                                         : nullptr;
        if (written == nullptr)
            continue;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = written;
        list->ResourceBarrier(1, &barrier);
        if (auto* b = static_cast<D3D12Buffer*>(d.uavBuffers[i]); b != nullptr && b->counter != nullptr) {
            barrier.UAV.pResource = b->counter.Get();
            list->ResourceBarrier(1, &barrier);
        }
    }
    } // iterations
    return true;
}

bool D3D12Context::CopyCounter(Buffer* source, Buffer* target, std::uint32_t offset) {
    auto* s = static_cast<D3D12Buffer*>(source);
    auto* t = static_cast<D3D12Buffer*>(target);
    if (s == nullptr || t == nullptr || s->counter == nullptr || t->resource == nullptr ||
        offset + 4 > t->desc.size)
        return false;
    device_.Transition(s->counter.Get(), s->counterState, D3D12_RESOURCE_STATE_COPY_SOURCE);
    device_.Transition(t->resource.Get(), t->state, D3D12_RESOURCE_STATE_COPY_DEST);
    device_.list->CopyBufferRegion(t->resource.Get(), offset, s->counter.Get(), 0, 4);
    return true;
}

void D3D12Context::Draw(std::uint32_t vertexCount, std::uint32_t startVertex) {
    if (PrepareDraw() && !IssueOverride())
        device_.list->DrawInstanced(vertexCount, 1, startVertex, 0);
}

void D3D12Context::DrawIndexed(std::uint32_t indexCount, std::uint32_t startIndex,
                               std::int32_t baseVertex) {
    if (PrepareDraw() && !IssueOverride())
        device_.list->DrawIndexedInstanced(indexCount, 1, startIndex, baseVertex, 0);
}

bool D3D12Context::EnsureTimingResources() {
    if (timingHeap_ != nullptr)
        return true;
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kTimingFrames * kMaxTimings * 2;
    if (FAILED(device_.device->CreateQueryHeap(&qd, __uuidof(ID3D12QueryHeap),
                                               reinterpret_cast<void**>(timingHeap_.GetAddressOf()))))
        return false;
    const auto heap = HeapProps(D3D12_HEAP_TYPE_READBACK);
    const auto rd = BufferResourceDesc(static_cast<UINT64>(qd.Count) * 8);
    if (FAILED(device_.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd,
                                                       D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                       __uuidof(ID3D12Resource),
                                                       reinterpret_cast<void**>(timingReadback_.GetAddressOf())))) {
        timingHeap_.Reset();
        return false;
    }
    return true;
}

void D3D12Context::BeginTiming(const char* label) {
    if (!timingEnabled_)
        return;
    EndTiming();
    const std::uint32_t slot = timingIndex_;
    if (timingAge_[slot] != 0 || timingCount_[slot] >= kMaxTimings || !EnsureTimingResources())
        return;
    auto& labels = timingLabels_[slot];
    if (labels.size() <= timingCount_[slot])
        labels.resize(timingCount_[slot] + 1);
    labels[timingCount_[slot]] = label != nullptr ? label : "";
    device_.list->EndQuery(timingHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                           (slot * kMaxTimings + timingCount_[slot]) * 2);
    timingOpen_ = true;
}

void D3D12Context::EndTiming() {
    if (!timingOpen_)
        return;
    const std::uint32_t slot = timingIndex_;
    device_.list->EndQuery(timingHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                           (slot * kMaxTimings + timingCount_[slot]) * 2 + 1);
    ++timingCount_[slot];
    timingOpen_ = false;
}

void D3D12Context::EndTimingFrame() {
    EndTiming();
    const std::uint32_t slot = timingIndex_;
    if (timingCount_[slot] > 0 && timingAge_[slot] == 0) {
        const UINT first = slot * kMaxTimings * 2;
        device_.list->ResolveQueryData(timingHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first,
                                       timingCount_[slot] * 2, timingReadback_.Get(),
                                       static_cast<UINT64>(first) * 8);
        timingAge_[slot] = 1;
        timingIndex_ = (timingIndex_ + 1) % kTimingFrames;
    }
    // A slot resolved kFrameCount + 1 frames ago has executed: frame N
    // starts only after frame N - kFrameCount finished on the GPU.
    UINT64 frequency = 0;
    for (std::uint32_t k = 0; k < kTimingFrames; ++k) {
        if (timingAge_[k] == 0)
            continue;
        if (timingAge_[k]++ <= kFrameCount + 1)
            continue;
        if (frequency == 0 && FAILED(device_.queue->GetTimestampFrequency(&frequency)))
            frequency = 0;
        const UINT first = k * kMaxTimings * 2;
        D3D12_RANGE range{static_cast<SIZE_T>(first) * 8,
                          static_cast<SIZE_T>(first + timingCount_[k] * 2) * 8};
        void* mapped = nullptr;
        if (frequency != 0 && SUCCEEDED(timingReadback_->Map(0, &range, &mapped))) {
            const auto* t = reinterpret_cast<const UINT64*>(static_cast<std::uint8_t*>(mapped) + range.Begin);
            latestTimings_.clear();
            for (std::uint32_t i = 0; i < timingCount_[k]; ++i)
                latestTimings_.push_back({timingLabels_[k][i],
                                          t[2 * i + 1] > t[2 * i] ? (t[2 * i + 1] - t[2 * i]) * 1000.0 / frequency : 0.0});
            D3D12_RANGE none{0, 0};
            timingReadback_->Unmap(0, &none);
            latestReady_ = true;
        }
        timingAge_[k] = 0;
        timingCount_[k] = 0;
    }
}

bool D3D12Context::LatestTimings(std::vector<GpuTiming>* out) {
    if (!latestReady_)
        return false;
    *out = latestTimings_;
    latestReady_ = false;
    return true;
}

void D3D12Context::DrawIndexedInstanced(std::uint32_t indexCount, std::uint32_t instanceCount,
                                        std::uint32_t startIndex, std::int32_t baseVertex) {
    if (PrepareDraw() && !IssueOverride())
        device_.list->DrawIndexedInstanced(indexCount, instanceCount, startIndex, baseVertex, 0);
}

void D3D12Context::CopyTextureSubresource(Texture* destination, std::uint32_t destSlice,
                                          std::uint32_t destMip, Texture* source,
                                          std::uint32_t sourceSlice, std::uint32_t sourceMip) {
    auto* dst = static_cast<D3D12Texture*>(destination);
    auto* src = static_cast<D3D12Texture*>(source);
    if (dst == nullptr || src == nullptr || dst->resource == nullptr || src->resource == nullptr)
        return;
    targetsDirty_ = true;
    for (auto& stage : stages_)
        stage.texturesDirty = true;
    const UINT d = destMip + destSlice * dst->desc.mipLevels;
    const UINT s = sourceMip + sourceSlice * src->desc.mipLevels;
    if (src->desc.sampleCount > 1 && dst->desc.sampleCount <= 1) {
        device_.Resolve(*dst, d, *src, s);
        return;
    }
    device_.Transition(src->resource.Get(), src->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    device_.Transition(dst->resource.Get(), dst->state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to{}, from{};
    to.pResource = dst->resource.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = d;
    from.pResource = src->resource.Get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from.SubresourceIndex = s;
    device_.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
}

} // namespace

std::unique_ptr<Device> CreateD3D12Device(const DeviceOptions& options, std::string* error) {
    auto result = std::make_unique<D3D12Device>();
    if (!result->Initialize(options, error))
        return nullptr;
    return result;
}

} // namespace mikudancestudio::rhi

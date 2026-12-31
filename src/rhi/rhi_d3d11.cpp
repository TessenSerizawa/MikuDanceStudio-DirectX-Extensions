// ===========================================================================
// MikuDanceStudio RHI - Direct3D 11 backend
// ===========================================================================
// Immediate-context implementation.  D3D9-style c-register constants are
// kept in a CPU shadow per stage and uploaded to one dynamic cbuffer (b0)
// right before each draw when dirty.  Blend/raster/depth state objects and
// samplers are cached by value.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <dxgi1_6.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <map>
#include <cstring>
#include <iterator>
#include <unordered_map>

#include "rhi_dxgi.hpp"

namespace mikudancestudio::rhi {
namespace {

using Microsoft::WRL::ComPtr;
using namespace detail;

class D3D11Buffer final : public Buffer {
public:
    BufferDesc desc;
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> srv;   // StructuredBuffer / ByteAddressBuffer
    ComPtr<ID3D11UnorderedAccessView> uav;  // RW variants
    const BufferDesc& Desc() const override { return desc; }
};

class D3D11Texture final : public Texture {
public:
    TextureDesc desc;
    ID3D11Device* device = nullptr;  // for views created on demand
    ComPtr<ID3D11Texture2D> texture; // 2D and cube
    ComPtr<ID3D11Texture3D> volume;  // TextureKind::Volume
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv; // slice 0, mip 0
    ComPtr<ID3D11DepthStencilView> dsv;
    std::map<std::uint32_t, ComPtr<ID3D11RenderTargetView>> subRtvs; // (slice << 8) | mip
    std::map<std::uint32_t, ComPtr<ID3D11UnorderedAccessView>> uavs; // per mip (compute)
    const TextureDesc& Desc() const override { return desc; }
    std::map<std::uint32_t, ComPtr<ID3D11RenderTargetView>> arrayRtvs; // all faces, per mip
    ID3D11UnorderedAccessView* Uav(std::uint32_t mip) {
        if (Resource() == nullptr || device == nullptr || mip >= desc.mipLevels ||
            (desc.bindFlags & BindUnorderedAccess) == 0)
            return nullptr;
        auto& view = uavs[mip];
        if (view == nullptr) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = ToDxgi(desc.format);
            if (desc.kind == TextureKind::Volume) {
                ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
                ud.Texture3D.MipSlice = mip;
                ud.Texture3D.WSize = static_cast<UINT>(-1);
            } else if (desc.kind == TextureKind::Cube) {
                ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
                ud.Texture2DArray.MipSlice = mip;
                ud.Texture2DArray.ArraySize = 6;
            } else {
                ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                ud.Texture2D.MipSlice = mip;
            }
            device->CreateUnorderedAccessView(Resource(), &ud, &view);
        }
        return view.Get();
    }
    ID3D11Resource* Resource() const {
        return volume != nullptr ? static_cast<ID3D11Resource*>(volume.Get()) : texture.Get();
    }
    UINT Slices() const { return desc.kind == TextureKind::Cube ? 6u : 1u; }
    // Render-target view of one face / mip (cached; slice 0 mip 0 is `rtv`).
    ID3D11RenderTargetView* Rtv(std::uint32_t slice, std::uint32_t mip) {
        if (slice == 0 && mip == 0)
            return rtv.Get();
        if (texture == nullptr || device == nullptr || slice >= Slices() || mip >= desc.mipLevels ||
            (desc.bindFlags & BindRenderTarget) == 0)
            return nullptr;
        auto& view = subRtvs[(slice << 8) | mip];
        if (view == nullptr) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = ToDxgi(desc.format);
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rd.Texture2DArray.MipSlice = mip;
            rd.Texture2DArray.FirstArraySlice = slice;
            rd.Texture2DArray.ArraySize = 1;
            device->CreateRenderTargetView(texture.Get(), &rd, &view);
        }
        return view.Get();
    }
};

class D3D11Shader final : public Shader {
public:
    ShaderStage stage = ShaderStage::Vertex;
    std::vector<std::uint8_t> bytecode;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11GeometryShader> gs;
    ComPtr<ID3D11HullShader> hs;
    ComPtr<ID3D11DomainShader> ds;
    ComPtr<ID3D11ComputeShader> cs;
    ShaderStage Stage() const override { return stage; }
    const std::vector<std::uint8_t>& Bytecode() const override { return bytecode; }
};

class D3D11Pipeline final : public Pipeline {
public:
    // Told apart by number: an address can come back.
    const std::uint64_t serial = [] {
        static std::atomic<std::uint64_t> last{0};
        return ++last;
    }();
    PipelineDesc desc;
    ComPtr<ID3D11InputLayout> inputLayout;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11DepthStencilState> depth;
    ComPtr<ID3D11GeometryShader> streamOutGs; // stream-output variant of the GS / VS / DS
    const PipelineDesc& Desc() const override { return desc; }
};

class D3D11Device;

class D3D11SwapChain final : public SwapChain {
public:
    D3D11Device* owner = nullptr;
    ComPtr<IDXGISwapChain1> swapChain;
    D3D11Texture backBuffer;
    Texture* BackBuffer() override { return &backBuffer; }
    void Present(std::uint32_t syncInterval) override;
    bool Resize(std::uint32_t width, std::uint32_t height) override;
    bool AcquireBackBuffer();
    bool Lost() const override { return lost; }
    bool lost = false;
    bool SetColorSpaceScRgb() override {
        ComPtr<IDXGISwapChain3> sc3;
        return SUCCEEDED(swapChain.As(&sc3)) &&
               SUCCEEDED(sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709));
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
};

struct ConstantShadow {
    Float4 registers[kMaxConstantRegisters] = {};
    std::uint32_t highWater = 0; // registers [0, highWater) are meaningful
    bool dirty = true;
};

class D3D11Context final : public Context {
public:
    explicit D3D11Context(D3D11Device& device) : device_(device) {}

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
    void Draw(std::uint32_t vertexCount, std::uint32_t startVertex) override;
    void DrawIndexed(std::uint32_t indexCount, std::uint32_t startIndex,
                     std::int32_t baseVertex) override;

    void UnbindTexture(D3D11Texture* texture);
    bool Dispatch(const ComputeDispatch& dispatch) override;
    bool CopyCounter(Buffer* source, Buffer* target, std::uint32_t offset) override;
    void SetGraphicsUavs(const GraphicsUavs& uavs) override;
    bool ResetCounter(Buffer* buffer) override;
    void SetShaderBuffer(ShaderStage stage, std::uint32_t slot, Buffer* buffer) override;
    void SetStreamOutputs(Buffer* const* buffers, std::uint32_t count, bool append) override;
    void SetDrawOverride(const DrawOverride& draw) override { override_ = draw; }
    void ClearLayeredTarget(Texture* target, std::uint32_t mip) override;

    void SetTimingEnabled(bool enabled) override { timingEnabled_ = enabled; }
    void BeginTiming(const char* label) override;
    void EndTiming() override;
    void EndTimingFrame() override;
    bool LatestTimings(std::vector<GpuTiming>* out) override;

private:
    static constexpr std::uint32_t kTimingFrames = 4, kMaxTimings = 256;
    struct TimingFrame {
        ComPtr<ID3D11Query> disjoint;
        std::vector<ComPtr<ID3D11Query>> stamps; // begin, end per section
        std::vector<std::string> labels;
        std::uint32_t count = 0;
        bool begun = false, pending = false;
    };
    void PollTimings();
    bool timingEnabled_ = false, timingOpen_ = false;
    TimingFrame timing_[kTimingFrames];
    std::uint32_t timingIndex_ = 0;
    std::vector<GpuTiming> latestTimings_;
    bool latestReady_ = false;
    void FlushConstants();

    D3D11Device& device_;
    D3D11Pipeline* pipeline_ = nullptr; // valid only inside SetPipeline
    // Held so SetBlendFactor / SetStencilRef stay safe after the pipeline that
    // set these states has been destroyed (an effect released or reloaded).
    ComPtr<ID3D11BlendState> boundBlend_;
    ComPtr<ID3D11DepthStencilState> boundDepth_;
    float blendFactor_[4] = {0, 0, 0, 0};
    std::uint32_t stencilRef_ = 0;
    // What the input assembler has.  It holds a reference, so an address cannot
    // come back as another buffer; writing a buffer unbinds it (ForgetInputs).
    struct InputStream {
        ID3D11Buffer* buffer = nullptr;
        UINT stride = 0, offset = 0;
        bool known = false;
    };
    InputStream inputs_[kMaxVertexStreams];
    InputStream indexInput_; // stride: the format
    void ForgetInputs() {
        for (auto& input : inputs_)
            input.known = false;
        indexInput_.known = false;
    }
    std::uint64_t appliedPipeline_ = 0; // serial
    ConstantShadow constants_[kShaderStageCount];
    ComPtr<ID3D11Buffer> constantBuffers_[kShaderStageCount];
    ComPtr<ID3D11Buffer> computeConstants_;
    D3D11Texture* boundTextures_[kShaderStageCount][kMaxPixelTextures] = {};
    void BindGraphicsUavs(bool bind);
    // Targets, viewports and UAVs of the current draw, restored after it.
    bool BeginDraw();
    void EndDraw();
    // True when the draw override replaced the caller's draw.
    bool IssueOverride();
    ID3D11RenderTargetView* LayeredRtv(D3D11Texture& texture, std::uint32_t mip);
    ID3D11DepthStencilView* LayeredDsv(std::uint32_t size);
    DrawOverride override_;
    std::map<std::uint32_t, ComPtr<ID3D11DepthStencilView>> layeredDepth_; // by cube size
    ComPtr<ID3D11RenderTargetView> savedColors_[kMaxRenderTargets];
    ComPtr<ID3D11DepthStencilView> savedDepth_;
    D3D11_VIEWPORT savedViewport_{};
    D3D11_RECT savedScissor_{};
    bool viewportChanged_ = false, targetsChanged_ = false;
    GraphicsUavs graphicsUavs_;
    std::uint32_t uavStart_ = 0, uavEnd_ = 0;
};

class D3D11Device final : public Device {
public:
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    // Averages the samples of `source` into subresource `d` of `target`.
    void Resolve(ID3D11Resource* target, UINT d, ID3D11Resource* source, UINT s, const TextureDesc& desc);
    ComPtr<ID3D11Texture2D> resolveTarget; // sRGB resolves go through this one
    ComPtr<IDXGIFactory2> factory;
    std::string description;
    std::unique_ptr<D3D11Context> immediate;
    std::unordered_map<std::uint64_t, ComPtr<ID3D11SamplerState>> samplerCache;

    Backend GetBackend() const override { return Backend::D3D11; }
    const char* Description() const override { return description.c_str(); }
    std::string RemovedReason() override {
        const HRESULT hr = device->GetDeviceRemovedReason();
        return hr == S_OK ? std::string() : "D3D11: " + RemovedReasonName(hr);
    }
    std::uint32_t MaxShaderModel() const override { return 0x50; }
    std::uint32_t MaxSampleCount(Format format) const override {
        std::uint32_t best = 1;
        for (UINT count = 2; count <= 8; count *= 2) {
            UINT quality = 0;
            if (SUCCEEDED(device->CheckMultisampleQualityLevels(ToDxgi(format), count, &quality)) &&
                quality > 0)
                best = count;
        }
        return best;
    }

    std::unique_ptr<Buffer> CreateBuffer(const BufferDesc& desc, const void* initialData) override;
    std::unique_ptr<Texture> CreateTexture(const TextureDesc& desc, const void* initialData,
                                           std::uint32_t rowPitch) override;
    std::unique_ptr<Shader> CreateShader(ShaderStage stage, const void* bytecode,
                                         std::size_t size) override;
    std::unique_ptr<Pipeline> CreatePipeline(const PipelineDesc& desc) override;
    std::unique_ptr<SwapChain> CreateSwapChain(HWND hwnd, std::uint32_t width,
                                               std::uint32_t height, Format format) override;
    Context& ImmediateContext() override { return *immediate; }
    void Flush() override { context->Flush(); }
    void WaitIdle() override;
    bool ReadTexture(Texture* texture, std::vector<std::uint8_t>* out) override;
    bool ReadBuffer(Buffer* buffer, std::vector<std::uint8_t>* out) override;

    ID3D11SamplerState* Sampler(const SamplerDesc& desc);
    bool CreateViews(D3D11Texture& texture);
};

// ---- device ------------------------------------------------------------------

std::unique_ptr<Buffer> D3D11Device::CreateBuffer(const BufferDesc& desc,
                                                  const void* initialData) {
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>((desc.size + 15) & ~std::size_t(15));
    if (desc.bindFlags & BindVertex)
        bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
    if (desc.bindFlags & BindIndex)
        bd.BindFlags |= D3D11_BIND_INDEX_BUFFER;
    const bool views = (desc.bindFlags & (BindShaderResource | BindUnorderedAccess)) != 0;
    if (desc.bindFlags & BindShaderResource)
        bd.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    if (desc.bindFlags & BindUnorderedAccess)
        bd.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
    if (desc.bindFlags & BindStreamOutput)
        bd.BindFlags |= D3D11_BIND_STREAM_OUTPUT;
    if (views) {
        bd.ByteWidth = static_cast<UINT>((desc.size + 3) & ~std::size_t(3));
        if (desc.format != Format::Unknown) {
            bd.MiscFlags = 0; // typed views
        } else if (desc.structureStride != 0) {
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            bd.StructureByteStride = desc.structureStride;
            bd.ByteWidth = static_cast<UINT>(desc.size / desc.structureStride * desc.structureStride);
        } else {
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        }
    }
    if (desc.bindFlags & BindIndirectArgs)
        bd.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    switch (desc.usage) {
    case Usage::Dynamic:
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        break;
    case Usage::Immutable:
        bd.Usage = initialData != nullptr ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
        break;
    case Usage::Default:
        bd.Usage = D3D11_USAGE_DEFAULT;
        break;
    }
    std::vector<std::uint8_t> padded;
    D3D11_SUBRESOURCE_DATA init{};
    if (initialData != nullptr) {
        padded.assign(bd.ByteWidth, 0);
        std::memcpy(padded.data(), initialData, desc.size);
        init.pSysMem = padded.data();
    }
    auto result = std::make_unique<D3D11Buffer>();
    result->desc = desc;
    HRESULT hr = device->CreateBuffer(&bd, initialData != nullptr ? &init : nullptr, &result->buffer);
    if (FAILED(hr) && (bd.BindFlags & D3D11_BIND_STREAM_OUTPUT) && (bd.BindFlags & D3D11_BIND_UNORDERED_ACCESS)) {
        // D3D11 refuses stream-output buffers that are also UAVs: keep the
        // stream output and the shader-resource view (Desc() shows the drop).
        bd.BindFlags &= ~static_cast<UINT>(D3D11_BIND_UNORDERED_ACCESS);
        result->desc.bindFlags &= ~static_cast<std::uint32_t>(BindUnorderedAccess);
        hr = device->CreateBuffer(&bd, initialData != nullptr ? &init : nullptr, &result->buffer);
    }
    if (FAILED(hr)) {
        char text[128];
        std::snprintf(text, sizeof(text), "D3D11 CreateBuffer failed (bind 0x%X, misc 0x%X): 0x%08lX",
                      bd.BindFlags, bd.MiscFlags, static_cast<unsigned long>(hr));
        DebugLog(text);
        return nullptr;
    }
    const bool typed = desc.format != Format::Unknown;
    const bool structured = !typed && desc.structureStride != 0;
    const UINT elements = typed        ? static_cast<UINT>(desc.size / FormatSize(desc.format))
                          : structured ? bd.ByteWidth / desc.structureStride
                                       : bd.ByteWidth / 4;
    if (desc.bindFlags & BindShaderResource) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        sd.BufferEx.NumElements = elements;
        sd.BufferEx.Flags = structured ? 0 : D3D11_BUFFEREX_SRV_FLAG_RAW;
        if (typed) {
            sd.Format = ToDxgi(desc.format);
            sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            sd.Buffer.FirstElement = 0;
            sd.Buffer.NumElements = elements;
        }
        if (FAILED(device->CreateShaderResourceView(result->buffer.Get(), &sd, &result->srv)))
            return nullptr;
    }
    if (result->desc.bindFlags & BindUnorderedAccess) {
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = elements;
        ud.Buffer.Flags = structured ? 0 : D3D11_BUFFER_UAV_FLAG_RAW;
        if (structured && desc.counter != BufferCounter::None)
            ud.Buffer.Flags = desc.counter == BufferCounter::Append ? D3D11_BUFFER_UAV_FLAG_APPEND
                                                                    : D3D11_BUFFER_UAV_FLAG_COUNTER;
        if (typed) {
            ud.Format = ToDxgi(desc.format);
            ud.Buffer.Flags = 0;
        }
        if (FAILED(device->CreateUnorderedAccessView(result->buffer.Get(), &ud, &result->uav)))
            return nullptr;
    }
    return result;
}

void D3D11Device::Resolve(ID3D11Resource* target, UINT d, ID3D11Resource* source, UINT s,
                          const TextureDesc& desc) {
    const DXGI_FORMAT srgb = ResolveFormat(desc.format);
    if (srgb != DXGI_FORMAT_UNKNOWN) {
        D3D11_TEXTURE2D_DESC td{};
        if (resolveTarget != nullptr)
            resolveTarget->GetDesc(&td);
        if (td.Width != desc.width || td.Height != desc.height || td.Format != ResolveStorage(desc.format)) {
            resolveTarget.Reset();
            td = {};
            td.Width = desc.width;
            td.Height = desc.height;
            td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
            td.Format = ResolveStorage(desc.format);
            td.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (FAILED(device->CreateTexture2D(&td, nullptr, &resolveTarget)))
                resolveTarget.Reset();
        }
        if (resolveTarget != nullptr) {
            context->ResolveSubresource(resolveTarget.Get(), 0, source, s, srgb);
            context->CopySubresourceRegion(target, d, 0, 0, 0, resolveTarget.Get(), 0, nullptr);
            return;
        }
    }
    context->ResolveSubresource(target, d, source, s, ToDxgi(desc.format));
}

bool D3D11Device::CreateViews(D3D11Texture& t) {
    const auto& desc = t.desc;
    if (desc.bindFlags & BindShaderResource) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = ToDxgiShaderView(desc.format);
        if (desc.sampleCount > 1) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        } else if (desc.kind == TextureKind::Cube) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
            sd.TextureCube.MipLevels = static_cast<UINT>(-1);
        } else if (desc.kind == TextureKind::Volume) {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
            sd.Texture3D.MipLevels = static_cast<UINT>(-1);
        } else {
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = static_cast<UINT>(-1);
        }
        if (FAILED(device->CreateShaderResourceView(t.Resource(), &sd, &t.srv)))
            return false;
    }
    if (desc.bindFlags & BindRenderTarget) {
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = ToDxgi(desc.format);
        rd.ViewDimension = desc.sampleCount > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMS
                                                : D3D11_RTV_DIMENSION_TEXTURE2D;
        if (desc.kind == TextureKind::Cube) {
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rd.Texture2DArray.FirstArraySlice = 0;
            rd.Texture2DArray.ArraySize = 1;
        }
        if (FAILED(device->CreateRenderTargetView(t.Resource(), &rd, &t.rtv)))
            return false;
    }
    if (desc.bindFlags & BindDepthStencil) {
        D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
        dd.Format = ToDxgi(desc.format);
        dd.ViewDimension = desc.sampleCount > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS
                                                : D3D11_DSV_DIMENSION_TEXTURE2D;
        if (FAILED(device->CreateDepthStencilView(t.texture.Get(), &dd, &t.dsv)))
            return false;
    }
    return true;
}

std::unique_ptr<Texture> D3D11Device::CreateTexture(const TextureDesc& desc,
                                                    const void* initialData,
                                                    std::uint32_t rowPitch) {
    if (desc.kind == TextureKind::Volume) {
        // Volume textures are sampled only (D3D9 cannot render to them).
        D3D11_TEXTURE3D_DESC vd{};
        vd.Width = desc.width;
        vd.Height = desc.height;
        vd.Depth = (std::max)(1u, desc.depth);
        vd.MipLevels = desc.mipLevels;
        vd.Format = ToDxgi(desc.format);
        vd.Usage = D3D11_USAGE_DEFAULT;
        vd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        auto result = std::make_unique<D3D11Texture>();
        result->desc = desc;
        result->desc.bindFlags = BindShaderResource;
        UINT support = 0;
        if ((desc.bindFlags & BindUnorderedAccess) &&
            SUCCEEDED(device->CheckFormatSupport(vd.Format, &support)) &&
            (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0) {
            vd.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
            result->desc.bindFlags |= BindUnorderedAccess;
        }
        result->device = device.Get();
        if (FAILED(device->CreateTexture3D(&vd, nullptr, &result->volume)) || !CreateViews(*result))
            return nullptr;
        return result;
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = desc.width;
    td.Height = desc.height;
    td.MipLevels = desc.mipLevels;
    td.ArraySize = desc.kind == TextureKind::Cube ? 6 : 1;
    if (desc.kind == TextureKind::Cube)
        td.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
    // Mipmapped render targets can rebuild their chain on the GPU.
    if (desc.mipLevels != 1 && (desc.bindFlags & BindRenderTarget) &&
        (desc.bindFlags & BindShaderResource) && desc.sampleCount <= 1 && !IsDepthFormat(desc.format))
        td.MiscFlags |= D3D11_RESOURCE_MISC_GENERATE_MIPS;
    td.Format = IsDepthFormat(desc.format) ? ToDxgiTypeless(desc.format) : ToDxgi(desc.format);
    td.SampleDesc.Count = (std::max)(1u, desc.sampleCount);
    td.Usage = D3D11_USAGE_DEFAULT;
    if (desc.bindFlags & BindShaderResource)
        td.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    if (desc.bindFlags & BindRenderTarget)
        td.BindFlags |= D3D11_BIND_RENDER_TARGET;
    if (desc.bindFlags & BindDepthStencil)
        td.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
    if (!IsDepthFormat(desc.format) && (desc.bindFlags & BindShaderResource) == 0)
        td.Format = ToDxgi(desc.format);
    if (td.SampleDesc.Count > 1 && !IsDepthFormat(desc.format))
        td.Format = ResolveStorage(desc.format);
    TextureDesc finalDesc = desc;
    if (desc.bindFlags & BindUnorderedAccess) {
        UINT support = 0;
        if (desc.sampleCount <= 1 && !IsDepthFormat(desc.format) &&
            SUCCEEDED(device->CheckFormatSupport(ToDxgi(desc.format), &support)) &&
            (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0)
            td.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        else
            finalDesc.bindFlags &= ~static_cast<std::uint32_t>(BindUnorderedAccess);
    }

    auto result = std::make_unique<D3D11Texture>();
    result->desc = finalDesc;
    result->device = device.Get();
    if (FAILED(device->CreateTexture2D(&td, nullptr, &result->texture)))
        return nullptr;
    if (initialData != nullptr) {
        const UINT pitch = rowPitch != 0 ? rowPitch : RowPitch(desc.format, desc.width);
        context->UpdateSubresource(result->texture.Get(), 0, nullptr, initialData, pitch, 0);
    }
    if (!CreateViews(*result))
        return nullptr;
    return result;
}

std::unique_ptr<Shader> D3D11Device::CreateShader(ShaderStage stage, const void* bytecode,
                                                  std::size_t size) {
    if (IsDxilBytecode(bytecode, size))
        return nullptr; // SM6 / DXIL requires the D3D12 backend
    auto result = std::make_unique<D3D11Shader>();
    result->stage = stage;
    const auto* bytes = static_cast<const std::uint8_t*>(bytecode);
    result->bytecode.assign(bytes, bytes + size);
    HRESULT hr = E_INVALIDARG;
    switch (stage) {
    case ShaderStage::Vertex:
        hr = device->CreateVertexShader(bytecode, size, nullptr, &result->vs);
        break;
    case ShaderStage::Pixel:
        hr = device->CreatePixelShader(bytecode, size, nullptr, &result->ps);
        break;
    case ShaderStage::Geometry:
        hr = device->CreateGeometryShader(bytecode, size, nullptr, &result->gs);
        break;
    case ShaderStage::Hull:
        hr = device->CreateHullShader(bytecode, size, nullptr, &result->hs);
        break;
    case ShaderStage::Domain:
        hr = device->CreateDomainShader(bytecode, size, nullptr, &result->ds);
        break;
    case ShaderStage::Compute:
        hr = device->CreateComputeShader(bytecode, size, nullptr, &result->cs);
        break;
    }
    if (FAILED(hr))
        return nullptr;
    return result;
}

std::unique_ptr<Pipeline> D3D11Device::CreatePipeline(const PipelineDesc& desc) {
    auto result = std::make_unique<D3D11Pipeline>();
    result->desc = desc;

    if (desc.vertexShader != nullptr && !desc.inputLayout.empty()) {
        std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
        for (const auto& e : desc.inputLayout) {
            D3D11_INPUT_ELEMENT_DESC d{};
            d.SemanticName = e.semantic;
            d.SemanticIndex = e.semanticIndex;
            d.Format = ToDxgi(e.format);
            d.InputSlot = e.stream;
            d.AlignedByteOffset = e.offset;
            d.InputSlotClass = e.instanceStep != 0 ? D3D11_INPUT_PER_INSTANCE_DATA
                                                   : D3D11_INPUT_PER_VERTEX_DATA;
            d.InstanceDataStepRate = e.instanceStep;
            elements.push_back(d);
        }
        const auto& code = desc.vertexShader->Bytecode();
        if (FAILED(device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
                                             code.data(), code.size(), &result->inputLayout))) {
            std::string names;
            for (const auto& e : desc.inputLayout)
                names += std::string(" ") + e.semantic + std::to_string(e.semanticIndex);
            DebugLog("D3D11 CreateInputLayout failed (layout:" + names +
                     "); the vertex shader reads an input the declaration lacks");
            return nullptr;
        }
    }

    D3D11_BLEND_DESC bd{};
    bd.IndependentBlendEnable = FALSE;
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = desc.blend.enable;
    rt.SrcBlend = static_cast<D3D11_BLEND>(ToBlendValue(desc.blend.src));
    rt.DestBlend = static_cast<D3D11_BLEND>(ToBlendValue(desc.blend.dst));
    rt.BlendOp = static_cast<D3D11_BLEND_OP>(ToBlendOpValue(desc.blend.op));
    const Blend srcA = desc.blend.separateAlpha ? desc.blend.srcAlpha : desc.blend.src;
    const Blend dstA = desc.blend.separateAlpha ? desc.blend.dstAlpha : desc.blend.dst;
    // Alpha factors may not reference colour channels in D3D11.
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
    rt.SrcBlendAlpha = static_cast<D3D11_BLEND>(ToBlendValue(alphaOnly(srcA)));
    rt.DestBlendAlpha = static_cast<D3D11_BLEND>(ToBlendValue(alphaOnly(dstA)));
    rt.BlendOpAlpha = static_cast<D3D11_BLEND_OP>(
        ToBlendOpValue(desc.blend.separateAlpha ? desc.blend.opAlpha : desc.blend.op));
    rt.RenderTargetWriteMask = desc.blend.writeMask;
    if (FAILED(device->CreateBlendState(&bd, &result->blend))) {
        DebugLog("D3D11 CreateBlendState failed");
        return nullptr;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = desc.raster.fill == Fill::Wireframe ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    rd.CullMode = static_cast<D3D11_CULL_MODE>(static_cast<int>(desc.raster.cull));
    rd.FrontCounterClockwise = FALSE;
    rd.DepthBias = desc.raster.depthBias;
    rd.SlopeScaledDepthBias = desc.raster.slopeScaledDepthBias;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = desc.raster.scissor;
    rd.MultisampleEnable = desc.raster.multisample;
    if (FAILED(device->CreateRasterizerState(&rd, &result->raster))) {
        DebugLog("D3D11 CreateRasterizerState failed");
        return nullptr;
    }

    const auto& ds = desc.depthStencil;
    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = ds.depthEnable;
    dd.DepthWriteMask = ds.depthWrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(ToCompareValue(ds.depthFunc));
    dd.StencilEnable = ds.stencilEnable;
    dd.StencilReadMask = ds.stencilReadMask;
    dd.StencilWriteMask = ds.stencilWriteMask;
    dd.FrontFace.StencilFunc = static_cast<D3D11_COMPARISON_FUNC>(ToCompareValue(ds.stencilFunc));
    dd.FrontFace.StencilFailOp = static_cast<D3D11_STENCIL_OP>(ToStencilOpValue(ds.stencilFail));
    dd.FrontFace.StencilDepthFailOp =
        static_cast<D3D11_STENCIL_OP>(ToStencilOpValue(ds.stencilDepthFail));
    dd.FrontFace.StencilPassOp = static_cast<D3D11_STENCIL_OP>(ToStencilOpValue(ds.stencilPass));
    dd.BackFace = dd.FrontFace;
    if (FAILED(device->CreateDepthStencilState(&dd, &result->depth))) {
        DebugLog("D3D11 CreateDepthStencilState failed");
        return nullptr;
    }
    if (!desc.streamOutput.empty()) {
        // The last geometry stage carries the stream-output declaration.
        Shader* last = desc.geometryShader != nullptr ? desc.geometryShader
                       : desc.domainShader != nullptr ? desc.domainShader
                                                      : desc.vertexShader;
        if (last == nullptr)
            return nullptr;
        std::vector<D3D11_SO_DECLARATION_ENTRY> entries;
        for (const auto& e : desc.streamOutput) {
            D3D11_SO_DECLARATION_ENTRY so{};
            so.SemanticName = e.semantic;
            so.SemanticIndex = e.semanticIndex;
            so.StartComponent = e.startComponent;
            so.ComponentCount = e.componentCount;
            so.Stream = e.stream;
            so.OutputSlot = e.slot;
            entries.push_back(so);
        }
        UINT slots = 1;
        for (UINT i = 0; i < kMaxStreamOutputs; ++i)
            if (desc.streamOutputStrides[i] != 0)
                slots = i + 1;
        const auto& code = last->Bytecode();
        if (FAILED(device->CreateGeometryShaderWithStreamOutput(
                code.data(), code.size(), entries.data(), static_cast<UINT>(entries.size()),
                desc.streamOutputStrides, slots,
                desc.pixelShader != nullptr ? desc.rasterizedStream : D3D11_SO_NO_RASTERIZED_STREAM, nullptr,
                &result->streamOutGs))) {
            DebugLog("D3D11 CreateGeometryShaderWithStreamOutput failed (declaration does not match "
                     "the shader outputs?)");
            return nullptr;
        }
    }
    return result;
}

std::unique_ptr<SwapChain> D3D11Device::CreateSwapChain(HWND hwnd, std::uint32_t width,
                                                        std::uint32_t height, Format format) {
    auto result = std::make_unique<D3D11SwapChain>();
    result->owner = this;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = width;
    sd.Height = height;
    sd.Format = ToDxgi(format);
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(factory->CreateSwapChainForHwnd(device.Get(), hwnd, &sd, nullptr, nullptr,
                                               &result->swapChain)))
        return nullptr;
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    result->backBuffer.desc.width = width;
    result->backBuffer.desc.height = height;
    result->backBuffer.desc.format = format;
    result->backBuffer.desc.bindFlags = BindRenderTarget;
    if (!result->AcquireBackBuffer())
        return nullptr;
    return result;
}

void D3D11Device::WaitIdle() {
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> query;
    if (FAILED(device->CreateQuery(&qd, &query)))
        return;
    context->End(query.Get());
    BOOL done = FALSE;
    while (context->GetData(query.Get(), &done, sizeof(done), 0) == S_FALSE)
        SwitchToThread();
}

bool D3D11Device::ReadBuffer(Buffer* buffer, std::vector<std::uint8_t>* out) {
    auto* b = static_cast<D3D11Buffer*>(buffer);
    if (b == nullptr || b->buffer == nullptr)
        return false;
    D3D11_BUFFER_DESC bd{};
    b->buffer->GetDesc(&bd);
    bd.Usage = D3D11_USAGE_STAGING;
    bd.BindFlags = 0;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    bd.MiscFlags = 0;
    bd.StructureByteStride = 0;
    ComPtr<ID3D11Buffer> staging;
    if (FAILED(device->CreateBuffer(&bd, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), b->buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    out->resize((std::min)(b->desc.size, static_cast<std::size_t>(bd.ByteWidth)));
    std::memcpy(out->data(), mapped.pData, out->size());
    context->Unmap(staging.Get(), 0);
    return true;
}

bool D3D11Device::ReadTexture(Texture* texture, std::vector<std::uint8_t>* out) {
    auto* t = static_cast<D3D11Texture*>(texture);
    if (t == nullptr || t->texture == nullptr || IsDepthFormat(t->desc.format))
        return false;
    D3D11_TEXTURE2D_DESC td{};
    t->texture->GetDesc(&td);
    ComPtr<ID3D11Texture2D> source = t->texture;
    if (td.SampleDesc.Count > 1) {
        D3D11_TEXTURE2D_DESC rd = td;
        rd.SampleDesc.Count = 1;
        rd.BindFlags = 0;
        rd.MipLevels = 1;
        ComPtr<ID3D11Texture2D> resolved;
        if (FAILED(device->CreateTexture2D(&rd, nullptr, &resolved)))
            return false;
        Resolve(resolved.Get(), 0, t->texture.Get(), 0, t->desc);
        source = resolved;
    }
    D3D11_TEXTURE2D_DESC sd = td;
    sd.SampleDesc.Count = 1;
    sd.MipLevels = 1;
    sd.BindFlags = 0;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&sd, nullptr, &staging)))
        return false;
    context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    const std::uint32_t rowBytes = t->desc.width * FormatSize(t->desc.format);
    out->resize(static_cast<std::size_t>(rowBytes) * t->desc.height);
    for (std::uint32_t y = 0; y < t->desc.height; ++y)
        std::memcpy(out->data() + static_cast<std::size_t>(y) * rowBytes,
                    static_cast<const std::uint8_t*>(mapped.pData) +
                        static_cast<std::size_t>(y) * mapped.RowPitch,
                    rowBytes);
    context->Unmap(staging.Get(), 0);
    return true;
}

ID3D11SamplerState* D3D11Device::Sampler(const SamplerDesc& desc) {
    const std::uint64_t key = HashSampler(desc);
    auto found = samplerCache.find(key);
    if (found != samplerCache.end())
        return found->second.Get();
    D3D11_SAMPLER_DESC sd{};
    if (desc.minFilter == Filter::Anisotropic || desc.magFilter == Filter::Anisotropic) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
    } else {
        int bits = 0;
        if (desc.mipmaps && desc.mipFilter == Filter::Linear)
            bits |= 0x01;
        if (desc.magFilter == Filter::Linear)
            bits |= 0x04;
        if (desc.minFilter == Filter::Linear)
            bits |= 0x10;
        sd.Filter = static_cast<D3D11_FILTER>(bits);
    }
    if (desc.comparisonEnable)
        sd.Filter = static_cast<D3D11_FILTER>(sd.Filter | 0x80); // COMPARISON_*
    sd.AddressU = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(static_cast<int>(desc.addressU));
    sd.AddressV = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(static_cast<int>(desc.addressV));
    sd.AddressW = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(static_cast<int>(desc.addressW));
    sd.MipLODBias = desc.mipLodBias;
    sd.MaxAnisotropy = std::min<std::uint32_t>(16, std::max<std::uint32_t>(1, desc.maxAnisotropy));
    sd.ComparisonFunc = desc.comparisonEnable
                            ? static_cast<D3D11_COMPARISON_FUNC>(ToCompareValue(desc.comparison))
                            : D3D11_COMPARISON_NEVER;
    std::memcpy(sd.BorderColor, desc.borderColor, sizeof(sd.BorderColor));
    sd.MinLOD = 0;
    sd.MaxLOD = desc.mipmaps ? D3D11_FLOAT32_MAX : 0.0f;
    ComPtr<ID3D11SamplerState> sampler;
    if (FAILED(device->CreateSamplerState(&sd, &sampler)))
        return nullptr;
    auto* raw = sampler.Get();
    samplerCache.emplace(key, std::move(sampler));
    return raw;
}

// ---- swap chain --------------------------------------------------------------

bool D3D11SwapChain::AcquireBackBuffer() {
    backBuffer.texture.Reset();
    backBuffer.rtv.Reset();
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                    reinterpret_cast<void**>(backBuffer.texture.GetAddressOf()))))
        return false;
    return SUCCEEDED(owner->device->CreateRenderTargetView(backBuffer.texture.Get(), nullptr,
                                                           &backBuffer.rtv));
}

void D3D11SwapChain::Present(std::uint32_t syncInterval) {
    if (IsDeviceLostResult(swapChain->Present(syncInterval, 0)))
        lost = true;
}

bool D3D11SwapChain::Resize(std::uint32_t width, std::uint32_t height) {
    owner->immediate->UnbindTexture(&backBuffer);
    owner->context->OMSetRenderTargets(0, nullptr, nullptr);
    backBuffer.texture.Reset();
    backBuffer.rtv.Reset();
    const HRESULT hr = swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        lost = lost || IsDeviceLostResult(hr);
        return false;
    }
    backBuffer.desc.width = width;
    backBuffer.desc.height = height;
    return AcquireBackBuffer();
}

// ---- context -----------------------------------------------------------------

void D3D11Context::UnbindTexture(D3D11Texture* texture) {
    for (int stage = 0; stage < kShaderStageCount; ++stage) {
        for (std::uint32_t slot = 0; slot < kMaxPixelTextures; ++slot) {
            if (boundTextures_[stage][slot] == texture)
                SetTexture(static_cast<ShaderStage>(stage), slot, nullptr);
        }
    }
}

bool D3D11Context::Dispatch(const ComputeDispatch& d) {
    auto* shader = static_cast<D3D11Shader*>(d.shader);
    if (shader == nullptr || shader->cs == nullptr)
        return false;
    auto* ctx = device_.context.Get();
    // Textures written here may be render targets or graphics SRVs: the
    // runtime would null those bindings silently, so drop them explicitly
    // (the caller re-applies its targets).
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ForgetInputs();
    ID3D11UnorderedAccessView* uavs[kMaxComputeUavs] = {};
    {
        ID3D11Buffer* empty = nullptr; // buffers written by stream output earlier
        const UINT zero = 0;
        ctx->SOSetTargets(1, &empty, &zero);
    }
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i) {
        if (auto* b = static_cast<D3D11Buffer*>(d.uavBuffers[i])) {
            uavs[i] = b->uav.Get();
            if (uavs[i] == nullptr)
                return false;
            continue;
        }
        auto* t = static_cast<D3D11Texture*>(d.uavs[i]);
        if (t == nullptr)
            continue;
        UnbindTexture(t);
        uavs[i] = t->Uav(d.uavMips[i]);
        if (uavs[i] == nullptr)
            return false;
    }
    ID3D11ShaderResourceView* srvs[kMaxPixelTextures] = {};
    ID3D11SamplerState* samplers[kMaxSamplers] = {};
    for (std::uint32_t i = 0; i < kMaxSamplers; ++i)
        samplers[i] = device_.Sampler(d.samplers[i]);
    for (std::uint32_t i = 0; i < kMaxPixelTextures; ++i) {
        auto* t = static_cast<D3D11Texture*>(d.textures[i]);
        bool written = false;
        for (Texture* u : d.uavs)
            written = written || (u != nullptr && u == d.textures[i]);
        srvs[i] = t != nullptr && !written ? t->srv.Get() : nullptr;
        if (auto* b = static_cast<D3D11Buffer*>(d.buffers[i])) {
            bool bufferWritten = false;
            for (Buffer* u : d.uavBuffers)
                bufferWritten = bufferWritten || u == d.buffers[i];
            srvs[i] = bufferWritten ? nullptr : b->srv.Get();
        }
    }
    if (d.constants != nullptr && d.constantCount != 0) {
        if (computeConstants_ == nullptr) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = kMaxConstantRegisters * sizeof(Float4);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_.device->CreateBuffer(&bd, nullptr, &computeConstants_)))
                return false;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(computeConstants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, d.constants,
                        (std::min)(d.constantCount, kMaxConstantRegisters) * sizeof(Float4));
            ctx->Unmap(computeConstants_.Get(), 0);
        }
        ID3D11Buffer* cb = computeConstants_.Get();
        ctx->CSSetConstantBuffers(0, 1, &cb);
    }
    ctx->CSSetShader(shader->cs.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, kMaxPixelTextures, srvs);
    ctx->CSSetSamplers(0, kMaxSamplers, samplers);
    UINT counts[kMaxComputeUavs]; // -1 keeps a counter
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i)
        counts[i] = (d.resetCounters >> i) & 1u ? 0u : static_cast<UINT>(-1);
    ctx->CSSetUnorderedAccessViews(0, kMaxComputeUavs, uavs, counts);
    auto* args = static_cast<D3D11Buffer*>(d.indirectArgs);
    for (std::uint32_t n = 0; n < (std::max)(1u, d.iterations); ++n) {
        if (args != nullptr)
            ctx->DispatchIndirect(args->buffer.Get(), d.indirectOffset);
        else
            ctx->Dispatch(d.groups[0], d.groups[1], d.groups[2]);
    }
    // Unbind so the outputs can be sampled / rendered to by the next draws.
    ID3D11UnorderedAccessView* noUavs[kMaxComputeUavs] = {};
    ID3D11ShaderResourceView* noSrvs[kMaxPixelTextures] = {};
    ctx->CSSetUnorderedAccessViews(0, kMaxComputeUavs, noUavs, nullptr);
    ctx->CSSetShaderResources(0, kMaxPixelTextures, noSrvs);
    ctx->CSSetShader(nullptr, nullptr, 0);
    return true;
}

bool D3D11Context::CopyCounter(Buffer* source, Buffer* target, std::uint32_t offset) {
    auto* s = static_cast<D3D11Buffer*>(source);
    auto* t = static_cast<D3D11Buffer*>(target);
    if (s == nullptr || t == nullptr || s->uav == nullptr || s->desc.counter == BufferCounter::None ||
        offset + 4 > t->desc.size)
        return false;
    device_.context->CopyStructureCount(t->buffer.Get(), offset, s->uav.Get());
    return true;
}

void D3D11Context::SetRenderTargets(Texture* const* colors, std::uint32_t count,
                                    Texture* depthStencil) {
    RenderTargetRef refs[kMaxRenderTargets];
    count = (std::min)(count, kMaxRenderTargets);
    for (std::uint32_t i = 0; i < count; ++i)
        refs[i].texture = colors[i];
    SetRenderTargetRefs(refs, count, depthStencil);
}

void D3D11Context::SetRenderTargetRefs(const RenderTargetRef* colors, std::uint32_t count,
                                       Texture* depthStencil) {
    ID3D11RenderTargetView* rtvs[kMaxRenderTargets] = {};
    count = (std::min)(count, kMaxRenderTargets);
    for (std::uint32_t i = 0; i < count; ++i) {
        auto* t = static_cast<D3D11Texture*>(colors[i].texture);
        if (t != nullptr) {
            UnbindTexture(t); // avoid read/write hazards like D3D9 would
            rtvs[i] = t->Rtv(colors[i].slice, colors[i].mip);
        }
    }
    auto* ds = static_cast<D3D11Texture*>(depthStencil);
    if (ds != nullptr)
        UnbindTexture(ds);
    device_.context->OMSetRenderTargets(count, rtvs, ds != nullptr ? ds->dsv.Get() : nullptr);
}

void D3D11Context::ClearColorRef(const RenderTargetRef& target, const float rgba[4]) {
    auto* t = static_cast<D3D11Texture*>(target.texture);
    ID3D11RenderTargetView* view = t != nullptr ? t->Rtv(target.slice, target.mip) : nullptr;
    if (view != nullptr)
        device_.context->ClearRenderTargetView(view, rgba);
}

void D3D11Context::UpdateTextureSlice(Texture* texture, std::uint32_t slice, std::uint32_t mip,
                                      const RECT* rect, const void* data, std::uint32_t rowPitch,
                                      std::uint32_t slicePitch) {
    auto* t = static_cast<D3D11Texture*>(texture);
    if (t == nullptr || t->Resource() == nullptr || mip >= t->desc.mipLevels)
        return;
    const std::uint32_t mipWidth = (std::max)(1u, t->desc.width >> mip);
    const std::uint32_t mipHeight = (std::max)(1u, t->desc.height >> mip);
    const std::uint32_t mipDepth =
        t->desc.kind == TextureKind::Volume ? (std::max)(1u, t->desc.depth >> mip) : 1u;
    D3D11_BOX box{0, 0, 0, mipWidth, mipHeight, mipDepth};
    if (rect != nullptr) {
        box.left = static_cast<UINT>(rect->left);
        box.top = static_cast<UINT>(rect->top);
        box.right = static_cast<UINT>(rect->right);
        box.bottom = static_cast<UINT>(rect->bottom);
    }
    const UINT pitch = rowPitch != 0 ? rowPitch : RowPitch(t->desc.format, box.right - box.left);
    const UINT depthPitch =
        slicePitch != 0 ? slicePitch : pitch * RowCount(t->desc.format, box.bottom - box.top);
    const UINT arraySlice = t->desc.kind == TextureKind::Cube ? (std::min)(slice, 5u) : 0u;
    // No box for a whole level: the box of a BC level whose size is no
    // multiple of 4 (small mips) is unaligned and D3D11 drops such an update.
    const bool whole = box.left == 0 && box.top == 0 && box.right >= mipWidth && box.bottom >= mipHeight;
    device_.context->UpdateSubresource(t->Resource(),
                                       D3D11CalcSubresource(mip, arraySlice, t->desc.mipLevels),
                                       whole ? nullptr : &box, data, pitch, depthPitch);
}

void D3D11Context::GenerateMips(Texture* texture) {
    auto* t = static_cast<D3D11Texture*>(texture);
    if (t != nullptr && t->srv != nullptr && t->desc.mipLevels != 1)
        device_.context->GenerateMips(t->srv.Get()); // needs MISC_GENERATE_MIPS (set at creation)
}

void D3D11Context::ClearColor(Texture* target, const float rgba[4]) {
    auto* t = static_cast<D3D11Texture*>(target);
    if (t != nullptr && t->rtv != nullptr)
        device_.context->ClearRenderTargetView(t->rtv.Get(), rgba);
}

void D3D11Context::ClearDepthStencil(Texture* target, float depth, std::uint8_t stencil) {
    auto* t = static_cast<D3D11Texture*>(target);
    if (t != nullptr && t->dsv != nullptr)
        device_.context->ClearDepthStencilView(t->dsv.Get(),
                                               D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, depth,
                                               stencil);
}

void D3D11Context::SetViewport(const Viewport& v) {
    D3D11_VIEWPORT vp{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth};
    device_.context->RSSetViewports(1, &vp);
}

void D3D11Context::SetScissor(const RECT& rect) {
    device_.context->RSSetScissorRects(1, &rect);
}

void D3D11Context::SetGraphicsUavs(const GraphicsUavs& uavs) {
    graphicsUavs_ = uavs;
    uavStart_ = kMaxComputeUavs;
    uavEnd_ = 0;
    for (std::uint32_t i = 0; i < kMaxComputeUavs; ++i)
        if (uavs.textures[i] != nullptr || uavs.buffers[i] != nullptr) {
            uavStart_ = (std::min)(uavStart_, i);
            uavEnd_ = i + 1;
        }
}

bool D3D11Context::ResetCounter(Buffer* buffer) {
    auto* b = static_cast<D3D11Buffer*>(buffer);
    if (b == nullptr || b->uav == nullptr || b->desc.counter == BufferCounter::None)
        return false;
    // Binding a UAV is how D3D11 sets its counter.
    ID3D11UnorderedAccessView* view = b->uav.Get();
    ID3D11UnorderedAccessView* none = nullptr;
    const UINT zero = 0;
    ForgetInputs();
    device_.context->CSSetUnorderedAccessViews(0, 1, &view, &zero);
    device_.context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    return true;
}

ID3D11RenderTargetView* D3D11Context::LayeredRtv(D3D11Texture& texture, std::uint32_t mip) {
    if (texture.desc.kind != TextureKind::Cube || mip >= texture.desc.mipLevels ||
        (texture.desc.bindFlags & BindRenderTarget) == 0)
        return nullptr;
    auto& view = texture.arrayRtvs[mip];
    if (view == nullptr) {
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = ToDxgi(texture.desc.format);
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rd.Texture2DArray.MipSlice = mip;
        rd.Texture2DArray.ArraySize = 6;
        device_.device->CreateRenderTargetView(texture.Resource(), &rd, &view);
    }
    return view.Get();
}

ID3D11DepthStencilView* D3D11Context::LayeredDsv(std::uint32_t size) {
    auto& view = layeredDepth_[size];
    if (view == nullptr) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = size;
        td.MipLevels = 1;
        td.ArraySize = 6;
        td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> depth;
        if (FAILED(device_.device->CreateTexture2D(&td, nullptr, &depth)) ||
            FAILED(device_.device->CreateDepthStencilView(depth.Get(), nullptr, &view)))
            return nullptr;
        device_.context->ClearDepthStencilView(view.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                               1.0f, 0);
    }
    return view.Get();
}

void D3D11Context::ClearLayeredTarget(Texture* target, std::uint32_t mip) {
    auto* t = static_cast<D3D11Texture*>(target);
    if (t == nullptr)
        return;
    const float zero[4] = {};
    if (auto* rtv = LayeredRtv(*t, mip))
        device_.context->ClearRenderTargetView(rtv, zero);
    if (auto* dsv = LayeredDsv((std::max)(1u, t->desc.width >> mip)))
        device_.context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
}

bool D3D11Context::BeginDraw() {
    auto* ctx = device_.context.Get();
    const auto& o = override_;
    auto* layered = static_cast<D3D11Texture*>(o.layeredTarget);
    if (layered != nullptr || o.viewportCount != 0) {
        UINT one = 1;
        savedViewport_ = {};
        ctx->RSGetViewports(&one, &savedViewport_);
        one = 1;
        savedScissor_ = {};
        ctx->RSGetScissorRects(&one, &savedScissor_);
        D3D11_VIEWPORT base = savedViewport_;
        if (layered != nullptr) {
            const std::uint32_t size = (std::max)(1u, layered->desc.width >> o.layeredMip);
            UnbindTexture(layered);
            ID3D11RenderTargetView* rtv = LayeredRtv(*layered, o.layeredMip);
            if (rtv == nullptr)
                return false;
            ID3D11RenderTargetView* old[kMaxRenderTargets] = {};
            ctx->OMGetRenderTargets(kMaxRenderTargets, old, savedDepth_.ReleaseAndGetAddressOf());
            for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i)
                savedColors_[i].Attach(old[i]);
            ctx->OMSetRenderTargets(1, &rtv, LayeredDsv(size));
            targetsChanged_ = true;
            base = {0, 0, static_cast<float>(size), static_cast<float>(size), 0, 1};
        }
        D3D11_VIEWPORT viewports[kMaxViewports] = {base};
        D3D11_RECT scissors[kMaxViewports];
        const std::uint32_t count = (std::max)(1u, o.viewportCount);
        for (std::uint32_t i = 0; i < count; ++i) {
            auto& v = viewports[i];
            v = base;
            if (o.viewportCount != 0) {
                v.TopLeftX = base.TopLeftX + o.viewports[i][0] * base.Width;
                v.TopLeftY = base.TopLeftY + o.viewports[i][1] * base.Height;
                v.Width = o.viewports[i][2] * base.Width;
                v.Height = o.viewports[i][3] * base.Height;
            }
            scissors[i] = {static_cast<LONG>(v.TopLeftX), static_cast<LONG>(v.TopLeftY),
                           static_cast<LONG>(v.TopLeftX + v.Width),
                           static_cast<LONG>(v.TopLeftY + v.Height)};
        }
        ctx->RSSetViewports(count, viewports);
        ctx->RSSetScissorRects(count, scissors);
        viewportChanged_ = true;
    }
    BindGraphicsUavs(true);
    return true;
}

bool D3D11Context::IssueOverride() {
    auto* ctx = device_.context.Get();
    if (auto* args = static_cast<D3D11Buffer*>(override_.indirectArgs)) {
        ctx->DrawInstancedIndirect(args->buffer.Get(), override_.indirectOffset);
        return true;
    }
    if (auto* captured = static_cast<D3D11Buffer*>(override_.capturedVertices)) {
        ID3D11Buffer* previous = nullptr;
        UINT stride = 0, offset = 0;
        ctx->IAGetVertexBuffers(0, 1, &previous, &stride, &offset);
        ID3D11Buffer* empty = nullptr;
        const UINT zero = 0;
        ctx->SOSetTargets(1, &empty, &zero); // it cannot be a target and an input at once
        ID3D11Buffer* source = captured->buffer.Get();
        ctx->IASetVertexBuffers(0, 1, &source, &override_.capturedStride, &zero);
        ctx->DrawAuto();
        ctx->IASetVertexBuffers(0, 1, &previous, &stride, &offset);
        if (previous != nullptr)
            previous->Release();
        return true;
    }
    return false;
}

void D3D11Context::EndDraw() {
    auto* ctx = device_.context.Get();
    BindGraphicsUavs(false);
    if (targetsChanged_) {
        ID3D11RenderTargetView* colors[kMaxRenderTargets];
        for (std::uint32_t i = 0; i < kMaxRenderTargets; ++i)
            colors[i] = savedColors_[i].Get();
        ctx->OMSetRenderTargets(kMaxRenderTargets, colors, savedDepth_.Get());
        for (auto& c : savedColors_)
            c.Reset();
        savedDepth_.Reset();
        targetsChanged_ = false;
    }
    if (viewportChanged_) {
        ctx->RSSetViewports(1, &savedViewport_);
        ctx->RSSetScissorRects(1, &savedScissor_);
        viewportChanged_ = false;
    }
}

// Graphics UAVs stay bound only for one draw, so that the resources can be
// sampled or rendered to right after it.
void D3D11Context::BindGraphicsUavs(bool bind) {
    if (uavEnd_ <= uavStart_)
        return;
    ForgetInputs();
    ID3D11UnorderedAccessView* views[kMaxComputeUavs] = {};
    UINT counts[kMaxComputeUavs];
    for (std::uint32_t i = uavStart_; i < uavEnd_; ++i) {
        counts[i - uavStart_] = static_cast<UINT>(-1);
        if (!bind)
            continue;
        if (auto* b = static_cast<D3D11Buffer*>(graphicsUavs_.buffers[i])) {
            views[i - uavStart_] = b->uav.Get();
        } else if (auto* t = static_cast<D3D11Texture*>(graphicsUavs_.textures[i])) {
            UnbindTexture(t);
            views[i - uavStart_] = t->Uav(graphicsUavs_.mips[i]);
        }
    }
    device_.context->OMSetRenderTargetsAndUnorderedAccessViews(
        D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, uavStart_,
        uavEnd_ - uavStart_, views, counts);
}

void D3D11Context::SetPipeline(Pipeline* pipeline) {
    uavStart_ = uavEnd_ = 0;
    override_ = DrawOverride{};
    pipeline_ = static_cast<D3D11Pipeline*>(pipeline);
    auto* ctx = device_.context.Get();
    if (pipeline_ == nullptr || pipeline_->serial == appliedPipeline_)
        return;
    appliedPipeline_ = pipeline_->serial;
    const auto& d = pipeline_->desc;
    ctx->IASetInputLayout(pipeline_->inputLayout.Get());
    ctx->IASetPrimitiveTopology(
        d.topology == Topology::PatchList3
            ? static_cast<D3D11_PRIMITIVE_TOPOLOGY>(32 + d.patchControlPoints) // N_CONTROL_POINT_PATCHLIST
            : ToD3DTopology(d.topology));
    ctx->VSSetShader(d.vertexShader ? static_cast<D3D11Shader*>(d.vertexShader)->vs.Get()
                                    : nullptr,
                     nullptr, 0);
    ctx->PSSetShader(d.pixelShader ? static_cast<D3D11Shader*>(d.pixelShader)->ps.Get()
                                   : nullptr,
                     nullptr, 0);
    // Optional stages are always set so a previous pipeline's do not linger.
    ctx->GSSetShader(pipeline_->streamOutGs != nullptr ? pipeline_->streamOutGs.Get()
                     : d.geometryShader ? static_cast<D3D11Shader*>(d.geometryShader)->gs.Get()
                                        : nullptr,
                     nullptr, 0);
    ctx->HSSetShader(d.hullShader ? static_cast<D3D11Shader*>(d.hullShader)->hs.Get() : nullptr,
                     nullptr, 0);
    ctx->DSSetShader(d.domainShader ? static_cast<D3D11Shader*>(d.domainShader)->ds.Get() : nullptr,
                     nullptr, 0);
    boundBlend_ = pipeline_->blend;
    boundDepth_ = pipeline_->depth;
    ctx->OMSetBlendState(boundBlend_.Get(), blendFactor_, 0xFFFFFFFFu);
    ctx->RSSetState(pipeline_->raster.Get());
    ctx->OMSetDepthStencilState(pipeline_->depth.Get(), stencilRef_);
}

void D3D11Context::SetBlendFactor(const float rgba[4]) {
    if (std::memcmp(blendFactor_, rgba, sizeof(blendFactor_)) == 0)
        return;
    std::memcpy(blendFactor_, rgba, sizeof(blendFactor_));
    if (boundBlend_ != nullptr)
        device_.context->OMSetBlendState(boundBlend_.Get(), blendFactor_, 0xFFFFFFFFu);
}

void D3D11Context::SetStencilRef(std::uint32_t ref) {
    if (stencilRef_ == ref)
        return;
    stencilRef_ = ref;
    if (boundDepth_ != nullptr)
        device_.context->OMSetDepthStencilState(boundDepth_.Get(), stencilRef_);
}

void D3D11Context::SetVertexBuffer(std::uint32_t stream, Buffer* buffer, std::uint32_t stride,
                                   std::uint32_t offset) {
    ID3D11Buffer* b = buffer ? static_cast<D3D11Buffer*>(buffer)->buffer.Get() : nullptr;
    if (stream < kMaxVertexStreams) {
        InputStream& bound = inputs_[stream];
        if (bound.known && bound.buffer == b && bound.stride == stride && bound.offset == offset)
            return;
        bound = {b, stride, offset, true};
    }
    device_.context->IASetVertexBuffers(stream, 1, &b, &stride, &offset);
}

void D3D11Context::SetIndexBuffer(Buffer* buffer, Format format, std::uint32_t offset) {
    ID3D11Buffer* b = buffer ? static_cast<D3D11Buffer*>(buffer)->buffer.Get() : nullptr;
    if (indexInput_.known && indexInput_.buffer == b &&
        indexInput_.stride == static_cast<UINT>(format) && indexInput_.offset == offset)
        return;
    indexInput_ = {b, static_cast<UINT>(format), offset, true};
    device_.context->IASetIndexBuffer(b, ToDxgi(format), offset);
}

void D3D11Context::SetConstants(ShaderStage stage, std::uint32_t startRegister,
                                const Float4* data, std::uint32_t count) {
    if (startRegister >= kMaxConstantRegisters)
        return;
    count = (std::min)(count, kMaxConstantRegisters - startRegister);
    auto& shadow = constants_[static_cast<int>(stage)];
    std::memcpy(&shadow.registers[startRegister], data, count * sizeof(Float4));
    shadow.highWater = (std::max)(shadow.highWater, startRegister + count);
    shadow.dirty = true;
}

void D3D11Context::SetTexture(ShaderStage stage, std::uint32_t slot, Texture* texture) {
    if (slot >= MaxStageTextures(stage))
        return;
    auto* t = static_cast<D3D11Texture*>(texture);
    boundTextures_[static_cast<int>(stage)][slot] = t;
    ID3D11ShaderResourceView* srv = t != nullptr ? t->srv.Get() : nullptr;
    auto* ctx = device_.context.Get();
    switch (stage) {
    case ShaderStage::Vertex: ctx->VSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Pixel: ctx->PSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Geometry: ctx->GSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Hull: ctx->HSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Domain: ctx->DSSetShaderResources(slot, 1, &srv); break;
    default: break; // compute: bound per Dispatch
    }
}

void D3D11Context::SetShaderBuffer(ShaderStage stage, std::uint32_t slot, Buffer* buffer) {
    if (slot >= MaxStageTextures(stage))
        return;
    boundTextures_[static_cast<int>(stage)][slot] = nullptr;
    auto* b = static_cast<D3D11Buffer*>(buffer);
    ID3D11ShaderResourceView* srv = b != nullptr ? b->srv.Get() : nullptr;
    auto* ctx = device_.context.Get();
    if (b != nullptr) { // a buffer still bound for stream output cannot be read
        ID3D11Buffer* bound = nullptr;
        UINT none = 0;
        ctx->SOGetTargets(1, &bound);
        if (bound != nullptr) {
            if (bound == b->buffer.Get()) {
                ID3D11Buffer* empty = nullptr;
                ctx->SOSetTargets(1, &empty, &none);
            }
            bound->Release();
        }
    }
    switch (stage) {
    case ShaderStage::Vertex: ctx->VSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Pixel: ctx->PSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Geometry: ctx->GSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Hull: ctx->HSSetShaderResources(slot, 1, &srv); break;
    case ShaderStage::Domain: ctx->DSSetShaderResources(slot, 1, &srv); break;
    default: break;
    }
}

void D3D11Context::SetStreamOutputs(Buffer* const* buffers, std::uint32_t count, bool append) {
    ID3D11Buffer* targets[kMaxStreamOutputs] = {};
    UINT offsets[kMaxStreamOutputs] = {};
    for (std::uint32_t i = 0; i < kMaxStreamOutputs; ++i) {
        auto* b = i < count ? static_cast<D3D11Buffer*>(buffers[i]) : nullptr;
        targets[i] = b != nullptr ? b->buffer.Get() : nullptr;
        offsets[i] = append ? static_cast<UINT>(-1) : 0u;
    }
    ForgetInputs();
    device_.context->SOSetTargets(kMaxStreamOutputs, targets, offsets);
}

void D3D11Context::SetSampler(ShaderStage stage, std::uint32_t slot, const SamplerDesc& desc) {
    if (slot >= (std::min)(MaxStageTextures(stage), kMaxSamplers))
        return;
    ID3D11SamplerState* sampler = device_.Sampler(desc);
    auto* ctx = device_.context.Get();
    switch (stage) {
    case ShaderStage::Vertex: ctx->VSSetSamplers(slot, 1, &sampler); break;
    case ShaderStage::Pixel: ctx->PSSetSamplers(slot, 1, &sampler); break;
    case ShaderStage::Geometry: ctx->GSSetSamplers(slot, 1, &sampler); break;
    case ShaderStage::Hull: ctx->HSSetSamplers(slot, 1, &sampler); break;
    case ShaderStage::Domain: ctx->DSSetSamplers(slot, 1, &sampler); break;
    default: break; // compute: bound per Dispatch
    }
}

void D3D11Context::UpdateBuffer(Buffer* buffer, const void* data, std::size_t size) {
    auto* b = static_cast<D3D11Buffer*>(buffer);
    if (b == nullptr)
        return;
    size = (std::min)(size, b->desc.size);
    if (b->desc.usage == Usage::Dynamic) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(device_.context->Map(b->buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                           &mapped))) {
            std::memcpy(mapped.pData, data, size);
            device_.context->Unmap(b->buffer.Get(), 0);
        }
    } else {
        D3D11_BOX box{0, 0, 0, static_cast<UINT>(size), 1, 1};
        device_.context->UpdateSubresource(b->buffer.Get(), 0, &box, data, 0, 0);
    }
}

void D3D11Context::UpdateBufferRange(Buffer* buffer, std::size_t offset, const void* data,
                                     std::size_t size) {
    auto* b = static_cast<D3D11Buffer*>(buffer);
    if (b == nullptr || offset >= b->desc.size)
        return;
    size = (std::min)(size, b->desc.size - offset);
    if (b->desc.usage == Usage::Dynamic) {
        // WRITE_DISCARD drops the old contents: only a whole rewrite is valid.
        if (offset == 0 && size == b->desc.size)
            UpdateBuffer(buffer, data, size);
        return;
    }
    D3D11_BOX box{static_cast<UINT>(offset), 0, 0, static_cast<UINT>(offset + size), 1, 1};
    device_.context->UpdateSubresource(b->buffer.Get(), 0, &box, data, 0, 0);
}

void D3D11Context::UpdateTexture(Texture* texture, std::uint32_t mip, const RECT* rect,
                                 const void* data, std::uint32_t rowPitch) {
    UpdateTextureSlice(texture, 0, mip, rect, data, rowPitch, 0);
}

void D3D11Context::CopyTexture(Texture* destination, Texture* source) {
    auto* dst = static_cast<D3D11Texture*>(destination);
    auto* src = static_cast<D3D11Texture*>(source);
    if (dst == nullptr || src == nullptr || dst->texture == nullptr || src->texture == nullptr)
        return;
    if (src->desc.sampleCount > 1 && dst->desc.sampleCount <= 1)
        device_.Resolve(dst->texture.Get(), 0, src->texture.Get(), 0, src->desc);
    else
        device_.context->CopyResource(dst->texture.Get(), src->texture.Get());
}

void D3D11Context::FlushConstants() {
    for (int stage = 0; stage < kShaderStageCount; ++stage) {
        auto& shadow = constants_[stage];
        if (!shadow.dirty)
            continue;
        auto& cb = constantBuffers_[stage];
        if (cb == nullptr) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = sizeof(shadow.registers);
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_.device->CreateBuffer(&bd, nullptr, &cb)))
                continue;
            ID3D11Buffer* raw = cb.Get();
            switch (static_cast<ShaderStage>(stage)) {
            case ShaderStage::Vertex: device_.context->VSSetConstantBuffers(0, 1, &raw); break;
            case ShaderStage::Pixel: device_.context->PSSetConstantBuffers(0, 1, &raw); break;
            case ShaderStage::Geometry: device_.context->GSSetConstantBuffers(0, 1, &raw); break;
            case ShaderStage::Hull: device_.context->HSSetConstantBuffers(0, 1, &raw); break;
            case ShaderStage::Domain: device_.context->DSSetConstantBuffers(0, 1, &raw); break;
            default: break;
            }
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(device_.context->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, shadow.registers, shadow.highWater * sizeof(Float4));
            device_.context->Unmap(cb.Get(), 0);
        }
        shadow.dirty = false;
    }
}

void D3D11Context::Draw(std::uint32_t vertexCount, std::uint32_t startVertex) {
    FlushConstants();
    if (!BeginDraw())
        return;
    if (!IssueOverride())
        device_.context->Draw(vertexCount, startVertex);
    EndDraw();
}

void D3D11Context::DrawIndexed(std::uint32_t indexCount, std::uint32_t startIndex,
                               std::int32_t baseVertex) {
    FlushConstants();
    if (!BeginDraw())
        return;
    if (!IssueOverride())
        device_.context->DrawIndexed(indexCount, startIndex, baseVertex);
    EndDraw();
}

void D3D11Context::BeginTiming(const char* label) {
    if (!timingEnabled_)
        return;
    EndTiming();
    TimingFrame& f = timing_[timingIndex_];
    if (f.pending || f.count >= kMaxTimings)
        return; // results of this slot not read yet: skip timing this frame
    auto* d3d = device_.device.Get();
    if (f.disjoint == nullptr) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        if (FAILED(d3d->CreateQuery(&qd, &f.disjoint)))
            return;
    }
    while (f.stamps.size() < 2 * (f.count + 1)) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP, 0};
        ComPtr<ID3D11Query> q;
        if (FAILED(d3d->CreateQuery(&qd, &q)))
            return;
        f.stamps.push_back(q);
    }
    if (!f.begun) {
        device_.context->Begin(f.disjoint.Get());
        f.begun = true;
    }
    if (f.labels.size() <= f.count)
        f.labels.resize(f.count + 1);
    f.labels[f.count] = label != nullptr ? label : "";
    device_.context->End(f.stamps[2 * f.count].Get());
    timingOpen_ = true;
}

void D3D11Context::EndTiming() {
    if (!timingOpen_)
        return;
    TimingFrame& f = timing_[timingIndex_];
    device_.context->End(f.stamps[2 * f.count + 1].Get());
    ++f.count;
    timingOpen_ = false;
}

void D3D11Context::EndTimingFrame() {
    EndTiming();
    TimingFrame& f = timing_[timingIndex_];
    if (f.begun) {
        device_.context->End(f.disjoint.Get());
        f.begun = false;
        f.pending = true;
        timingIndex_ = (timingIndex_ + 1) % kTimingFrames;
    }
    PollTimings();
}

void D3D11Context::PollTimings() {
    for (std::uint32_t k = 1; k <= kTimingFrames; ++k) { // oldest first
        TimingFrame& f = timing_[(timingIndex_ + k) % kTimingFrames];
        if (!f.pending)
            continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (device_.context->GetData(f.disjoint.Get(), &dj, sizeof(dj),
                                     D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            break; // later frames cannot be ready either
        std::vector<GpuTiming> results;
        bool ok = !dj.Disjoint && dj.Frequency != 0;
        for (std::uint32_t i = 0; ok && i < f.count; ++i) {
            UINT64 t0 = 0, t1 = 0;
            ok = device_.context->GetData(f.stamps[2 * i].Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                 device_.context->GetData(f.stamps[2 * i + 1].Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
            if (ok)
                results.push_back({f.labels[i], t1 > t0 ? (t1 - t0) * 1000.0 / dj.Frequency : 0.0});
        }
        if (ok) {
            latestTimings_.swap(results);
            latestReady_ = true;
        }
        f.pending = false;
        f.count = 0;
    }
}

bool D3D11Context::LatestTimings(std::vector<GpuTiming>* out) {
    if (!latestReady_)
        return false;
    *out = latestTimings_;
    latestReady_ = false;
    return true;
}

void D3D11Context::DrawIndexedInstanced(std::uint32_t indexCount, std::uint32_t instanceCount,
                                        std::uint32_t startIndex, std::int32_t baseVertex) {
    FlushConstants();
    if (!BeginDraw())
        return;
    if (!IssueOverride())
        device_.context->DrawIndexedInstanced(indexCount, instanceCount, startIndex, baseVertex, 0);
    EndDraw();
}

void D3D11Context::CopyTextureSubresource(Texture* destination, std::uint32_t destSlice,
                                          std::uint32_t destMip, Texture* source,
                                          std::uint32_t sourceSlice, std::uint32_t sourceMip) {
    auto* dst = static_cast<D3D11Texture*>(destination);
    auto* src = static_cast<D3D11Texture*>(source);
    if (dst == nullptr || src == nullptr || dst->Resource() == nullptr || src->Resource() == nullptr)
        return;
    const UINT d = D3D11CalcSubresource(destMip, destSlice, dst->desc.mipLevels);
    const UINT s = D3D11CalcSubresource(sourceMip, sourceSlice, src->desc.mipLevels);
    if (src->desc.sampleCount > 1 && dst->desc.sampleCount <= 1)
        device_.Resolve(dst->Resource(), d, src->Resource(), s, src->desc);
    else
        device_.context->CopySubresourceRegion(dst->Resource(), d, 0, 0, 0, src->Resource(), s,
                                               nullptr);
}

const char* FeatureLevelName(D3D_FEATURE_LEVEL level) {
    switch (level) {
    case D3D_FEATURE_LEVEL_11_1:
        return "11_1";
    case D3D_FEATURE_LEVEL_11_0:
        return "11_0";
    case D3D_FEATURE_LEVEL_10_1:
        return "10_1";
    default:
        return "10_0";
    }
}

} // namespace

std::unique_ptr<Device> CreateD3D11Device(const DeviceOptions& options, std::string* error) {
    auto result = std::make_unique<D3D11Device>();
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (options.debugLayer)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = E_FAIL;
    // A chosen GPU (File > GPU): D3D11 then needs D3D_DRIVER_TYPE_UNKNOWN.
    ComPtr<IDXGIAdapter> chosen;
    if (options.adapter != nullptr)
        options.adapter->QueryInterface(__uuidof(IDXGIAdapter),
                                        reinterpret_cast<void**>(chosen.GetAddressOf()));
    const D3D_DRIVER_TYPE driverType =
        chosen != nullptr ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE;
    for (int attempt = 0; attempt < 2 && FAILED(hr); ++attempt) {
        // 11_1 is rejected with E_INVALIDARG on runtimes that predate it.
        const UINT first = attempt == 0 ? 0 : 1;
        hr = D3D11CreateDevice(chosen.Get(), driverType, nullptr, flags, levels + first,
                               static_cast<UINT>(std::size(levels) - first), D3D11_SDK_VERSION,
                               &result->device, &obtained, &result->context);
        if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
            flags &= ~D3D11_CREATE_DEVICE_DEBUG; // SDK layers not installed
            --attempt;
        }
    }
    if (FAILED(hr)) {
        if (error != nullptr)
            *error = "D3D11CreateDevice failed";
        return nullptr;
    }
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(result->device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(__uuidof(IDXGIFactory2),
                                  reinterpret_cast<void**>(result->factory.GetAddressOf())))) {
        if (error != nullptr)
            *error = "DXGI 1.2 factory is unavailable";
        return nullptr;
    }
    result->description = std::string("D3D11 FL ") + FeatureLevelName(obtained);
    result->immediate = std::make_unique<D3D11Context>(*result);
    return result;
}

} // namespace mikudancestudio::rhi

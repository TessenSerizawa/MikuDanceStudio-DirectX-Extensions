// RHI smoke test for the DX11 and DX12 backends.
//
// Draws a textured quad with an SM3-era ("legacy syntax") shader compiled to
// SM5, the same path MME effects will take, and reads the pixels back:
//   * register(cN) constants must land at the D3D9 register offset;
//   * tex2D / sampler2D must bind to t0/s0;
//   * dynamic vertex buffers, index buffers, depth and blending must work;
//   * a swap chain on a hidden window must present a few frames.
// Exit code 77 (skipped) when neither backend can be created.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "mikudancestudio/rhi/rhi.hpp"

using namespace mikudancestudio::rhi;

namespace {

const char kShader[] = R"(
float4 Unused     : register(c0);
float4 TintColor  : register(c5);
sampler2D BaseSampler : register(s0);

struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(float3 pos : POSITION, float2 uv : TEXCOORD0) {
    VSOut o;
    o.pos = float4(pos, 1.0);
    o.uv = uv;
    return o;
}

// The pixel shader takes the whole VS output: D3D12 validates stage linkage
// when the pipeline is created and rejects mismatched input registers.
float4 PSMain(VSOut i) : COLOR0 {
    return tex2D(BaseSampler, i.uv) * TintColor;
}
)";

struct Vertex {
    float x, y, z, u, v;
};

int g_failures = 0;

void Check(bool condition, const char* backend, const char* what) {
    if (!condition) {
        std::printf("[%s] FAIL: %s\n", backend, what);
        ++g_failures;
    }
}

bool Near(std::uint8_t value, int expected) {
    return std::abs(static_cast<int>(value) - expected) <= 2;
}

HWND CreateHiddenWindow() {
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "MdsRhiSmokeTest";
    RegisterClassA(&wc);
    return CreateWindowExA(0, wc.lpszClassName, "rhi", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128,
                           nullptr, nullptr, wc.hInstance, nullptr);
}

// Returns false when the backend is unavailable (skipped).
bool RunBackend(Backend backend, const char* name) {
    DeviceOptions options;
    char debug[4] = {};
    options.debugLayer =
        GetEnvironmentVariableA("MIKUDANCESTUDIO_RHI_DEBUG", debug, sizeof(debug)) > 0 &&
        debug[0] == '1';
    std::string error;
    auto device = CreateDevice(backend, options, &error);
    if (device == nullptr) {
        std::printf("[%s] SKIP: %s\n", name, error.c_str());
        return false;
    }
    std::printf("[%s] %s\n", name, device->Description());

    std::vector<std::uint8_t> vsCode, psCode;
    std::string messages;
    if (!CompileShader(kShader, sizeof(kShader) - 1, "rhi_smoke", "VSMain", "vs_5_0", true,
                       &vsCode, &messages) ||
        !CompileShader(kShader, sizeof(kShader) - 1, "rhi_smoke", "PSMain", "ps_5_0", true,
                       &psCode, &messages)) {
        std::printf("[%s] FAIL: shader compile: %s\n", name, messages.c_str());
        ++g_failures;
        return true;
    }
    auto vs = device->CreateShader(ShaderStage::Vertex, vsCode.data(), vsCode.size());
    auto ps = device->CreateShader(ShaderStage::Pixel, psCode.data(), psCode.size());
    Check(vs && ps, name, "CreateShader");

    constexpr std::uint32_t kSize = 64;
    TextureDesc rtDesc;
    rtDesc.width = rtDesc.height = kSize;
    rtDesc.format = Format::RGBA8_UNorm;
    rtDesc.bindFlags = BindRenderTarget | BindShaderResource;
    auto target = device->CreateTexture(rtDesc, nullptr, 0);
    TextureDesc dsDesc = rtDesc;
    dsDesc.format = Format::D24_UNorm_S8_UInt;
    dsDesc.bindFlags = BindDepthStencil;
    auto depth = device->CreateTexture(dsDesc, nullptr, 0);
    const std::uint8_t texel[4] = {255, 255, 0, 255};
    TextureDesc texDesc;
    texDesc.width = texDesc.height = 1;
    auto texture = device->CreateTexture(texDesc, texel, 4);
    Check(target && depth && texture, name, "CreateTexture");

    PipelineDesc pd;
    pd.vertexShader = vs.get();
    pd.pixelShader = ps.get();
    pd.inputLayout = {{"POSITION", 0, Format::RGB32_Float, 0, 0},
                      {"TEXCOORD", 0, Format::RG32_Float, 12, 0}};
    pd.raster.cull = Cull::None;
    auto opaque = device->CreatePipeline(pd);
    pd.blend.enable = true;
    pd.blend.src = Blend::SrcAlpha;
    pd.blend.dst = Blend::InvSrcAlpha;
    pd.depthStencil.depthWrite = false;
    auto blended = device->CreatePipeline(pd);
    Check(opaque && blended, name, "CreatePipeline");
    if (!vs || !ps || !target || !depth || !texture || !opaque || !blended)
        return true;

    // Left-half quad (opaque) at z=0.5, then a full-screen quad (blended) at
    // z=0.75: depth keeps the left half, only the right half is blended.
    const Vertex left[4] = {{-1, 1, 0.5f, 0, 0}, {0, 1, 0.5f, 1, 0},
                            {-1, -1, 0.5f, 0, 1}, {0, -1, 0.5f, 1, 1}};
    const Vertex full[4] = {{-1, 1, 0.75f, 0, 0}, {1, 1, 0.75f, 1, 0},
                            {-1, -1, 0.75f, 0, 1}, {1, -1, 0.75f, 1, 1}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    BufferDesc vbDesc{sizeof(left), BindVertex, Usage::Dynamic};
    auto vb = device->CreateBuffer(vbDesc, left);
    BufferDesc ibDesc{sizeof(indices), BindIndex, Usage::Immutable};
    auto ib = device->CreateBuffer(ibDesc, indices);
    Check(vb && ib, name, "CreateBuffer");
    if (!vb || !ib)
        return true;

    auto& ctx = device->ImmediateContext();
    Texture* colors[] = {target.get()};
    ctx.SetRenderTargets(colors, 1, depth.get());
    const float clear[4] = {0, 0, 1, 1};
    ctx.ClearColor(target.get(), clear);
    ctx.ClearDepthStencil(depth.get(), 1.0f, 0);
    Viewport vp;
    vp.width = vp.height = static_cast<float>(kSize);
    ctx.SetViewport(vp);
    ctx.SetTexture(ShaderStage::Pixel, 0, texture.get());
    SamplerDesc sampler;
    sampler.addressU = sampler.addressV = Address::Clamp;
    ctx.SetSampler(ShaderStage::Pixel, 0, sampler);
    ctx.SetIndexBuffer(ib.get(), Format::R16_UInt, 0);
    ctx.SetVertexBuffer(0, vb.get(), sizeof(Vertex), 0);

    // Pass 1: opaque left half, tint (1, 0.5, 1, 1) -> (255, 128, 0).
    const Float4 junk = {9, 9, 9, 9};
    ctx.SetConstants(ShaderStage::Pixel, 0, &junk, 1);
    const Float4 tint = {1.0f, 0.5f, 1.0f, 1.0f};
    ctx.SetConstants(ShaderStage::Pixel, 5, &tint, 1);
    ctx.SetPipeline(opaque.get());
    ctx.DrawIndexed(6, 0, 0);

    // Pass 2: same dynamic VB rewritten to a full-screen quad, 50% alpha
    // white*yellow, behind pass 1 -> only the right half changes.
    ctx.UpdateBuffer(vb.get(), full, sizeof(full));
    const Float4 halfAlpha = {1.0f, 1.0f, 1.0f, 0.5f};
    ctx.SetConstants(ShaderStage::Pixel, 5, &halfAlpha, 1);
    ctx.SetPipeline(blended.get());
    ctx.DrawIndexed(6, 0, 0);

    std::vector<std::uint8_t> pixels;
    Check(device->ReadTexture(target.get(), &pixels), name, "ReadTexture");
    if (pixels.size() == kSize * kSize * 4) {
        const std::uint8_t* l = &pixels[(kSize / 2 * kSize + kSize / 4) * 4];
        const std::uint8_t* r = &pixels[(kSize / 2 * kSize + 3 * kSize / 4) * 4];
        char what[128];
        std::snprintf(what, sizeof(what), "left pixel %u,%u,%u expected 255,128,0", l[0], l[1],
                      l[2]);
        Check(Near(l[0], 255) && Near(l[1], 128) && Near(l[2], 0), name, what);
        // yellow(255,255,0)*0.5 + blue(0,0,255)*0.5
        std::snprintf(what, sizeof(what), "right pixel %u,%u,%u expected 128,128,128", r[0],
                      r[1], r[2]);
        Check(Near(r[0], 128) && Near(r[1], 128) && Near(r[2], 128), name, what);
    }

    // Swap chain: present a few frames on a hidden window (exercises the
    // frame ring and resource state tracking of the D3D12 backend).
    HWND hwnd = CreateHiddenWindow();
    if (hwnd != nullptr) {
        auto swapChain = device->CreateSwapChain(hwnd, 128, 128, Format::RGBA8_UNorm);
        Check(swapChain != nullptr, name, "CreateSwapChain");
        if (swapChain != nullptr) {
            for (int frame = 0; frame < 4; ++frame) {
                Texture* back[] = {swapChain->BackBuffer()};
                ctx.SetRenderTargets(back, 1, nullptr);
                const float c[4] = {0.1f * frame, 0, 0, 1};
                ctx.ClearColor(back[0], c);
                Viewport full128;
                full128.width = full128.height = 128;
                ctx.SetViewport(full128);
                ctx.SetTexture(ShaderStage::Pixel, 0, target.get()); // previous result
                ctx.SetPipeline(opaque.get());
                ctx.DrawIndexed(6, 0, 0); // needs a PSO variant without depth
                swapChain->Present(0);
            }
            Check(swapChain->Resize(96, 96), name, "SwapChain::Resize");
            device->WaitIdle();
        }
        DestroyWindow(hwnd);
    }
    return true;
}

} // namespace

int main() {
    const bool ran11 = RunBackend(Backend::D3D11, "D3D11");
    const bool ran12 = RunBackend(Backend::D3D12, "D3D12");
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    if (!ran11 && !ran12)
        return 77;
    std::printf("PASS\n");
    return 0;
}

// Effect runtime on the GPU: an MME-style SM3 effect on DX11 and DX12, and an
// SM6.0 effect on DX12 (compiled by DXC).  Each draws a quad that a
// row-major WORLDVIEWPROJECTION matrix moves onto the right half of the
// target, so wrong matrix packing, constant offsets, texture/sampler binding
// or uniform-argument wrappers all show up as wrong pixels.
//
// Exit 77 (skipped) when no backend is available.  SM6 checks are skipped,
// with the reason printed, when dxcompiler.dll/dxil.dll or an SM6.0 GPU is
// missing.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "mikudancestudio/effect/fx_effect.hpp"

using namespace mikudancestudio;
using namespace mikudancestudio::effect;

namespace {

const char kLegacyEffect[] = R"FX(
float4x4 WVP : WORLDVIEWPROJECTION;
float4 Diffuse : DIFFUSE = float4(1, 1, 1, 1);
texture Tex : MATERIALTEXTURE;
sampler TexSampler = sampler_state {
    texture = <Tex>; MinFilter = POINT; MagFilter = POINT; AddressU = CLAMP; AddressV = CLAMP;
};
struct VS_OUT { float4 Pos : POSITION; float2 Tex : TEXCOORD0; };
VS_OUT VS(float4 Pos : POSITION, float2 Tex : TEXCOORD0) {
    VS_OUT o; o.Pos = mul(Pos, WVP); o.Tex = Tex; return o;
}
float4 PS(VS_OUT i, uniform bool useTexture) : COLOR0 {
    float4 c = Diffuse;
    if (useTexture) c *= tex2D(TexSampler, i.Tex);
    return c;
}
technique MainTec < string MMDPass = "object"; > {
    pass DrawObject {
        CullMode = NONE; ZEnable = FALSE;
        VertexShader = compile vs_3_0 VS();
        PixelShader  = compile ps_3_0 PS(true);
    }
}
)FX";

const char kSm6Effect[] = R"FX(
cbuffer Scene {
    float4x4 WVP : WORLDVIEWPROJECTION;
    float4 Diffuse : DIFFUSE < string Object = "Geometry"; >;
};
Texture2D<float4> Tex : MATERIALTEXTURE;
SamplerState PointClamp = sampler_state {
    Filter = MIN_MAG_MIP_POINT; AddressU = CLAMP; AddressV = CLAMP;
};
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut VS(float3 pos : POSITION, float2 uv : TEXCOORD0) {
    VSOut o; o.pos = mul(float4(pos, 1), WVP); o.uv = uv; return o;
}
float4 PS(VSOut i, uniform float scale) : SV_Target {
    return Tex.Sample(PointClamp, i.uv) * Diffuse * scale;
}
technique11 MainTec < string MMDPass = "object"; > {
    pass DrawObject {
        CullMode = NONE; ZEnable = FALSE;
        SetVertexShader(CompileShader(vs_6_0, VS()));
        SetPixelShader(CompileShader(ps_6_0, PS(1.0)));
    }
}
)FX";

struct Vertex {
    float x, y, z, u, v;
};

int g_failures = 0;

void Check(bool condition, const char* backend, const std::string& what) {
    if (!condition) {
        std::printf("[%s] FAIL: %s\n", backend, what.c_str());
        ++g_failures;
    }
}

bool Near(std::uint8_t value, int expected) {
    return std::abs(static_cast<int>(value) - expected) <= 2;
}

// Draws with `fx` and checks: left half = clear (blue), right half = 255,128,0.
void DrawAndCheck(rhi::Device& device, FxEffect& fx, const char* label) {
    constexpr std::uint32_t kSize = 64;
    rhi::TextureDesc rtDesc;
    rtDesc.width = rtDesc.height = kSize;
    rtDesc.bindFlags = rhi::BindRenderTarget;
    auto target = device.CreateTexture(rtDesc, nullptr, 0);
    const std::uint8_t texel[4] = {255, 255, 0, 255};
    rhi::TextureDesc texDesc;
    auto texture = device.CreateTexture(texDesc, texel, 4);
    const Vertex quad[4] = {{-1, 1, 0.5f, 0, 0}, {1, 1, 0.5f, 1, 0},
                            {-1, -1, 0.5f, 0, 1}, {1, -1, 0.5f, 1, 1}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    auto vb = device.CreateBuffer({sizeof(quad), rhi::BindVertex, rhi::Usage::Immutable}, quad);
    auto ib = device.CreateBuffer({sizeof(indices), rhi::BindIndex, rhi::Usage::Immutable}, indices);
    if (!target || !texture || !vb || !ib) {
        Check(false, label, "resource creation");
        return;
    }

    // D3DX-style row-major matrix: x' = 0.5x + 0.5 (row vector * matrix).
    const float wvp[16] = {0.5f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.5f, 0, 0, 1};
    const float diffuse[4] = {1.0f, 0.5f, 1.0f, 1.0f};
    Check(fx.SetMatrix(fx.FindParameterBySemantic("WorldViewProjection"), wvp), label,
          "WVP by semantic");
    Check(fx.SetFloats(fx.FindParameterBySemantic("DIFFUSE"), diffuse, 4), label, "DIFFUSE");
    Check(fx.SetTexture(fx.FindParameterBySemantic("MATERIALTEXTURE"), texture.get()), label,
          "MATERIALTEXTURE");
    fx.SetVertexLayout({{"POSITION", 0, rhi::Format::RGB32_Float, 0, 0},
                        {"TEXCOORD", 0, rhi::Format::RG32_Float, 12, 0}});

    auto& ctx = device.ImmediateContext();
    rhi::Texture* colors[] = {target.get()};
    ctx.SetRenderTargets(colors, 1, nullptr);
    const float blue[4] = {0, 0, 1, 1};
    ctx.ClearColor(target.get(), blue);
    rhi::Viewport vp;
    vp.width = vp.height = static_cast<float>(kSize);
    ctx.SetViewport(vp);
    ctx.SetVertexBuffer(0, vb.get(), sizeof(Vertex), 0);
    ctx.SetIndexBuffer(ib.get(), rhi::Format::R16_UInt, 0);

    rhi::PipelineDesc host; // MMD-like inherited state
    host.depthStencilFormat = rhi::Format::Unknown;
    const int technique = fx.FindTechnique("MainTec");
    Check(technique == 0 && fx.PassCount(0) == 1, label, "technique lookup");
    std::string error;
    if (!fx.ApplyPass(ctx, 0, 0, host, &error)) {
        Check(false, label, "ApplyPass: " + error);
        return;
    }
    ctx.DrawIndexed(6, 0, 0);

    std::vector<std::uint8_t> pixels;
    Check(device.ReadTexture(target.get(), &pixels), label, "ReadTexture");
    if (pixels.size() != kSize * kSize * 4)
        return;
    const std::uint8_t* l = &pixels[(kSize / 2 * kSize + kSize / 4) * 4];
    const std::uint8_t* r = &pixels[(kSize / 2 * kSize + 3 * kSize / 4) * 4];
    char what[160];
    std::snprintf(what, sizeof(what), "left %u,%u,%u expected 0,0,255", l[0], l[1], l[2]);
    Check(Near(l[0], 0) && Near(l[1], 0) && Near(l[2], 255), label, what);
    std::snprintf(what, sizeof(what), "right %u,%u,%u expected 255,128,0", r[0], r[1], r[2]);
    Check(Near(r[0], 255) && Near(r[1], 128) && Near(r[2], 0), label, what);
    for (const auto& w : fx.Warnings())
        std::printf("[%s] warning: %s\n", label, w.c_str());
}

// ---- compute, effect resources, stream output (SM5) -------------------------
const char kComputeEffect[] = R"FX(
Texture2D<float4> Out : RENDERCOLORTARGET;
RWTexture2D<float4> OutUav < string Texture = "Out"; >;

RWStructuredBuffer<float4> Colors < int Count = 2 * 2; >;
StructuredBuffer<float4> ColorsRead < string Resource = "Colors"; >;
RWTexture3D<float4> Volume < int Width = 2; int Height = 2; int Depth = 2; string Format = "A16B16G16R16F"; >;
Texture3D<float4> VolumeRead < string Resource = "Volume"; >;
RWByteAddressBuffer Captured < int Size = 4096; >;
ByteAddressBuffer CapturedRead < string Resource = "Captured"; >;

[numthreads(8, 8, 1)]
void FillTarget(uint3 id : SV_DispatchThreadID) { OutUav[id.xy] = float4(0.25, 0.5, 1, 1); }

[numthreads(2, 2, 2)]
void FillResources(uint3 id : SV_DispatchThreadID) {
    if (id.z == 0)
        Colors[id.y * 2 + id.x] = float4(1, 0.5, 0, 1);
    Volume[id] = float4(0, 1, 0, 1);
}

struct V { float4 Pos : SV_Position; float2 Tex : TEXCOORD0; };
V VS(float3 pos : POSITION, float2 uv : TEXCOORD0) { V o; o.Pos = float4(pos, 1); o.Tex = uv; return o; }
float4 PS(V v) : SV_Target { return ColorsRead[3] * 0.5 + VolumeRead.Load(int4(1, 1, 1, 0)) * 0.5; }

[maxvertexcount(3)]
void GS(triangle V v[3], inout TriangleStream<V> s) { s.Append(v[0]); s.Append(v[1]); s.Append(v[2]); }

// The first captured vertex is (-1, 1, 0.5, 1): white when stream output worked.
[numthreads(8, 8, 1)]
void CheckCapture(uint3 id : SV_DispatchThreadID) {
    const float4 p = asfloat(CapturedRead.Load4(0));
    OutUav[id.xy] = all(abs(p - float4(-1, 1, 0.5, 1)) < 0.001) ? float4(1, 1, 1, 1) : float4(1, 0, 0, 1);
}

technique T {
    pass Target { ComputeShader = compile cs_5_0 FillTarget(); }
    pass Resources < string Dispatch = "1,1,1"; > { ComputeShader = compile cs_5_0 FillResources(); }
    pass Draw { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); }
    pass Capture < string StreamOut = "Captured"; > {
        VertexShader = compile vs_5_0 VS();
        GeometryShader = ConstructGSWithSO(CompileShader(gs_5_0, GS()), "SV_Position.xyzw");
    }
    pass Verify { ComputeShader = compile cs_5_0 CheckCapture(); }
}
)FX";

void ComputeTests(rhi::Device& device, const char* label) {
    std::string error;
    auto fx = FxEffect::LoadFromMemory(device, kComputeEffect, "compute_test.fx", {}, &error);
    Check(fx != nullptr, label, "compute effect load: " + error);
    if (fx == nullptr)
        return;
    constexpr std::uint32_t kSize = 16;
    rhi::TextureDesc rtDesc;
    rtDesc.width = rtDesc.height = kSize;
    rtDesc.bindFlags = rhi::BindRenderTarget | rhi::BindShaderResource | rhi::BindUnorderedAccess;
    auto target = device.CreateTexture(rtDesc, nullptr, 0);
    if (target == nullptr || (target->Desc().bindFlags & rhi::BindUnorderedAccess) == 0) {
        Check(false, label, "writable RGBA8 render target");
        return;
    }
    Check(fx->SetTexture(fx->FindParameter("Out"), target.get()), label, "Out parameter");
    Check(fx->PassHasCompute(0, 0) && fx->PassComputeOutputs(0, 0).size() == 1, label,
          "compute pass outputs");
    auto& ctx = device.ImmediateContext();
    const auto pixel = [&](std::uint32_t x, std::uint32_t y) {
        std::vector<std::uint8_t> pixels;
        std::array<int, 3> rgb{-1, -1, -1};
        if (device.ReadTexture(target.get(), &pixels) && pixels.size() == kSize * kSize * 4) {
            const std::uint8_t* p = &pixels[(y * kSize + x) * 4];
            rgb = {p[0], p[1], p[2]};
        }
        return rgb;
    };
    char what[160];

    // 1. RWTexture2D into a RENDERCOLORTARGET texture (default dispatch size).
    Check(fx->DispatchPass(ctx, 0, 0, &error), label, "dispatch Target: " + error);
    auto c = pixel(kSize - 1, kSize - 1);
    std::snprintf(what, sizeof(what), "compute target %d,%d,%d expected 64,128,255", c[0], c[1], c[2]);
    Check(Near(static_cast<std::uint8_t>(c[0]), 64) && Near(static_cast<std::uint8_t>(c[1]), 128) &&
              Near(static_cast<std::uint8_t>(c[2]), 255),
          label, what);

    // 2. Effect buffer + 3D texture written by compute, read by a pixel shader.
    Check(fx->DispatchPass(ctx, 0, 1, &error), label, "dispatch Resources: " + error);
    const Vertex quad[4] = {{-1, 1, 0.5f, 0, 0}, {1, 1, 0.5f, 1, 0},
                            {-1, -1, 0.5f, 0, 1}, {1, -1, 0.5f, 1, 1}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    auto vb = device.CreateBuffer({sizeof(quad), rhi::BindVertex, rhi::Usage::Immutable}, quad);
    auto ib = device.CreateBuffer({sizeof(indices), rhi::BindIndex, rhi::Usage::Immutable}, indices);
    fx->SetVertexLayout({{"POSITION", 0, rhi::Format::RGB32_Float, 0, 0},
                         {"TEXCOORD", 0, rhi::Format::RG32_Float, 12, 0}});
    rhi::Texture* colors[] = {target.get()};
    ctx.SetRenderTargets(colors, 1, nullptr);
    rhi::Viewport vp;
    vp.width = vp.height = static_cast<float>(kSize);
    ctx.SetViewport(vp);
    ctx.SetVertexBuffer(0, vb.get(), sizeof(Vertex), 0);
    ctx.SetIndexBuffer(ib.get(), rhi::Format::R16_UInt, 0);
    rhi::PipelineDesc host;
    host.depthStencilFormat = rhi::Format::Unknown;
    host.raster.cull = rhi::Cull::None;
    if (fx->ApplyPass(ctx, 0, 2, host, &error)) {
        ctx.DrawIndexed(6, 0, 0);
        c = pixel(kSize / 2, kSize / 2);
        std::snprintf(what, sizeof(what), "buffer + volume read %d,%d,%d expected 128,191,0", c[0], c[1], c[2]);
        Check(Near(static_cast<std::uint8_t>(c[0]), 128) && Near(static_cast<std::uint8_t>(c[1]), 191) &&
                  Near(static_cast<std::uint8_t>(c[2]), 0),
              label, what);
    } else {
        Check(false, label, "ApplyPass Draw: " + error);
    }

    // 3. Geometry-shader stream output into an effect buffer, checked by compute.
    Check(fx->PassHasStreamOutput(0, 3), label, "stream-output pass");
    fx->BeginStreamOutput();
    if (fx->ApplyPass(ctx, 0, 3, host, &error)) {
        ctx.DrawIndexed(6, 0, 0);
        ctx.SetStreamOutput(nullptr, false);
        Check(fx->DispatchPass(ctx, 0, 4, &error), label, "dispatch Verify: " + error);
        c = pixel(1, 1);
        std::snprintf(what, sizeof(what), "stream output check %d,%d,%d expected 255,255,255", c[0], c[1], c[2]);
        Check(c[0] == 255 && c[1] == 255 && c[2] == 255, label, what);
    } else {
        Check(false, label, "ApplyPass Capture: " + error);
    }
}

// FXC errors quote the source line with a caret under the column.
void ErrorExcerptTest(rhi::Device& device, const char* label) {
    const char kBroken[] =
        "float4 VS(float4 p : POSITION) : SV_Position { return p; }\n"
        "float4 PS() : SV_Target { return undefinedValue; }\n"
        "technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }\n";
    std::string error;
    auto fx = FxEffect::LoadFromMemory(device, kBroken, "broken.fx", {}, &error);
    Check(fx == nullptr, label, "broken effect must fail");
    Check(error.find("undefinedValue") != std::string::npos && error.find('^') != std::string::npos &&
              error.find("(2,") != std::string::npos,
          label, "error excerpt with file(line) and caret, got:\n" + error);
}

// Alpha test of the device in SM5 passes, a render target left bound as a
// texture (D3D12 must mask it), and the small mips of a BC1 texture.
const char kStateEffect[] = R"FX(
float Alpha = 1;
Texture2D<float4> Tex : MATERIALTEXTURE;
SamplerState PointClamp = sampler_state { Filter = MIN_MAG_MIP_POINT; AddressU = CLAMP; AddressV = CLAMP; };
float4 VS(float3 p : POSITION) : SV_Position { return float4(p, 1); }
float4 PS(float4 p : SV_Position) : SV_Target { return float4(1, 0, 0, Alpha); }
float4 MipPS(float4 p : SV_Position) : SV_Target { return float4(Tex.SampleLevel(PointClamp, float2(0.5, 0.5), 3).rgb, 1); }
technique Main { pass P { CullMode = NONE; ZEnable = FALSE;
    VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
technique Off { pass P { CullMode = NONE; ZEnable = FALSE; AlphaTestEnable = FALSE;
    VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
technique Mip { pass P { CullMode = NONE; ZEnable = FALSE;
    VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 MipPS(); } }
)FX";

void StateTests(rhi::Device& device, const char* label) {
    std::string error;
    auto fx = FxEffect::LoadFromMemory(device, kStateEffect, "state_test.fx", {}, &error);
    Check(fx != nullptr, label, "state effect load: " + error);
    if (fx == nullptr)
        return;
    rhi::TextureDesc rtDesc;
    rtDesc.width = rtDesc.height = 16;
    rtDesc.bindFlags = rhi::BindRenderTarget | rhi::BindShaderResource;
    auto target = device.CreateTexture(rtDesc, nullptr, 0);
    const float triangle[9] = {-1, 3, 0.5f, 3, -1, 0.5f, -1, -1, 0.5f};
    auto vb = device.CreateBuffer({sizeof(triangle), rhi::BindVertex, rhi::Usage::Immutable}, triangle);
    rhi::TextureDesc bcDesc;
    bcDesc.width = bcDesc.height = 8;
    bcDesc.mipLevels = 4;
    bcDesc.format = rhi::Format::BC1_UNorm;
    auto bc = device.CreateTexture(bcDesc, nullptr, 0);
    if (!target || !vb || !bc)
        return Check(false, label, "state test resources");
    auto& ctx = device.ImmediateContext();
    // Red 8x8, 4x4, 2x2; green 1x1 (RGB565 end points, all indices 0).
    for (std::uint32_t mip = 0; mip < 4; ++mip) {
        const std::uint8_t lo = mip == 3 ? 0xE0 : 0x00, hi = mip == 3 ? 0x07 : 0xF8;
        std::uint8_t blocks[4 * 8] = {};
        for (int b = 0; b < 4; ++b) {
            blocks[b * 8] = blocks[b * 8 + 2] = lo;
            blocks[b * 8 + 1] = blocks[b * 8 + 3] = hi;
        }
        const LONG size = static_cast<LONG>(8u >> mip);
        const RECT rect{0, 0, size, size};
        ctx.UpdateTexture(bc.get(), mip, &rect, blocks, mip == 0 ? 16 : 8);
    }
    fx->SetTexture(fx->FindParameterBySemantic("MATERIALTEXTURE"), bc.get());
    fx->SetVertexLayout({{"POSITION", 0, rhi::Format::RGB32_Float, 0, 0}});
    const auto draw = [&](const char* technique, float alpha, std::uint8_t out[4]) {
        rhi::Texture* colors[] = {target.get()};
        ctx.SetRenderTargets(colors, 1, nullptr);
        const float blue[4] = {0, 0, 1, 1};
        ctx.ClearColor(target.get(), blue);
        rhi::Viewport vp;
        vp.width = vp.height = 16;
        ctx.SetViewport(vp);
        ctx.SetTexture(rhi::ShaderStage::Pixel, 5, target.get()); // left over from an earlier pass
        ctx.SetVertexBuffer(0, vb.get(), 12, 0);
        fx->SetFloats(fx->FindParameter("Alpha"), &alpha, 1);
        rhi::PipelineDesc host;
        host.depthStencilFormat = rhi::Format::Unknown;
        std::string message;
        std::vector<std::uint8_t> pixels;
        if (!fx->ApplyPass(ctx, static_cast<std::uint32_t>(fx->FindTechnique(technique)), 0, host, &message))
            return Check(false, label, "state ApplyPass: " + message);
        ctx.Draw(3, 0);
        if (device.ReadTexture(target.get(), &pixels) && pixels.size() == 16 * 16 * 4)
            std::copy_n(&pixels[(8 * 16 + 8) * 4], 4, out);
    };
    std::uint8_t c[4] = {};
    fx->SetHostAlphaTest(true, rhi::Compare::GreaterEqual, 1.0f / 255.0f);
    draw("Main", 0.0f, c);
    Check(c[0] == 0 && c[2] == 255, label, "alpha 0 is discarded by the device's alpha test");
    draw("Main", 1.0f, c);
    Check(c[0] == 255 && c[2] == 0, label, "alpha 1 passes the alpha test (target also bound as a texture)");
    draw("Off", 0.0f, c);
    Check(c[0] == 255 && c[2] == 0, label, "AlphaTestEnable = FALSE in the pass wins");
    fx->SetHostAlphaTest(false, rhi::Compare::GreaterEqual, 1.0f / 255.0f);
    draw("Main", 0.0f, c);
    Check(c[0] == 255 && c[2] == 0, label, "no alpha test when the device has none");
    draw("Mip", 1.0f, c);
    Check(c[0] == 0 && c[1] == 255, label, "1x1 mip of a BC1 texture is uploaded");
}

// Timestamp sections come back a few frames later.
void TimingTest(rhi::Device& device, const char* label) {
    auto& ctx = device.ImmediateContext();
    rhi::TextureDesc rtDesc;
    rtDesc.width = rtDesc.height = 8;
    rtDesc.bindFlags = rhi::BindRenderTarget;
    auto target = device.CreateTexture(rtDesc, nullptr, 0);
    if (target == nullptr)
        return;
    ctx.SetTimingEnabled(true);
    std::vector<rhi::GpuTiming> timings;
    bool got = false;
    for (int frame = 0; frame < 12 && !got; ++frame) {
        ctx.BeginTiming("clear");
        const float red[4] = {1, 0, 0, 1};
        ctx.ClearColor(target.get(), red);
        ctx.EndTimingFrame();
        device.Flush();
        device.WaitIdle();
        got = ctx.LatestTimings(&timings);
    }
    ctx.SetTimingEnabled(false);
    Check(got && !timings.empty() && timings[0].label == "clear" && timings[0].milliseconds >= 0.0,
          label, "GPU timing sections");
}

bool RunBackend(rhi::Backend backend, const char* name) {
    std::string error;
    auto device = rhi::CreateDevice(backend, {}, &error);
    if (device == nullptr) {
        std::printf("[%s] SKIP: %s\n", name, error.c_str());
        return false;
    }
    std::printf("[%s] %s\n", name, device->Description());

    // MME-style SM3 effect: must work on both backends.
    auto legacy = FxEffect::LoadFromMemory(*device, kLegacyEffect, "legacy_test.fx", {}, &error);
    Check(legacy != nullptr, name, "legacy effect load: " + error);
    if (legacy != nullptr) {
        Check(!legacy->UsesShaderModel6(), name, "legacy effect is not SM6");
        DrawAndCheck(*device, *legacy, (std::string(name) + " SM3").c_str());
    }

    // SM6.0 effect.
    std::string dxcError;
    const bool haveDxc = rhi::DxcAvailable(&dxcError);
    auto modern = FxEffect::LoadFromMemory(*device, kSm6Effect, "sm6_test.fx", {}, &error);
    if (backend == rhi::Backend::D3D11) {
        Check(modern == nullptr, name, "SM6 effect must be refused on DX11");
        if (modern == nullptr)
            std::printf("[%s] SM6 refused as expected: %s\n", name, error.c_str());
    } else if (!haveDxc) {
        std::printf("[%s] SKIP SM6: %s\n", name, dxcError.c_str());
    } else if (device->MaxShaderModel() < 0x60) {
        std::printf("[%s] SKIP SM6: GPU/driver reports no shader model 6.0\n", name);
    } else {
        Check(modern != nullptr, name, "SM6 effect load: " + error);
        if (modern != nullptr) {
            Check(modern->UsesShaderModel6(), name, "SM6 detected");
            DrawAndCheck(*device, *modern, (std::string(name) + " SM6").c_str());
        }
    }
    ComputeTests(*device, (std::string(name) + " compute").c_str());
    ErrorExcerptTest(*device, name);
    TimingTest(*device, name);
    StateTests(*device, name);
    device->WaitIdle();
    Check(device->RemovedReason().empty(), name, "device reports removal: " + device->RemovedReason());
    return true;
}

} // namespace

int main() {
    const bool ran11 = RunBackend(rhi::Backend::D3D11, "D3D11");
    const bool ran12 = RunBackend(rhi::Backend::D3D12, "D3D12");
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    if (!ran11 && !ran12)
        return 77;
    std::printf("PASS\n");
    return 0;
}

// D3D9 emulation on DX11 / DX12: fixed-function and shader draws through
// IDirect3DDevice9, read back with GetRenderTargetData.
//
//   * left half : FVF XYZRHW|DIFFUSE triangle fan drawn with DrawPrimitiveUP
//                 (pre-transformed vertices, fan conversion, FFP pixel stages);
//   * right half: vs_3_0/ps_3_0 compiled by FXC, translated by the emulation
//                 (constants, vertex declaration, vertex buffer, texture +
//                 sampler from a MANAGED A8R8G8B8 texture written with LockRect).
// Exit 77 when neither backend is available.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/effect/fx_d3dx_effect.hpp"
#include "mikudancestudio/rhi/rhi.hpp"

using namespace mikudancestudio;

namespace {

int g_failures = 0;

void Check(bool condition, const char* backend, const std::string& what) {
    if (!condition) {
        std::printf("[%s] FAIL: %s\n", backend, what.c_str());
        ++g_failures;
    }
}

bool Near(int value, int expected) {
    return std::abs(value - expected) <= 3;
}

const char kShader[] = R"(
float4x4 Transform : register(c0);
float4 Tint : register(c4);
sampler2D Base : register(s0);
struct VSOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VSOut VS(float3 pos : POSITION, float2 uv : TEXCOORD0) {
    VSOut o; o.pos = mul(float4(pos, 1), Transform); o.uv = uv; return o;
}
float4 PS(float2 uv : TEXCOORD0) : COLOR0 { return tex2D(Base, uv) * Tint; }
)";

struct RhwVertex {
    float x, y, z, rhw;
    DWORD color;
};
struct Vertex {
    float x, y, z, u, v;
};

HWND CreateTestWindow() {
    WNDCLASSA wc{};
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "MdsD3D9RhiTest";
    RegisterClassA(&wc);
    return CreateWindowExA(0, wc.lpszClassName, "d3d9rhi", WS_POPUP, 0, 0, 64, 64, nullptr,
                           nullptr, wc.hInstance, nullptr);
}

std::vector<std::uint8_t> Compile(const char* entry, const char* target) {
    rhi::ShaderCompileRequest request;
    request.source = kShader;
    request.length = sizeof(kShader) - 1;
    request.entryPoint = entry;
    request.target = target;
    rhi::ShaderCompileResult result;
    if (!rhi::CompileShaderEx(request, &result))
        std::printf("compile %s failed: %s\n", entry, result.messages.c_str());
    return result.bytecode;
}

// MME-facing resource features: cube render targets, StretchRect from a cube
// face, autogen-mip targets, volume textures, sampleable depth, formats.
void RunResourceFeatures(IDirect3D9* d3d, IDirect3DDevice9* device, const char* name) {
    D3DCAPS9 caps{};
    device->GetDeviceCaps(&caps);
    Check((caps.TextureCaps & D3DPTEXTURECAPS_CUBEMAP) && (caps.TextureCaps & D3DPTEXTURECAPS_VOLUMEMAP),
          name, "cube / volume caps");

    IDirect3DSurface9* back = nullptr;
    device->GetRenderTarget(0, &back);
    IDirect3DCubeTexture9* cube = nullptr;
    Check(SUCCEEDED(device->CreateCubeTexture(8, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                              D3DPOOL_DEFAULT, &cube, nullptr)),
          name, "CreateCubeTexture render target");
    IDirect3DSurface9* copy = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->CreateRenderTarget(8, 8, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &copy, nullptr);
    device->CreateOffscreenPlainSurface(8, 8, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);
    if (cube != nullptr && copy != nullptr && readback != nullptr) {
        for (UINT f = 0; f < 6; ++f) {
            IDirect3DSurface9* face = nullptr;
            if (FAILED(cube->GetCubeMapSurface(static_cast<D3DCUBEMAP_FACES>(f), 0, &face)))
                continue;
            device->SetRenderTarget(0, face);
            device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, f * 40, 255 - f * 40, 7), 1, 0);
            face->Release();
        }
        device->SetRenderTarget(0, back);
        IDirect3DSurface9* face2 = nullptr;
        cube->GetCubeMapSurface(D3DCUBEMAP_FACE_POSITIVE_Y, 0, &face2);
        Check(face2 != nullptr && SUCCEEDED(device->StretchRect(face2, nullptr, copy, nullptr, D3DTEXF_NONE)) &&
                  SUCCEEDED(device->GetRenderTargetData(copy, readback)),
              name, "StretchRect from a cube face");
        if (face2 != nullptr)
            face2->Release();
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            const DWORD p = *static_cast<const DWORD*>(locked.pBits);
            char what[96];
            std::snprintf(what, sizeof(what), "cube face 2 0x%08lX expected 80,175,7",
                          static_cast<unsigned long>(p));
            Check(Near((p >> 16) & 0xFF, 80) && Near((p >> 8) & 0xFF, 175) && Near(p & 0xFF, 7), name, what);
            readback->UnlockRect();
        }
    }
    // A picture drawn by the CPU, scaled (MMD's background video).
    IDirect3DSurface9* picture = nullptr;
    device->CreateOffscreenPlainSurface(4, 2, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &picture, nullptr);
    if (picture != nullptr && copy != nullptr && readback != nullptr) {
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(picture->LockRect(&locked, nullptr, 0))) {
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 4; ++x)
                    reinterpret_cast<DWORD*>(static_cast<char*>(locked.pBits) +
                                             y * locked.Pitch)[x] =
                        x < 2 ? 0xFFFF0000u : 0xFF0000FFu;
            picture->UnlockRect();
        }
        Check(SUCCEEDED(device->StretchRect(picture, nullptr, copy, nullptr, D3DTEXF_LINEAR)) &&
                  SUCCEEDED(device->GetRenderTargetData(copy, readback)),
              name, "StretchRect from a CPU surface");
        if (SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            const auto at = [&](int x, int y) {
                return reinterpret_cast<const DWORD*>(static_cast<const char*>(locked.pBits) +
                                                      y * locked.Pitch)[x] &
                       0xFFFFFFu;
            };
            Check(at(0, 0) == 0xFF0000u && at(2, 7) == 0xFF0000u && at(5, 0) == 0xFFu &&
                      at(7, 7) == 0xFFu,
                  name, "a CPU surface is scaled to the whole target");
            readback->UnlockRect();
        }
        picture->Release();
    }
    if (readback)
        readback->Release();
    if (copy)
        copy->Release();
    if (cube)
        cube->Release();

    IDirect3DTexture9* autogen = nullptr;
    Check(SUCCEEDED(device->CreateTexture(16, 16, 0, D3DUSAGE_RENDERTARGET | D3DUSAGE_AUTOGENMIPMAP,
                                          D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &autogen, nullptr)) &&
              autogen->GetLevelCount() == 1,
          name, "autogen-mip render target (one visible level)");
    if (autogen != nullptr) {
        IDirect3DSurface9* level = nullptr;
        autogen->GetSurfaceLevel(0, &level);
        device->SetRenderTarget(0, level);
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(10, 20, 30), 1, 0);
        device->SetRenderTarget(0, back);
        autogen->GenerateMipSubLevels();
        if (level)
            level->Release();
        autogen->Release();
    }

    IDirect3DVolumeTexture9* volume = nullptr;
    Check(SUCCEEDED(device->CreateVolumeTexture(4, 4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                &volume, nullptr)),
          name, "CreateVolumeTexture");
    if (volume != nullptr) {
        D3DLOCKED_BOX box{};
        Check(SUCCEEDED(volume->LockBox(0, &box, nullptr, 0)) && box.SlicePitch >= 4 * box.RowPitch &&
                  SUCCEEDED(volume->UnlockBox(0)),
              name, "volume LockBox / UnlockBox");
        volume->Release();
    }

    const D3DFORMAT intz = static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'));
    Check(SUCCEEDED(d3d->CheckDeviceFormat(0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8, D3DUSAGE_DEPTHSTENCIL,
                                           D3DRTYPE_TEXTURE, intz)),
          name, "INTZ supported");
    IDirect3DTexture9* depth = nullptr;
    Check(SUCCEEDED(device->CreateTexture(64, 64, 1, D3DUSAGE_DEPTHSTENCIL, intz, D3DPOOL_DEFAULT,
                                          &depth, nullptr)),
          name, "INTZ depth texture");
    if (depth)
        depth->Release();

    const D3DFORMAT formats[] = {D3DFMT_A16B16G16R16, D3DFMT_G16R16, D3DFMT_R16F,
                                 D3DFMT_A2R10G10B10, D3DFMT_A2B10G10R10};
    for (D3DFORMAT f : formats) {
        IDirect3DTexture9* t = nullptr;
        char what[64];
        std::snprintf(what, sizeof(what), "render target format %d", static_cast<int>(f));
        Check(SUCCEEDED(device->CreateTexture(8, 8, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &t,
                                              nullptr)),
              name, what);
        if (t)
            t->Release();
    }
    if (back)
        back->Release();
}

// TANGENT0 derived from the bound triangle list (the vertex buffer has none):
// the translated vs_3_0 path and the native vs_5_0 path.  The colour encodes
// (tangent.x, tangent.w, tangent.y); a second pass with mirrored UVs checks the
// handedness and that a rewritten vertex buffer is recomputed.
const char kTangentShader[] = R"(
struct VSOut { float4 pos : POSITION; float4 color : COLOR0; };
VSOut VS(float3 pos : POSITION, float4 tangent : TANGENT0) {
    VSOut o;
    o.pos = float4(pos, 1);
    o.color = float4(tangent.x * 0.5 + 0.5, tangent.w * 0.5 + 0.5, tangent.y * 0.5 + 0.5, 1);
    return o;
}
float4 PS(float4 color : COLOR0) : COLOR0 { return color; }
)";

const char kTangentEffect[] = R"(
struct VSOut { float4 pos : SV_Position; float4 color : COLOR0; };
VSOut VS(float3 pos : POSITION, float4 tangent : TANGENT0) {
    VSOut o;
    o.pos = float4(pos, 1);
    o.color = float4(tangent.x * 0.5 + 0.5, tangent.w * 0.5 + 0.5, tangent.y * 0.5 + 0.5, 1);
    return o;
}
float4 PS(VSOut i) : SV_Target { return i.color; }
technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
)";

// Two quads with a shared centre line whose UVs are mirrored there (the usual
// half-textured model).  The centre vertices need one frame per side, and the
// copies keep the index of the vertex they came from.
const char kMirrorEffect[] = R"(
struct VSOut { float4 pos : SV_Position; float4 color : COLOR0; };
VSOut VS(float3 pos : POSITION, float4 tangent : TANGENT0, int id : _INDEX) {
    VSOut o;
    o.pos = float4(pos, 1);
    // blue: the index is still that of a model vertex (0..5)
    o.color = float4(tangent.x * 0.5 + 0.5, tangent.w * 0.5 + 0.5, id >= 0 && id < 6 ? 1 : 0, 1);
    return o;
}
float4 PS(VSOut i) : SV_Target { return i.color; }
[maxvertexcount(3)]
void GS(triangleadj VSOut i[6], inout TriangleStream<VSOut> stream) {
    stream.Append(i[0]); stream.Append(i[2]); stream.Append(i[4]);
}
technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
technique Adjacency { pass P { VertexShader = compile vs_5_0 VS(); GeometryShader = compile gs_5_0 GS();
                               PixelShader = compile ps_5_0 PS(); } }
)";

void RunMirroredTangents(IDirect3DDevice9* device, const char* name) {
    struct MmdVertex {
        float x, y, z, nx, ny, nz, u, v;
    };
    const MmdVertex vertices[6] = {{-1, 1, 0.5f, 0, 0, -1, 0, 0},  {0, 1, 0.5f, 0, 0, -1, 1, 0},
                                   {1, 1, 0.5f, 0, 0, -1, 0, 0},   {-1, -1, 0.5f, 0, 0, -1, 0, 1},
                                   {0, -1, 0.5f, 0, 0, -1, 1, 1},  {1, -1, 0.5f, 0, 0, -1, 0, 1}};
    const std::uint16_t indices[12] = {0, 1, 3, 3, 1, 4, 1, 2, 4, 4, 2, 5};
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kMirrorEffect, 1, sizeof(kMirrorEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    Check(SUCCEEDED(created) && fx != nullptr, name, "mirrored tangent effect: " + errors);
    DeleteFileW(path);
    IDirect3DVertexBuffer9* vb = nullptr;
    IDirect3DIndexBuffer9* ib = nullptr;
    device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb, nullptr);
    device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, nullptr);
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);
    if (fx != nullptr && vb != nullptr && ib != nullptr && back != nullptr && readback != nullptr) {
        void* data = nullptr;
        // As a UV morph does: `mirrored` turns the right half's UVs over.
        const auto write = [&](bool mirrored) {
            MmdVertex moved[6];
            std::memcpy(moved, vertices, sizeof(moved));
            if (!mirrored)
                moved[2].u = moved[5].u = 2;
            vb->Lock(0, 0, &data, 0);
            std::memcpy(data, moved, sizeof(moved));
            vb->Unlock();
        };
        write(false);
        ib->Lock(0, 0, &data, 0);
        std::memcpy(data, indices, sizeof(indices));
        ib->Unlock();
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
        device->SetStreamSource(0, vb, 0, sizeof(MmdVertex));
        device->SetIndices(ib);
        for (int tessellated = 0; tessellated < 2; ++tessellated) {
            if (tessellated != 0) {
                write(false);
                const d3d9rhi::PreTessellationRange range{0, 12, 3};
                Check(d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 6, &range, 1, true), name,
                      "pre-tessellation of the mirrored quads");
            }
            for (int step = 0; step < 4; ++step) {
                const int technique = step % 2;
                const bool mirrored = step >= 2;
                write(mirrored);
                fx->SetTechnique(technique == 0 ? "T" : "Adjacency");
                device->BeginScene();
                device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
                UINT passes = 0;
                fx->Begin(&passes, 0);
                fx->BeginPass(0);
                // as MMD draws: one call per material
                device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 6, 0, 2);
                device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 6, 6, 2);
                fx->EndPass();
                fx->End();
                device->EndScene();
                D3DLOCKED_RECT locked{};
                if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
                    SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                    for (const int x : {4, 16, 30, 33, 48, 60}) {
                        const DWORD p = reinterpret_cast<const DWORD*>(
                            static_cast<const BYTE*>(locked.pBits) + 20 * locked.Pitch)[x];
                        // T = +X, w = +1 | T = -X, w = -1
                        const int want = x < 32 || !mirrored ? 255 : 0;
                        char what[128];
                        std::snprintf(what, sizeof(what), "%s frame at x=%d%s%s 0x%08lX",
                                      mirrored ? "mirrored" : "continuous", x,
                                      tessellated ? " tessellated" : "", technique ? " adjacency" : "",
                                      static_cast<unsigned long>(p));
                        Check(Near((p >> 16) & 0xFF, want) && Near((p >> 8) & 0xFF, want) && Near(p & 0xFF, 255),
                              name, what);
                    }
                    readback->UnlockRect();
                }
            }
        }
        d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 6, nullptr, 0, true);
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
    }
    if (readback)
        readback->Release();
    if (back)
        back->Release();
    if (ib)
        ib->Release();
    if (vb)
        vb->Release();
    if (fx)
        fx->Release();
}

// A skinned mesh (SetVertexFrames): TANGENT0 and TANGENT1 are computed once in
// the rest pose and then turned with the vertices.
class TurnedFrames final : public d3d9rhi::VertexFrames {
public:
    explicit TurnedFrames(std::vector<float> rest) : rest_(std::move(rest)) {}
    bool Rest(float* out) const override {
        ++reads;
        std::copy(rest_.begin(), rest_.end(), out);
        return alive;
    }
    bool BoneAxes(float* out) const override {
        for (std::size_t i = 0; i < rest_.size() / 6; ++i) {
            out[i * 3] = 3; // 45 degrees out of the surface
            out[i * 3 + 1] = 0;
            out[i * 3 + 2] = -3;
        }
        return true;
    }
    // +X becomes +Y, scaled as blended matrices do.
    bool Rotate(const float* in, const std::uint32_t*, std::size_t count, float* out) const override {
        for (std::size_t i = 0; i < count; ++i, in += 4, out += 4) {
            out[0] = -in[1] * 0.5f;
            out[1] = in[0] * 0.5f;
            out[2] = in[2] * 0.5f;
            out[3] = in[3];
        }
        return alive;
    }
    mutable int reads = 0;
    bool alive = true;

private:
    std::vector<float> rest_;
};

const char kSkinnedEffect[] = R"(
struct VSOut { float4 pos : SV_Position; float4 color : COLOR0; };
VSOut Tangent(float3 pos : POSITION, float4 t : TANGENT0) {
    VSOut o = { float4(pos, 1), float4(t.xy * 0.5 + 0.5, t.w * 0.5 + 0.5, 1) };
    return o;
}
VSOut Bone(float3 pos : POSITION, float4 t : TANGENT1) {
    VSOut o = { float4(pos, 1), float4(t.xy * 0.5 + 0.5, t.w, 1) };
    return o;
}
float4 PS(VSOut i) : SV_Target { return i.color; }
technique T { pass P { VertexShader = compile vs_5_0 Tangent(); PixelShader = compile ps_5_0 PS(); } }
technique B { pass P { VertexShader = compile vs_5_0 Bone(); PixelShader = compile ps_5_0 PS(); } }
)";

void RunSkinnedTangents(IDirect3DDevice9* device, const char* name) {
    struct MmdVertex {
        float x, y, z, nx, ny, nz, u, v;
    };
    // The mirrored quads of RunMirroredTangents; the right half's UVs can move.
    MmdVertex vertices[6] = {{-1, 1, 0.5f, 0, 0, -1, 0, 0},  {0, 1, 0.5f, 0, 0, -1, 1, 0},
                             {1, 1, 0.5f, 0, 0, -1, 0, 0},   {-1, -1, 0.5f, 0, 0, -1, 0, 1},
                             {0, -1, 0.5f, 0, 0, -1, 1, 1},  {1, -1, 0.5f, 0, 0, -1, 0, 1}};
    const std::uint16_t indices[12] = {0, 1, 3, 3, 1, 4, 1, 2, 4, 4, 2, 5};
    std::vector<float> rest;
    for (const MmdVertex& v : vertices)
        rest.insert(rest.end(), {v.x, v.y, v.z, v.nx, v.ny, v.nz});
    const auto frames = std::make_shared<TurnedFrames>(rest);
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kSkinnedEffect, 1, sizeof(kSkinnedEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    Check(SUCCEEDED(created) && fx != nullptr, name, "skinned tangent effect: " + errors);
    DeleteFileW(path);
    IDirect3DVertexBuffer9* vb = nullptr;
    IDirect3DIndexBuffer9* ib = nullptr;
    device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb, nullptr);
    device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, nullptr);
    IDirect3DSurface9 *back = nullptr, *readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);
    if (fx != nullptr && vb != nullptr && ib != nullptr && back != nullptr && readback != nullptr) {
        void* data = nullptr;
        ib->Lock(0, 0, &data, 0);
        std::memcpy(data, indices, sizeof(indices));
        ib->Unlock();
        const auto write = [&] {
            vb->Lock(0, 0, &data, 0);
            std::memcpy(data, vertices, sizeof(vertices));
            vb->Unlock();
        };
        write();
        Check(d3d9rhi::SetVertexFrames(device, vb, 6, frames), name, "SetVertexFrames");
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
        device->SetStreamSource(0, vb, 0, sizeof(MmdVertex));
        device->SetIndices(ib);
        const auto expect = [&](const char* technique, int x, int r, int g, int b, const char* what) {
            fx->SetTechnique(technique);
            device->BeginScene();
            device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
            UINT passes = 0;
            fx->Begin(&passes, 0);
            fx->BeginPass(0);
            device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 6, 0, 4);
            fx->EndPass();
            fx->End();
            device->EndScene();
            D3DLOCKED_RECT locked{};
            if (FAILED(device->GetRenderTargetData(back, readback)) ||
                FAILED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
                return;
            const DWORD p = reinterpret_cast<const DWORD*>(static_cast<const BYTE*>(locked.pBits) +
                                                           20 * locked.Pitch)[x];
            readback->UnlockRect();
            char text[160];
            std::snprintf(text, sizeof(text), "%s at x=%d: 0x%08lX", what, x, static_cast<unsigned long>(p));
            Check(Near((p >> 16) & 0xFF, r) && Near((p >> 8) & 0xFF, g) && Near(p & 0xFF, b), name, text);
        };
        for (int tessellated = 0; tessellated < 2; ++tessellated) {
            if (tessellated != 0) {
                const d3d9rhi::PreTessellationRange range{0, 12, 3};
                Check(d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 6, &range, 1, true), name,
                      "pre-tessellation of the skinned quads");
            }
            const char* what = tessellated ? "skinned, tessellated" : "skinned";
            expect("T", 16, 128, 255, 255, what); // +U was +X and turned to +Y
            expect("T", 48, 128, 0, 0, what);     // mirrored half: -Y, w = -1
            expect("B", 16, 128, 255, 180, what); // w: sin 45 degrees
            expect("B", 48, 128, 255, 180, what);
            const int reads = frames->reads;
            write(); // a new frame: nothing is computed again
            expect("T", 16, 128, 255, 255, what);
            expect("B", 16, 128, 255, 180, what);
            Check(frames->reads == reads, name, "the rest pose is read once");
            vertices[2].u = vertices[5].u = 2; // a UV morph unfolds the right half
            write();
            expect("T", 48, 128, 255, 255, "skinned, UVs turned over");
            vertices[2].u = vertices[5].u = 0;
            write();
            expect("T", 48, 128, 0, 0, "skinned, UVs turned back");
        }
        frames->alive = false; // the model is gone: back to the vertices themselves
        write();
        expect("T", 16, 255, 128, 255, "without the model");
        d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 6, nullptr, 0, true);
        d3d9rhi::SetVertexFrames(device, vb, 0, nullptr);
        write();
        expect("T", 48, 0, 128, 0, "without skinning");
        expect("B", 16, 128, 255, 255, "vertical axis of a mesh without bones");
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
    }
    for (IUnknown* object : {static_cast<IUnknown*>(readback), static_cast<IUnknown*>(back),
                             static_cast<IUnknown*>(ib), static_cast<IUnknown*>(vb), static_cast<IUnknown*>(fx)})
        if (object != nullptr)
            object->Release();
}

void RunTangents(IDirect3DDevice9* device, const char* name, UINT factor) {
    struct MmdVertex {
        float x, y, z, nx, ny, nz, u, v;
    };
    MmdVertex quad[4] = {{-1, 1, 0.5f, 0, 0, -1, 0, 0}, {1, 1, 0.5f, 0, 0, -1, 1, 0},
                         {-1, -1, 0.5f, 0, 0, -1, 0, 1}, {1, -1, 0.5f, 0, 0, -1, 1, 1}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    IDirect3DVertexBuffer9* vb = nullptr;
    IDirect3DIndexBuffer9* ib = nullptr;
    device->CreateVertexBuffer(sizeof(quad), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb, nullptr);
    device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED,
                              &ib, nullptr);
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);

    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    for (int stage = 0; stage < 2; ++stage) {
        rhi::ShaderCompileRequest request;
        request.source = kTangentShader;
        request.length = sizeof(kTangentShader) - 1;
        request.entryPoint = stage == 0 ? "VS" : "PS";
        request.target = stage == 0 ? "vs_3_0" : "ps_3_0";
        rhi::ShaderCompileResult result;
        if (!rhi::CompileShaderEx(request, &result))
            continue;
        const DWORD* code = reinterpret_cast<const DWORD*>(result.bytecode.data());
        if (stage == 0)
            device->CreateVertexShader(code, &vs);
        else
            device->CreatePixelShader(code, &ps);
    }
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kTangentEffect, 1, sizeof(kTangentEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    Check(SUCCEEDED(created) && fx != nullptr, name, "tangent effect: " + errors);
    Check(vb && ib && back && readback && vs && ps, name, "tangent test resources");

    if (vb && ib && back && readback && vs && ps) {
        void* data = nullptr;
        ib->Lock(0, 0, &data, 0);
        std::memcpy(data, indices, sizeof(indices));
        ib->Unlock();
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
        device->SetStreamSource(0, vb, 0, sizeof(MmdVertex));
        device->SetIndices(ib);
        for (int mirrored = 0; mirrored < 2; ++mirrored) {
            if (mirrored != 0) {
                for (auto& v : quad)
                    v.u = 1 - v.u;
            }
            vb->Lock(0, 0, &data, 0);
            std::memcpy(data, quad, sizeof(quad));
            vb->Unlock();
            if (factor > 1 && mirrored == 0) {
                const d3d9rhi::PreTessellationRange range{0, 6, factor};
                Check(d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 4, &range, 1, true), name,
                      "pre-tessellation of the quad");
            }
            for (int native = 0; native < 2; ++native) {
                if (native != 0 && fx == nullptr)
                    continue;
                device->BeginScene();
                device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
                if (native != 0) {
                    UINT passes = 0;
                    fx->Begin(&passes, 0);
                    fx->BeginPass(0);
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
                    fx->EndPass();
                    fx->End();
                } else {
                    device->SetVertexShader(vs);
                    device->SetPixelShader(ps);
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
                    device->SetVertexShader(nullptr);
                    device->SetPixelShader(nullptr);
                }
                device->EndScene();
                D3DLOCKED_RECT locked{};
                if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
                    SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                    const DWORD p = reinterpret_cast<const DWORD*>(
                        static_cast<const BYTE*>(locked.pBits) + 32 * locked.Pitch)[32];
                    // T = +X, w = +1 -> (255,255,128); mirrored: (0,0,128)
                    const int want = mirrored != 0 ? 0 : 255;
                    char what[128];
                    std::snprintf(what, sizeof(what), "%s tangent%s 0x%08lX",
                                  native != 0 ? "vs_5_0" : "vs_3_0", mirrored != 0 ? " mirrored" : "",
                                  static_cast<unsigned long>(p));
                    Check(Near((p >> 16) & 0xFF, want) && Near((p >> 8) & 0xFF, want) &&
                              Near(p & 0xFF, 128),
                          name, what);
                    readback->UnlockRect();
                }
            }
        }
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
    }
    if (fx)
        fx->Release();
    DeleteFileW(path);
    if (vs)
        vs->Release();
    if (ps)
        ps->Release();
    if (readback)
        readback->Release();
    if (back)
        back->Release();
    if (ib)
        ib->Release();
    if (vb)
        vb->Release();
}

// The other derived inputs: vertex index (MME's _INDEX), edge scale, smoothed
// normal and the previous frame's position.  Colour = (index / 3,
// edge scale * -smoothNormal.z, 0.5 + 2 * (z - previous z)).
const char kDerivedShader[] = R"(
struct VSOut { float4 pos : POSITION; float4 color : COLOR0; };
VSOut VS(float3 pos : POSITION, float index : PSIZE15, float edge : PSIZE14,
         float3 smooth : NORMAL1, float3 previous : POSITION1) {
    VSOut o;
    o.pos = float4(pos, 1);
    o.color = float4(index / 3, edge * -smooth.z, 0.5 + 2 * (pos.z - previous.z), 1);
    return o;
}
float4 PS(float4 color : COLOR0) : COLOR0 { return color; }
)";

const char kDerivedEffect[] = R"(
struct VSOut { float4 pos : SV_Position; float4 color : COLOR0; };
VSOut VS(float3 pos : POSITION, int index : PSIZE15, float edge : PSIZE14,
         float3 smooth : NORMAL1, float3 previous : POSITION1) {
    VSOut o;
    o.pos = float4(pos, 1);
    o.color = float4(index / 3.0, edge * -smooth.z, 0.5 + 2 * (pos.z - previous.z), 1);
    return o;
}
float4 PS(VSOut i) : SV_Target { return i.color; }
technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
)";

void RunDerivedInputs(IDirect3DDevice9* device, const char* name, UINT factor) {
    struct MmdVertex {
        float x, y, z, nx, ny, nz, u, v;
    };
    MmdVertex quad[4] = {{-1, 1, 0.5f, 0, 0, -1, 0, 0}, {1, 1, 0.5f, 0, 0, -1, 1, 0},
                         {-1, -1, 0.5f, 0, 0, -1, 0, 1}, {1, -1, 0.5f, 0, 0, -1, 1, 1}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    const float edges[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    IDirect3DVertexBuffer9* vb = nullptr;
    IDirect3DIndexBuffer9* ib = nullptr;
    device->CreateVertexBuffer(sizeof(quad), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb, nullptr);
    device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED,
                              &ib, nullptr);
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);

    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    for (int stage = 0; stage < 2; ++stage) {
        rhi::ShaderCompileRequest request;
        request.source = kDerivedShader;
        request.length = sizeof(kDerivedShader) - 1;
        request.entryPoint = stage == 0 ? "VS" : "PS";
        request.target = stage == 0 ? "vs_3_0" : "ps_3_0";
        rhi::ShaderCompileResult result;
        if (!rhi::CompileShaderEx(request, &result)) {
            std::printf("compile failed: %s\n", result.messages.c_str());
            continue;
        }
        const DWORD* code = reinterpret_cast<const DWORD*>(result.bytecode.data());
        if (stage == 0)
            device->CreateVertexShader(code, &vs);
        else
            device->CreatePixelShader(code, &ps);
    }
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kDerivedEffect, 1, sizeof(kDerivedEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    Check(SUCCEEDED(created) && fx != nullptr, name, "derived-input effect: " + errors);
    Check(vb && ib && back && readback && vs && ps, name, "derived-input test resources");

    if (vb && ib && back && readback && vs && ps) {
        void* data = nullptr;
        ib->Lock(0, 0, &data, 0);
        std::memcpy(data, indices, sizeof(indices));
        ib->Unlock();
        vb->SetPrivateData(d3d9rhi::kVertexEdgeScaleData, edges, sizeof(edges), 0);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
        device->SetStreamSource(0, vb, 0, sizeof(MmdVertex));
        device->SetIndices(ib);
        // Frame 0 still, frame 1 moved 0.25 in z, frame 2 still again.
        for (int frame = 0; frame < 3; ++frame) {
            if (frame == 1) {
                for (auto& v : quad)
                    v.z = 0.75f;
            }
            vb->Lock(0, 0, &data, 0);
            std::memcpy(data, quad, sizeof(quad));
            vb->Unlock();
            if (factor > 1 && frame == 0) {
                const d3d9rhi::PreTessellationRange range{0, 6, factor};
                Check(d3d9rhi::SetPreTessellation(device, ib, vb, nullptr, 4, &range, 1, true), name,
                      "pre-tessellation of the quad");
            }
            for (int native = 0; native < 2; ++native) {
                if (native != 0 && fx == nullptr)
                    continue;
                device->BeginScene();
                device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
                if (native != 0) {
                    UINT passes = 0;
                    fx->Begin(&passes, 0);
                    fx->BeginPass(0);
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
                    fx->EndPass();
                    fx->End();
                } else {
                    device->SetVertexShader(vs);
                    device->SetPixelShader(ps);
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
                    device->SetVertexShader(nullptr);
                    device->SetPixelShader(nullptr);
                }
                device->EndScene();
                D3DLOCKED_RECT locked{};
                if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
                    SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                    const DWORD p = reinterpret_cast<const DWORD*>(
                        static_cast<const BYTE*>(locked.pBits) + 32 * locked.Pitch)[32];
                    char what[128];
                    std::snprintf(what, sizeof(what), "%s derived inputs, frame %d: 0x%08lX",
                                  native != 0 ? "vs_5_0" : "vs_3_0", frame,
                                  static_cast<unsigned long>(p));
                    Check((factor > 1 || Near((p >> 16) & 0xFF, 128)) && Near((p >> 8) & 0xFF, 128) &&
                              Near(p & 0xFF, frame == 1 ? 255 : 128),
                          name, what);
                    readback->UnlockRect();
                }
            }
            device->Present(nullptr, nullptr, nullptr, nullptr);
        }
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
    }
    if (fx)
        fx->Release();
    DeleteFileW(path);
    if (vs)
        vs->Release();
    if (ps)
        ps->Release();
    if (readback)
        readback->Release();
    if (back)
        back->Release();
    if (ib)
        ib->Release();
    if (vb)
        vb->Release();
}

// Every stage must see the same things: an effect variable, an effect texture
// and what the host (MMD) bound to a register-only slot, like its self-shadow
// buffer at s0.  R / G / B hold one bit (16, 32, 64, 128) per stage that read
// its variable / effect texture / host texture: VS, HS, DS, GS.
const char kStageEffect[] = R"(
float4 Value;
Texture2D<float4> EffectTex : EFFECTTEXTURE : register(t1);
Texture2D<float4> HostTex : register(t0);
SamplerState HostSamp : register(s0);
float3 Bits(float bit) {
    float3 ok;
    ok.x = abs(Value.x - 0.5) < 0.01 ? 1 : 0;
    ok.y = EffectTex.SampleLevel(HostSamp, float2(0.5, 0.5), 0).g > 0.9 ? 1 : 0;
    ok.z = HostTex.SampleLevel(HostSamp, float2(0.5, 0.5), 0).b > 0.9 ? 1 : 0;
    return ok * bit / 255.0;
}
struct V { float4 pos : CPOS; float3 bits : TEXCOORD0; };
struct O { float4 pos : SV_Position; float3 bits : TEXCOORD0; };
struct C { float edge[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
V VS(float3 pos : POSITION) { V o; o.pos = float4(pos, 1); o.bits = Bits(16); return o; }
C Factors(InputPatch<V, 3> p) { C c; c.edge[0] = c.edge[1] = c.edge[2] = 2; c.inside = 2; return c; }
[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(3)] [patchconstantfunc("Factors")]
V HS(InputPatch<V, 3> p, uint i : SV_OutputControlPointID) {
    V o = p[i]; o.bits += Bits(32); return o;
}
[domain("tri")] V DS(C c, float3 b : SV_DomainLocation, const OutputPatch<V, 3> p) {
    V o;
    o.pos = p[0].pos * b.x + p[1].pos * b.y + p[2].pos * b.z;
    o.bits = p[0].bits * b.x + p[1].bits * b.y + p[2].bits * b.z + Bits(64);
    return o;
}
[maxvertexcount(3)] void GS(triangle V i[3], inout TriangleStream<O> s) {
    float3 add = Bits(128);
    for (int k = 0; k < 3; ++k) { O o; o.pos = i[k].pos; o.bits = i[k].bits + add; s.Append(o); }
}
float4 PS(O i) : SV_Target { return float4(i.bits, 1); }
technique T { pass P {
    VertexShader = compile vs_5_0 VS(); HullShader = compile hs_5_0 HS();
    DomainShader = compile ds_5_0 DS(); GeometryShader = compile gs_5_0 GS();
    PixelShader = compile ps_5_0 PS();
} }
)";

void RunStageParameters(IDirect3DDevice9* device, const char* name) {
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kStageEffect, 1, sizeof(kStageEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    DeleteFileW(path);
    Check(SUCCEEDED(created) && fx != nullptr, name, "stage-parameter effect: " + errors);

    IDirect3DTexture9* textures[2] = {};
    const D3DCOLOR colors[2] = {D3DCOLOR_XRGB(0, 255, 0), D3DCOLOR_XRGB(0, 0, 255)};
    for (int i = 0; i < 2; ++i) {
        device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &textures[i], nullptr);
        D3DLOCKED_RECT locked{};
        if (textures[i] && SUCCEEDED(textures[i]->LockRect(0, &locked, nullptr, 0))) {
            std::memcpy(locked.pBits, &colors[i], 4);
            textures[i]->UnlockRect(0);
        }
    }
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);

    if (fx && textures[0] && textures[1] && back && readback) {
        const float quad[4][3] = {{-1, 1, 0.5f}, {1, 1, 0.5f}, {-1, -1, 0.5f}, {1, -1, 0.5f}};
        const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
        const float value[4] = {0.5f, 0, 0, 0};
        fx->SetVector("Value", reinterpret_cast<const D3DXVECTOR4*>(value));
        fx->SetTexture("EffectTex", textures[0]);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ);
        device->SetTexture(0, textures[1]);
        device->SetTexture(D3DVERTEXTEXTURESAMPLER0, textures[1]);
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        UINT passes = 0;
        fx->Begin(&passes, 0);
        fx->BeginPass(0);
        device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 4, 2, indices, D3DFMT_INDEX16, quad,
                                       sizeof(quad[0]));
        fx->EndPass();
        fx->End();
        device->EndScene();
        device->SetTexture(0, nullptr);
        device->SetTexture(D3DVERTEXTEXTURESAMPLER0, nullptr);
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
            SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            const auto* row = static_cast<const std::uint8_t*>(locked.pBits) + 20 * locked.Pitch;
            const std::uint8_t* px = row + 20 * 4; // B, G, R, X
            Check(Near(px[2], 240) && Near(px[1], 240) && Near(px[0], 240), name,
                  "stages (16 VS, 32 HS, 64 DS, 128 GS) reading variable / effect texture / host "
                  "texture: " + std::to_string(px[2]) + " / " + std::to_string(px[1]) + " / " +
                      std::to_string(px[0]));
            readback->UnlockRect();
        } else {
            Check(false, name, "stage-parameter readback");
        }
    }
    if (readback) readback->Release();
    if (back) back->Release();
    for (auto* t : textures)
        if (t) t->Release();
    if (fx) fx->Release();
}

// Compute shaders have no slots of their own for the host to fill, so their
// register-only declarations read the pixel stage's: texture and sampler. The
// border colour proves the sampler is the host's (the default one wraps).
const char kComputeHostEffect[] = R"(
Texture2D<float4> OutMap : RENDERCOLORTARGET;
RWTexture2D<float4> Out : register(u0) < string Texture = "OutMap"; >;
Texture2D<float4> HostTex : register(t0);
SamplerState HostSamp : register(s0);
[numthreads(1, 1, 1)] void CS(uint3 id : SV_DispatchThreadID) {
    const float loaded = HostTex.Load(int3(0, 0, 0)).b;
    const float border = HostTex.SampleLevel(HostSamp, float2(2, 0.5), 0).r;
    Out[id.xy] = float4(loaded, border, 0, 1);
}
float4 VS(float3 pos : POSITION) : SV_Position { return float4(pos, 1); }
float4 PS() : SV_Target { return OutMap.Load(int3(0, 0, 0)); }
technique T {
    pass Write { ComputeShader = compile cs_5_0 CS(); }
    pass Show { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); }
}
)";

void RunComputeHostSlots(IDirect3DDevice9* device, const char* name) {
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kComputeHostEffect, 1, sizeof(kComputeHostEffect) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    const HRESULT created = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    DeleteFileW(path);
    Check(SUCCEEDED(created) && fx != nullptr, name, "compute host-slot effect: " + errors);

    IDirect3DTexture9* host = nullptr;
    IDirect3DTexture9* out = nullptr;
    device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &host, nullptr);
    device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &out,
                          nullptr);
    D3DLOCKED_RECT fill{};
    if (host && SUCCEEDED(host->LockRect(0, &fill, nullptr, 0))) {
        const D3DCOLOR blue = D3DCOLOR_XRGB(0, 0, 255);
        std::memcpy(fill.pBits, &blue, 4);
        host->UnlockRect(0);
    }
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);

    if (fx && host && out && back && readback) {
        const float quad[4][3] = {{-1, 1, 0.5f}, {1, 1, 0.5f}, {-1, -1, 0.5f}, {1, -1, 0.5f}};
        const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
        fx->SetTexture("OutMap", out);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ);
        device->SetTexture(0, host);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
        device->SetSamplerState(0, D3DSAMP_BORDERCOLOR, D3DCOLOR_XRGB(255, 0, 0));
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        UINT passes = 0;
        fx->Begin(&passes, 0);
        for (UINT pass = 0; pass < passes; ++pass) {
            fx->BeginPass(pass);
            if (pass == 1)
                device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 4, 2, indices, D3DFMT_INDEX16,
                                               quad, sizeof(quad[0]));
            fx->EndPass();
        }
        fx->End();
        device->EndScene();
        device->SetTexture(0, nullptr);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
        device->SetSamplerState(0, D3DSAMP_BORDERCOLOR, 0);
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
            SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            const auto* row = static_cast<const std::uint8_t*>(locked.pBits) + 20 * locked.Pitch;
            const std::uint8_t* px = row + 20 * 4; // B, G, R, X
            Check(Near(px[2], 255) && Near(px[1], 255), name,
                  "compute shader reading the host's texture / sampler: " + std::to_string(px[2]) +
                      " / " + std::to_string(px[1]));
            readback->UnlockRect();
        } else {
            Check(false, name, "compute host-slot readback");
        }
    }
    if (readback) readback->Release();
    if (back) back->Release();
    if (out) out->Release();
    if (host) host->Release();
    if (fx) fx->Release();
}

// `shared` parameters live in the host's effect pool: SM4-SM6 effects share
// them with each other and with D3DX (SM2/SM3) effects.
#ifndef D3DX_PARAMETER_SHARED
#define D3DX_PARAMETER_SHARED (1 << 0)
#endif

const char kSharedDeclarations[] = R"(
shared float4 Tint : TINT;
shared float Gain = {0.5};
shared float Weights[3];
shared int Count;
shared float3 Points[2];
shared float3x3 Basis;
shared float4x4 World;
float4 Local;
)";

const char kSharedNative[] = R"(
shared Texture2D<float4> SharedMap : RENDERCOLORTARGET;
float4 VS(float3 pos : POSITION) : SV_Position { return float4(pos, 1); }
float4 PS() : SV_Target { return SharedMap.Load(int3(0, 0, 0)) * Tint; }
technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
)";

const char kSharedLegacy[] = R"(
shared texture2D SharedMap : RENDERCOLORTARGET;
technique T { pass P {} }
)";

const char kSharedCompute[] = R"(
shared Texture2D<float4> ComputedMap : RENDERCOLORTARGET;
RWTexture2D<float4> Out : register(u0) < string Texture = "ComputedMap"; >;
[numthreads(1, 1, 1)] void CS(uint3 id : SV_DispatchThreadID) { Out[id.xy] = float4(0, 1, 0, 1); }
technique T { pass Write { ComputeShader = compile cs_5_0 CS(); } }
)";

const char kSharedReader[] = R"(
shared Texture2D<float4> ComputedMap : RENDERCOLORTARGET;
float4 VS(float3 pos : POSITION) : SV_Position { return float4(pos, 1); }
float4 PS() : SV_Target { return ComputedMap.Load(int3(0, 0, 0)); }
technique T { pass P { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); } }
)";

void RunSharedParameters(IDirect3DDevice9* device, const char* name) {
    using CreatePool = HRESULT(WINAPI*)(ID3DXEffectPool**);
    using Create = HRESULT(WINAPI*)(IDirect3DDevice9*, LPCVOID, UINT, const D3DXMACRO*, ID3DXInclude*,
                                    DWORD, ID3DXEffectPool*, ID3DXEffect**, ID3DXBuffer**);
    HMODULE d3dx = LoadLibraryW(L"d3dx9_43.dll");
    const auto createPool = d3dx ? reinterpret_cast<CreatePool>(reinterpret_cast<void*>(
                                       GetProcAddress(d3dx, "D3DXCreateEffectPool"))) : nullptr;
    const auto createD3dx = d3dx ? reinterpret_cast<Create>(reinterpret_cast<void*>(
                                       GetProcAddress(d3dx, "D3DXCreateEffect"))) : nullptr;
    ID3DXEffectPool* pool = nullptr;
    if (!createPool || !createD3dx || FAILED(createPool(&pool))) {
        std::printf("[%s] shared parameters: skipped (no d3dx9_43)\n", name);
        return;
    }
    wchar_t folder[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    std::vector<std::wstring> temporary; // clones recompile from the file
    auto native = [&](const std::string& source, ID3DXEffectPool* into, const char* label) {
        wchar_t path[MAX_PATH];
        GetTempFileNameW(folder, L"mds", 0, path);
        if (FILE* file = _wfopen(path, L"wb")) {
            std::fwrite(source.data(), 1, source.size(), file);
            std::fclose(file);
        }
        ID3DXEffect* fx = nullptr;
        std::string errors;
        const HRESULT hr = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors, into);
        temporary.push_back(path);
        Check(SUCCEEDED(hr) && fx != nullptr, name, std::string(label) + ": " + errors);
        return fx;
    };
    const std::string main = std::string(kSharedDeclarations) + kSharedNative;
    const std::string legacyText = std::string(kSharedDeclarations) + kSharedLegacy;
    ID3DXEffect* legacy = nullptr;
    createD3dx(device, legacyText.data(), static_cast<UINT>(legacyText.size()), nullptr, nullptr, 0,
               pool, &legacy, nullptr);
    Check(legacy != nullptr, name, "shared: D3DX effect in the pool");

    IDirect3DTexture9* map = nullptr;
    device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &map, nullptr);
    D3DLOCKED_RECT fill{};
    if (map && SUCCEEDED(map->LockRect(0, &fill, nullptr, 0))) {
        const D3DCOLOR color = D3DCOLOR_XRGB(200, 100, 50);
        std::memcpy(fill.pBits, &color, 4);
        map->UnlockRect(0);
    }
    const D3DXVECTOR4 early(1.0f, 0.5f, 1.0f, 1.0f);
    if (legacy)
        legacy->SetVector("Tint", &early); // before the native effects load

    ID3DXEffect* writer = native(main, pool, "shared writer");
    ID3DXEffect* reader = native(main, pool, "shared reader");
    ID3DXEffect* alone = native(main, nullptr, "effect without a pool");
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);

    // Draws every pass of `fx` over the target and returns the pixel (B, G, R).
    auto draw = [&](ID3DXEffect* fx, std::uint8_t out[4]) {
        const float quad[4][3] = {{-1, 1, 0.5f}, {1, 1, 0.5f}, {-1, -1, 0.5f}, {1, -1, 0.5f}};
        const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ);
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        UINT passes = 0;
        fx->Begin(&passes, 0);
        for (UINT pass = 0; pass < passes; ++pass) {
            fx->BeginPass(pass);
            device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 4, 2, indices, D3DFMT_INDEX16, quad,
                                           sizeof(quad[0]));
            fx->EndPass();
        }
        fx->End();
        device->EndScene();
        std::memset(out, 0, 4);
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
            SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            std::memcpy(out, static_cast<const std::uint8_t*>(locked.pBits) + 20 * locked.Pitch + 80, 4);
            readback->UnlockRect();
        }
    };
    auto pixel = [](const std::uint8_t p[4]) {
        return std::to_string(p[2]) + " " + std::to_string(p[1]) + " " + std::to_string(p[0]);
    };

    if (legacy && writer && reader && alone && map && back && readback) {
        D3DXVECTOR4 v(0, 0, 0, 0);
        writer->GetVector("Tint", &v);
        Check(v.x == 1.0f && v.y == 0.5f, name, "shared: a later effect sees the pool's value");
        float gain = 0;
        legacy->GetFloat("Gain", &gain);
        Check(gain == 0.5f, name, "shared: initializer");
        for (const char* parameter : {"Tint", "SharedMap", "Local"}) {
            D3DXPARAMETER_DESC native{}, reference{};
            writer->GetParameterDesc(writer->GetParameterByName(nullptr, parameter), &native);
            legacy->GetParameterDesc(legacy->GetParameterByName(nullptr, parameter), &reference);
            Check((native.Flags & D3DX_PARAMETER_SHARED) == (reference.Flags & D3DX_PARAMETER_SHARED),
                  name, std::string("shared flag as D3DX reports it: ") + parameter);
        }
        D3DXPARAMETER_DESC flagged{};
        alone->GetParameterDesc(alone->GetParameterByName(nullptr, "Tint"), &flagged);
        Check((flagged.Flags & D3DX_PARAMETER_SHARED) != 0, name, "shared flag without a pool");

        writer->SetTexture("SharedMap", map);
        IDirect3DBaseTexture9* got = nullptr;
        reader->GetTexture("SharedMap", &got);
        Check(got == map, name, "shared: texture set by another SM5 effect");
        if (got) got->Release();
        got = nullptr;
        legacy->GetTexture("SharedMap", &got);
        Check(got == map, name, "shared: texture seen by a D3DX effect");
        if (got) got->Release();
        got = nullptr;
        alone->GetTexture("SharedMap", &got);
        Check(got == nullptr, name, "shared: no pool, no sharing");
        if (got) got->Release();

        std::uint8_t px[4];
        draw(reader, px);
        Check(Near(px[2], 200) && Near(px[1], 50) && Near(px[0], 50), name,
              "shared: drawn from the shared texture and value: " + pixel(px));
        const D3DXVECTOR4 later(0.5f, 1.0f, 1.0f, 1.0f);
        legacy->SetVector("Tint", &later);
        draw(reader, px); // no setter on `reader`: applying picks the value up
        Check(Near(px[2], 100) && Near(px[1], 100) && Near(px[0], 50), name,
              "shared: D3DX effect changes what an SM5 effect draws: " + pixel(px));

        const float weights[3] = {1, 2, 3};
        writer->SetFloatArray("Weights", weights, 3);
        float w[3] = {};
        legacy->GetFloatArray("Weights", w, 3);
        Check(w[0] == 1 && w[1] == 2 && w[2] == 3, name, "shared: float array");
        writer->SetInt("Count", 7);
        INT count = 0;
        reader->GetInt("Count", &count);
        Check(count == 7, name, "shared: int");
        const D3DXVECTOR4 points[2] = {{1, 2, 3, 0}, {4, 5, 6, 0}};
        writer->SetVectorArray("Points", points, 2);
        D3DXVECTOR4 p[2] = {};
        legacy->GetVectorArray("Points", p, 2);
        Check(p[0].x == 1 && p[0].z == 3 && p[1].x == 4 && p[1].z == 6, name, "shared: float3 array");

        D3DXMATRIX m{}, r{};
        float* mf = reinterpret_cast<float*>(&m);
        for (int i = 0; i < 16; ++i)
            mf[i] = static_cast<float>(i + 1);
        writer->SetMatrix("World", &m);
        legacy->GetMatrix("World", &r);
        Check(std::memcmp(&m, &r, 64) == 0, name, "shared: float4x4 SM5 -> D3DX");
        legacy->SetMatrix("Basis", &m);
        std::memset(&r, 0, 64);
        reader->GetMatrix("Basis", &r);
        const float* rf = reinterpret_cast<const float*>(&r);
        Check(rf[0] == 1 && rf[2] == 3 && rf[4] == 5 && rf[10] == 11, name, "shared: float3x3 D3DX -> SM5");

        const D3DXVECTOR4 local(9, 9, 9, 9);
        writer->SetVector("Local", &local);
        reader->GetVector("Local", &v);
        Check(v.x == 0.0f, name, "shared: other parameters stay per effect");

        ID3DXEffect* clone = nullptr;
        writer->CloneEffect(device, &clone);
        ID3DXEffectPool* clonePool = nullptr;
        if (clone)
            clone->GetPool(&clonePool);
        Check(clonePool == pool, name, "shared: a clone stays in the pool");
        if (clonePool) clonePool->Release();
        if (clone) clone->Release();

        writer->Release();
        writer = nullptr;
        legacy->Release();
        legacy = nullptr;
        draw(reader, px);
        Check(Near(px[2], 100) && Near(px[1], 100), name,
              "shared: kept after the setting effects are released: " + pixel(px));
        reader->SetTexture("SharedMap", nullptr);
    }

    // A compute shader writes a shared target; another effect reads it.
    ID3DXEffect* compute = native(kSharedCompute, pool, "shared compute");
    ID3DXEffect* consumer = native(kSharedReader, pool, "shared compute reader");
    IDirect3DTexture9* computed = nullptr;
    device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &computed,
                          nullptr);
    if (compute && consumer && computed && back && readback) {
        consumer->SetTexture("ComputedMap", computed);
        std::uint8_t px[4];
        device->BeginScene();
        UINT passes = 0;
        compute->Begin(&passes, 0);
        compute->BeginPass(0);
        compute->EndPass();
        compute->End();
        device->EndScene();
        draw(consumer, px);
        Check(Near(px[1], 255) && Near(px[2], 0), name,
              "shared: compute output read by another effect: " + pixel(px));
    }

    if (computed) computed->Release();
    if (compute) compute->Release();
    if (consumer) consumer->Release();
    if (writer) writer->Release();
    if (reader) reader->Release();
    if (alone) alone->Release();
    if (legacy) legacy->Release();
    if (map) map->Release();
    if (back) back->Release();
    if (readback) readback->Release();
    for (const auto& file : temporary)
        DeleteFileW(file.c_str());
    pool->Release();
}

// ---- SM4+ stage features -------------------------------------------------------
// Draws effect passes over a 64 x 64 target and reads one pixel back.
struct EffectRig {
    IDirect3DDevice9* device;
    const char* name;
    std::vector<std::wstring> files; // removed at the end (clones recompile)
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;

    EffectRig(IDirect3DDevice9* d, const char* n) : device(d), name(n) {
        device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
        device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback,
                                            nullptr);
    }
    ~EffectRig() {
        if (back) back->Release();
        if (readback) readback->Release();
        for (const auto& f : files)
            DeleteFileW(f.c_str());
    }
    ID3DXEffect* Load(const std::string& source, const std::string& label) {
        wchar_t folder[MAX_PATH], path[MAX_PATH];
        GetTempPathW(MAX_PATH, folder);
        GetTempFileNameW(folder, L"mds", 0, path);
        if (FILE* file = _wfopen(path, L"wb")) {
            std::fwrite(source.data(), 1, source.size(), file);
            std::fclose(file);
        }
        files.push_back(path);
        ID3DXEffect* fx = nullptr;
        std::string errors;
        const HRESULT hr = effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
        Check(SUCCEEDED(hr) && fx != nullptr, name, label + ": " + errors);
        return fx;
    }
    // Every pass of the first technique, drawing `type` (a full-screen quad).
    void Draw(ID3DXEffect* fx, D3DPRIMITIVETYPE type = D3DPT_TRIANGLELIST, bool clear = true) {
        const float quad[4][3] = {{-1, 1, 0.5f}, {1, 1, 0.5f}, {-1, -1, 0.5f}, {1, -1, 0.5f}};
        const std::uint16_t list[6] = {0, 1, 2, 2, 1, 3};
        const std::uint16_t strip[4] = {0, 1, 2, 3};
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetFVF(D3DFVF_XYZ);
        device->BeginScene();
        if (clear)
            device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
        UINT passes = 0;
        fx->Begin(&passes, 0);
        for (UINT pass = 0; pass < passes; ++pass) {
            fx->BeginPass(pass);
            if (type == D3DPT_TRIANGLESTRIP)
                device->DrawIndexedPrimitiveUP(type, 0, 4, 2, strip, D3DFMT_INDEX16, quad,
                                               sizeof(quad[0]));
            else
                device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 4, 2, list, D3DFMT_INDEX16,
                                               quad, sizeof(quad[0]));
            fx->EndPass();
        }
        fx->End();
        device->EndScene();
    }
    // The pixel at (x, y) as 0xRRGGBB.
    std::uint32_t Pixel(int x = 20, int y = 20) {
        std::uint32_t value = 0xFFFFFFFF;
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
            SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            std::memcpy(&value,
                        static_cast<const std::uint8_t*>(locked.pBits) + y * locked.Pitch + x * 4, 4);
            value &= 0xFFFFFF;
            readback->UnlockRect();
        }
        return value;
    }
    void Expect(int r, int g, int b, const std::string& label, int x = 20, int y = 20) {
        const std::uint32_t p = Pixel(x, y);
        const int pr = (p >> 16) & 0xFF, pg = (p >> 8) & 0xFF, pb = p & 0xFF;
        Check(Near(pr, r) && Near(pg, g) && Near(pb, b), name,
              label + ": " + std::to_string(pr) + " " + std::to_string(pg) + " " + std::to_string(pb));
    }
    IDirect3DTexture9* Solid(D3DCOLOR color) {
        IDirect3DTexture9* t = nullptr;
        device->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr);
        D3DLOCKED_RECT fill{};
        if (t && SUCCEEDED(t->LockRect(0, &fill, nullptr, 0))) {
            std::memcpy(fill.pBits, &color, 4);
            t->UnlockRect(0);
        }
        return t;
    }
};

const char kUniformStages[] = R"(
struct V { float4 pos : SV_Position; float4 color : COLOR0; };
struct C { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
cbuffer First : register(b0) { float4 Red : packoffset(c0); };
cbuffer Second : register(b1) { float4 Green : register(c0); float Scale; }
Texture2D<float4> Extra : register(t20) < string note = "not a host slot"; >;
struct P { float3 p : CPOS; };
P VS(float3 p : POSITION) { P o; o.p = p; return o; }
C Patch(InputPatch<P, 3> p) { C c; c.edges[0] = c.edges[1] = c.edges[2] = c.inside = 2; return c; }
[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(3)] [patchconstantfunc("Patch")]
P HS(InputPatch<P, 3> p, uint i : SV_OutputControlPointID, uniform float keep) {
    P o; o.p = p[i].p * keep; return o;
}
[domain("tri")]
V DS(C c, float3 w : SV_DomainLocation, const OutputPatch<P, 3> p, uniform float red) {
    V o; o.pos = float4(p[0].p * w.x + p[1].p * w.y + p[2].p * w.z, 1);
    o.color = Red * red; return o;
}
[maxvertexcount(3)]
void GS(triangle V i[3], inout TriangleStream<V> s, uniform bool addGreen, uniform float k = 1) {
    for (int n = 0; n < 3; ++n) {
        V o = i[n];
        if (addGreen) o.color.g = Green.g * Scale * k;
        s.Append(o);
    }
}
float4 PS(V i) : SV_Target { return float4(i.color.rg, Extra.Load(int3(0, 0, 0)).b, 1); }
technique T {
    pass P {
        VertexShader = compile vs_5_0 VS();
        HullShader = compile hs_5_0 HS(1.0);
        DomainShader = compile ds_5_0 DS(0.5);
        GeometryShader = compile gs_5_0 GS(true);
        PixelShader = compile ps_5_0 PS();
    }
}
)";

const char kUniformCompute[] = R"(
Texture2D<float4> OutMap : RENDERCOLORTARGET;
RWTexture2D<float4> Out : register(u0) < string Texture = "OutMap"; >;
Texture2D<float4> Far : register(t25) < string note = "x"; >;
[numthreads(1, 1, 1)] void CS(uint3 id : SV_DispatchThreadID, uniform float red, uniform float green) {
    Out[id.xy] = float4(red, green, Far.Load(int3(0, 0, 0)).b, 1);
}
float4 VS(float3 pos : POSITION) : SV_Position { return float4(pos, 1); }
float4 PS() : SV_Target { return OutMap.Load(int3(0, 0, 0)); }
technique T {
    pass Write { ComputeShader = compile cs_5_0 CS(1.0, 0.5); }
    pass Show { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); }
}
)";

const char kComputeBuffers[] = R"(
AppendStructuredBuffer<uint> List < int Count = 64; >;
ConsumeStructuredBuffer<uint> Taken < string Resource = "List"; >;
RWStructuredBuffer<uint> Marks < int Count = 64; >;
RWByteAddressBuffer Counts < int Size = 16; >;
RWByteAddressBuffer Args < int Size = 16; >;
RWBuffer<uint> Sum < int Count = 4; >;
RWBuffer<float4> Tint < int Count = 2; >;
ByteAddressBuffer CountsIn < string Resource = "Counts"; >;
Buffer<uint> SumIn < string Resource = "Sum"; >;
Buffer<float4> TintIn < string Resource = "Tint"; >;

[numthreads(4, 1, 1)] void Fill(uint3 id : SV_DispatchThreadID) { List.Append(1); }
[numthreads(1, 1, 1)] void Setup() {
    Args.Store3(0, uint3(3, 1, 1));
    Sum[0] = 0;
    Tint[1] = float4(0, 0, 1, 1);
}
[numthreads(1, 1, 1)] void Indirect() {
    uint old;
    InterlockedAdd(Sum[1], 1, old);
    Marks[Marks.IncrementCounter()] = 1;
}
[numthreads(1, 1, 1)] void Take() {
    uint old;
    InterlockedAdd(Sum[2], Taken.Consume(), old);
}
float4 VS(float3 pos : POSITION) : SV_Position { return float4(pos, 1); }
float4 PS(float4 pos : SV_Position) : SV_Target {
    if (pos.x < 32)
        return float4(CountsIn.Load(0), CountsIn.Load(4), CountsIn.Load(8), 255) * float4(20, 20, 20, 1) / 255;
    return float4(SumIn[1] * 20 / 255.0, SumIn[2] * 20 / 255.0, TintIn[1].b, 1);
}
technique T {
    pass Fill < string Dispatch = "1,1,1"; int Iterations = 2; string ResetCounter = "List";
                string CopyCount = "List,Counts"; > { ComputeShader = compile cs_5_0 Fill(); }
    pass Setup < string Dispatch = "1,1,1"; > { ComputeShader = compile cs_5_0 Setup(); }
    pass Indirect < string DispatchIndirect = "Args,0"; string ResetCounter = "Marks";
                    string CopyCount = "Marks,Counts,4"; > { ComputeShader = compile cs_5_0 Indirect(); }
    pass Take < string Dispatch = "2,1,1"; string CopyCount = "List,Counts,8"; > {
        ComputeShader = compile cs_5_0 Take();
    }
    pass Show { VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS(); }
}
)";

// Every graphics stage writes its own element; the next pass reads them back.
const char kGraphicsUavs[] = R"(
RWByteAddressBuffer Seen : register(u1) < int Size = 64; >;
RWStructuredBuffer<uint> Hits : register(u2) < int Count = 4; >;
Texture2D<float4> MarkMap : RENDERCOLORTARGET;
RWTexture2D<float4> Mark : register(u3) < string Texture = "MarkMap"; >;
ByteAddressBuffer SeenIn < string Resource = "Seen"; >;
StructuredBuffer<uint> HitsIn < string Resource = "Hits"; >;
struct V { float4 pos : SV_Position; };
struct P { float3 p : CPOS; };
struct C { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
P VS(float3 p : POSITION, uint id : SV_VertexID) { P o; o.p = p; Seen.Store(0, 51); return o; }
V PlainVS(float3 p : POSITION) { V o; o.pos = float4(p, 1); return o; }
C Patch(InputPatch<P, 3> p) { C c; c.edges[0] = c.edges[1] = c.edges[2] = c.inside = 1; return c; }
[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(3)] [patchconstantfunc("Patch")]
P HS(InputPatch<P, 3> p, uint i : SV_OutputControlPointID) { Seen.Store(4, 102); return p[i]; }
[domain("tri")]
V DS(C c, float3 w : SV_DomainLocation, const OutputPatch<P, 3> p) {
    Seen.Store(8, 153);
    V o; o.pos = float4(p[0].p * w.x + p[1].p * w.y + p[2].p * w.z, 1); return o;
}
[maxvertexcount(3)]
void GS(triangle V i[3], inout TriangleStream<V> s) {
    Seen.Store(12, 204);
    for (int n = 0; n < 3; ++n) s.Append(i[n]);
}
float4 Write(V i) : SV_Target {
    InterlockedAdd(Hits[0], 1);
    Mark[uint2(0, 0)] = float4(0, 0, 1, 1);
    return 0;
}
float4 Read(V i) : SV_Target {
    if (i.pos.x < 32)
        return float4(SeenIn.Load(0) / 255.0, SeenIn.Load(4) / 255.0, SeenIn.Load(8) / 255.0, 1);
    return float4(SeenIn.Load(12) / 255.0, HitsIn[0] > 1000 ? 1 : 0, MarkMap.Load(int3(0, 0, 0)).b, 1);
}
technique T {
    pass Stages {
        VertexShader = compile vs_5_0 VS(); HullShader = compile hs_5_0 HS();
        DomainShader = compile ds_5_0 DS(); GeometryShader = compile gs_5_0 GS();
        PixelShader = compile ps_5_0 Write();
    }
    pass Show { VertexShader = compile vs_5_0 PlainVS(); PixelShader = compile ps_5_0 Read(); }
}
)";

void RunStageFeatures(IDirect3DDevice9* device, const char* name) {
    EffectRig rig(device, name);
    IDirect3DTexture9* blue = rig.Solid(D3DCOLOR_XRGB(0, 0, 200));
    IDirect3DTexture9* target = nullptr;
    device->CreateTexture(1, 1, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &target,
                          nullptr);
    const D3DXVECTOR4 one(1, 1, 1, 1);

    if (ID3DXEffect* fx = rig.Load(kUniformStages, "uniform / cbuffer effect")) {
        fx->SetVector("Red", &one);
        fx->SetVector("Green", &one);
        fx->SetFloat("Scale", 0.25f);
        fx->SetTexture("Extra", blue);
        rig.Draw(fx);
        rig.Expect(128, 64, 200, "uniform arguments of HS / DS / GS, two cbuffers, t20");
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kUniformCompute, "uniform compute effect")) {
        fx->SetTexture("OutMap", target);
        fx->SetTexture("Far", blue);
        rig.Draw(fx);
        rig.Expect(255, 128, 200, "uniform arguments of a compute shader, t25");
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kComputeBuffers, "compute buffer effect")) {
        for (int frame = 0; frame < 2; ++frame) {
            rig.Draw(fx);
            // 4 threads x 2 iterations, 3 indirect groups, 8 - 2 consumed.
            rig.Expect(160, 60, 120, "append counter, IncrementCounter, consume counter", 10, 20);
            rig.Expect((frame + 1) * 60, (frame + 1) * 40, 255,
                       "indirect dispatch, consumed values, typed buffer", 50, 20);
        }
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kGraphicsUavs, "graphics UAV effect")) {
        fx->SetTexture("MarkMap", target);
        for (int frame = 0; frame < 2; ++frame) {
            rig.Draw(fx);
            rig.Expect(51, 102, 153, "writes of the vertex, hull and domain shaders", 10, 20);
            rig.Expect(204, 255, 255, "writes of the geometry and pixel shaders", 50, 20);
        }
        fx->Release();
    }
    if (target) target->Release();
    if (blue) blue->Release();
}

// Capture with stream output, then redraw what was captured (DrawAuto).
const char kDrawAuto[] = R"(
RWByteAddressBuffer Captured < int Size = 4096; >;
struct V { float3 p : CPOS; };
struct G { float4 pos : GPOS; float3 col : COLOR0; };
struct O { float4 pos : SV_Position; float3 col : COLOR0; };
V VS(float3 p : POSITION) { V o; o.p = p; return o; }
[maxvertexcount(3)]
void GS(triangle V i[3], inout TriangleStream<G> s) {
    for (int n = 0; n < 3; ++n) {
        G o;
        o.pos = float4(i[n].p.x * 0.5 - 0.5, i[n].p.yz, 1);
        o.col = float3(0, 1, 0);
        s.Append(o);
    }
}
O Redraw(float4 pos : GPOS, float3 col : COLOR0) { O o; o.pos = pos; o.col = col; return o; }
float4 PS(O i) : SV_Target { return float4(i.col, 1); }
technique T {
    pass Capture < string StreamOut = "Captured"; > {
        VertexShader = compile vs_5_0 VS();
        GeometryShader = ConstructGSWithSO(CompileShader(gs_5_0, GS()), "GPOS.xyzw; COLOR0.xyz");
    }
    pass Again < string DrawAuto = "Captured"; > {
        VertexShader = compile vs_5_0 Redraw(); PixelShader = compile ps_5_0 PS();
    }
}
)";
// Two geometry streams into two buffers.
const char kMultiStream[] = R"(
RWByteAddressBuffer First < int Size = 1024; >;
RWByteAddressBuffer Second < int Size = 1024; >;
ByteAddressBuffer FirstIn < string Resource = "First"; >;
ByteAddressBuffer SecondIn < string Resource = "Second"; >;
struct V { float3 p : CPOS; };
struct A { float4 col : COLA; };
struct B { float2 pad : PADB; float4 col : COLB; };
struct O { float4 pos : SV_Position; };
V VS(float3 p : POSITION) { V o; o.p = p; return o; }
O PlainVS(float3 p : POSITION) { O o; o.pos = float4(p, 1); return o; }
[maxvertexcount(2)]
void GS(triangle V i[3], inout PointStream<A> a, inout PointStream<B> b) {
    A x; x.col = float4(0.2, 0, 0, 1); a.Append(x);
    B y; y.pad = 0; y.col = float4(0, 0.4, 0.6, 1); b.Append(y);
}
float4 PS(O i) : SV_Target {
    return float4(asfloat(FirstIn.Load(0)), asfloat(SecondIn.Load(4)), asfloat(SecondIn.Load(8)), 1);
}
technique T {
    pass Capture < string StreamOut = "First,Second"; > {
        VertexShader = compile vs_5_0 VS();
        GeometryShader = ConstructGSWithSO(CompileShader(gs_5_0, GS()), "0:COLA.xyzw", "1:COLB.xyzw");
    }
    pass Show { VertexShader = compile vs_5_0 PlainVS(); PixelShader = compile ps_5_0 PS(); }
}
)";
// Every triangle of the quad has exactly one neighbour.
const char kAdjacency[] = R"(
struct V { float3 p : CPOS; };
struct O { float4 pos : SV_Position; float3 col : COLOR0; };
V VS(float3 p : POSITION) { V o; o.p = p; return o; }
[maxvertexcount(3)]
void GS(triangleadj V i[6], inout TriangleStream<O> s) {
    float count = any(i[1].p != i[4].p) + any(i[3].p != i[0].p) + any(i[5].p != i[2].p);
    float3 n = any(i[1].p != i[4].p) ? i[1].p : any(i[3].p != i[0].p) ? i[3].p : i[5].p;
    for (int k = 0; k < 6; k += 2) {
        O o; o.pos = float4(i[k].p, 1);
        o.col = float3(count * 0.2, abs(n.x), abs(n.y));
        s.Append(o);
    }
}
float4 PS(O i) : SV_Target { return float4(i.col, 1); }
technique T { pass P {
    VertexShader = compile vs_5_0 VS(); GeometryShader = compile gs_5_0 GS();
    PixelShader = compile ps_5_0 PS();
} }
)";
const char kPatches[] = R"(
struct P { float3 p : CPOS; };
struct C4 { float edges[4] : SV_TessFactor; float inside[2] : SV_InsideTessFactor; };
struct C3 { float edges[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
struct O { float4 pos : SV_Position; };
P VS(float3 p : POSITION) { P o; o.p = p; return o; }
C4 Patch4(InputPatch<P, 4> p) {
    C4 c; c.edges[0] = c.edges[1] = c.edges[2] = c.edges[3] = c.inside[0] = c.inside[1] = 3; return c;
}
[domain("quad")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(4)] [patchconstantfunc("Patch4")]
P HS4(InputPatch<P, 4> p, uint i : SV_OutputControlPointID) { return p[i]; }
[domain("quad")]
O DS4(C4 c, float2 uv : SV_DomainLocation, const OutputPatch<P, 4> p) {
    O o; o.pos = float4(lerp(lerp(p[0].p, p[1].p, uv.x), lerp(p[2].p, p[3].p, uv.x), uv.y), 1); return o;
}
C3 Patch3(InputPatch<P, 3> p) { C3 c; c.edges[0] = c.edges[1] = c.edges[2] = c.inside = 2; return c; }
[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(3)] [patchconstantfunc("Patch3")]
P HS3(InputPatch<P, 3> p, uint i : SV_OutputControlPointID) { return p[i]; }
[domain("tri")]
O DS3(C3 c, float3 w : SV_DomainLocation, const OutputPatch<P, 3> p) {
    O o; o.pos = float4(p[0].p * w.x + p[1].p * w.y + p[2].p * w.z, 1); return o;
}
float4 Red(O i) : SV_Target { return float4(1, 0, 0, 1); }
float4 Green(O i) : SV_Target { return float4(0, 1, 0, 1); }
technique T { pass Four {
    VertexShader = compile vs_5_0 VS(); HullShader = compile hs_5_0 HS4();
    DomainShader = compile ds_5_0 DS4(); PixelShader = compile ps_5_0 Red();
} }
technique U { pass Three {
    VertexShader = compile vs_5_0 VS(); HullShader = compile hs_5_0 HS3();
    DomainShader = compile ds_5_0 DS3(); PixelShader = compile ps_5_0 Green();
} }
)";
// One draw into two viewports, and into the six faces of a cube.
const char kArrays[] = R"(
TextureCube<float4> CubeMap : RENDERCOLORTARGET;
SamplerState Point { Filter = MIN_MAG_MIP_POINT; };
struct V { float3 p : CPOS; };
struct F { float4 pos : SV_Position; float4 col : COLOR0; uint face : SV_RenderTargetArrayIndex; };
struct W { float4 pos : SV_Position; float4 col : COLOR0; uint view : SV_ViewportArrayIndex; };
struct O { float4 pos : SV_Position; };
V VS(float3 p : POSITION) { V o; o.p = p; return o; }
O PlainVS(float3 p : POSITION) { O o; o.pos = float4(p, 1); return o; }
[maxvertexcount(18)]
void Faces(triangle V i[3], inout TriangleStream<F> s) {
    for (uint face = 0; face < 6; ++face) {
        for (int n = 0; n < 3; ++n) {
            F o; o.pos = float4(i[n].p, 1); o.face = face; o.col = float4(face * 0.2, 0, 0, 1);
            s.Append(o);
        }
        s.RestartStrip();
    }
}
[maxvertexcount(6)]
void Views(triangle V i[3], inout TriangleStream<W> s) {
    for (uint view = 0; view < 2; ++view) {
        for (int n = 0; n < 3; ++n) {
            W o; o.pos = float4(i[n].p, 1); o.view = view;
            o.col = view == 0 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);
            s.Append(o);
        }
        s.RestartStrip();
    }
}
float4 FacePS(F i) : SV_Target { return i.col; }
float4 ViewPS(W i) : SV_Target { return i.col; }
float4 Show(O i) : SV_Target {
    float3 d = i.pos.x < 32 ? float3(0, -1, 0) : float3(0, 0, -1);
    return float4(CubeMap.Sample(Point, d).r, 0, 1, 1);
}
technique T {
    pass Cube < string LayeredTarget = "CubeMap"; bool LayeredClear = true; > {
        VertexShader = compile vs_5_0 VS(); GeometryShader = compile gs_5_0 Faces();
        PixelShader = compile ps_5_0 FacePS();
    }
    pass Sample { VertexShader = compile vs_5_0 PlainVS(); PixelShader = compile ps_5_0 Show(); }
}
technique U {
    pass Split < string Viewports = "0,0,0.5,1; 0.5,0,0.5,1"; > {
        VertexShader = compile vs_5_0 VS(); GeometryShader = compile gs_5_0 Views();
        PixelShader = compile ps_5_0 ViewPS();
    }
}
)";
// A compute shader decides what the next pass draws.
const char kDrawIndirect[] = R"(
RWByteAddressBuffer Args : register(u0) < int Size = 16; >;
struct O { float4 pos : SV_Position; };
[numthreads(1, 1, 1)]
void Fill(uint3 id : SV_DispatchThreadID) { Args.Store4(0, uint4(6, 1, 0, 0)); }
O VS(uint id : SV_VertexID) {
    const float2 corner[6] = {float2(0, 1), float2(1, 1), float2(0, -1),
                              float2(0, -1), float2(1, 1), float2(1, -1)};
    O o; o.pos = float4(corner[id], 0.5, 1); return o;
}
float4 PS(O i) : SV_Target { return float4(0, 1, 1, 1); }
technique T {
    pass Count { ComputeShader = compile cs_5_0 Fill(); }
    pass Draw < string DrawIndirect = "Args"; string Topology = "TriangleList"; > {
        VertexShader = compile vs_5_0 VS(); PixelShader = compile ps_5_0 PS();
    }
}
)";

void RunGeometryFeatures(IDirect3DDevice9* device, const char* name) {
    EffectRig rig(device, name);
    if (ID3DXEffect* fx = rig.Load(kDrawAuto, "DrawAuto effect")) {
        for (int frame = 0; frame < 2; ++frame) {
            rig.Draw(fx);
            rig.Expect(0, 255, 0, "captured triangles drawn again", 10, 30);
            rig.Expect(0, 0, 0, "only the captured area", 50, 30);
        }
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kMultiStream, "multiple stream effect")) {
        rig.Draw(fx);
        rig.Expect(51, 102, 153, "two streams into two buffers");
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kAdjacency, "adjacency effect")) {
        rig.Draw(fx); // indexed list: the neighbour of the upper left triangle is (1, -1)
        rig.Expect(51, 255, 255, "triangleadj, indexed list", 10, 10);
        rig.Draw(fx, D3DPT_TRIANGLESTRIP);
        rig.Expect(51, 255, 255, "triangleadj, strip", 50, 50);
        // Two triangles that share positions but no vertex (a UV seam).
        const float soup[6][3] = {{-1, 1, 0.5f}, {1, 1, 0.5f},  {-1, -1, 0.5f},
                                  {-1, -1, 0.5f}, {1, 1, 0.5f}, {1, -1, 0.5f}};
        device->BeginScene();
        UINT passes = 0;
        fx->Begin(&passes, 0);
        fx->BeginPass(0);
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.0f, 0);
        device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, soup, sizeof(soup[0]));
        fx->EndPass();
        fx->End();
        device->EndScene();
        rig.Expect(51, 255, 255, "triangleadj across a seam", 10, 10);
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kPatches, "patch effect")) {
        rig.Draw(fx, D3DPT_TRIANGLESTRIP); // 4 vertices: one patch
        rig.Expect(255, 0, 0, "4-control-point patch", 10, 10);
        rig.Expect(255, 0, 0, "4-control-point patch", 50, 50);
        fx->SetTechnique("U");
        rig.Draw(fx, D3DPT_TRIANGLESTRIP);
        rig.Expect(0, 255, 0, "tessellation of a triangle strip", 10, 10);
        rig.Expect(0, 255, 0, "tessellation of a triangle strip", 50, 50);
        fx->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kArrays, "array index effect")) {
        IDirect3DCubeTexture9* cube = nullptr;
        device->CreateCubeTexture(16, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                  &cube, nullptr);
        D3DXPARAMETER_DESC desc{};
        fx->GetParameterDesc(fx->GetParameterByName(nullptr, "CubeMap"), &desc);
        Check(desc.Type == D3DXPT_TEXTURECUBE, name, "TextureCube<float4> reports a cube texture");
        fx->SetTexture("CubeMap", cube);
        for (int frame = 0; frame < 2; ++frame) {
            rig.Draw(fx);
            rig.Expect(153, 0, 255, "cube face -Y", 10, 20);
            rig.Expect(255, 0, 255, "cube face -Z", 50, 20);
        }
        fx->SetTechnique("U");
        rig.Draw(fx);
        rig.Expect(255, 0, 0, "first viewport", 10, 20);
        rig.Expect(0, 255, 0, "second viewport", 50, 20);
        fx->Release();
        if (cube) cube->Release();
    }
    if (ID3DXEffect* fx = rig.Load(kDrawIndirect, "indirect draw effect")) {
        rig.Draw(fx);
        rig.Expect(0, 255, 255, "vertex count from the compute shader", 50, 20);
        rig.Expect(0, 0, 0, "vertex count from the compute shader", 10, 20);
        fx->Release();
    }
}

// Green where every edge has a neighbour triangle, red otherwise.
const char kClosedMesh[] = R"(
struct V { float3 p : CPOS; };
struct O { float4 pos : SV_Position; float3 col : COLOR0; };
V VS(float3 p : POSITION) { V o; o.p = p; return o; }
[maxvertexcount(3)]
void GS(triangleadj V i[6], inout TriangleStream<O> s) {
    const bool open = all(i[1].p == i[4].p) || all(i[3].p == i[0].p) || all(i[5].p == i[2].p);
    for (int k = 0; k < 6; k += 2) {
        O o; o.pos = float4(i[k].p, 1);
        o.col = open ? float3(1, 0, 0) : float3(0, 1, 0);
        s.Append(o);
    }
}
float4 PS(O i) : SV_Target { return float4(i.col, 1); }
technique T { pass P {
    VertexShader = compile vs_5_0 VS(); GeometryShader = compile gs_5_0 GS(); PixelShader = compile ps_5_0 PS(); } }
)";

// Compute pre-tessellation: an octahedron with smooth normals bulges with PN
// triangles; the edge buffer follows; a rewritten buffer is subdivided again.
void RunPreTessellation(IDirect3DDevice9* device, const char* name) {
    struct MmdVertex {
        float x, y, z, nx, ny, nz, u, v;
    };
    struct EdgeVertex {
        float x, y, z;
        D3DCOLOR color;
    };
    const float tip[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    // Front faces (towards -z) first; face 0 is the upper right one.
    const std::uint16_t faces[24] = {0, 2, 5, 2, 1, 5, 1, 3, 5, 3, 0, 5,
                                     2, 0, 4, 1, 2, 4, 3, 1, 4, 0, 3, 4};
    const auto mesh = [&](float radius, MmdVertex out[6], EdgeVertex edge[6]) {
        for (int i = 0; i < 6; ++i) {
            out[i] = {tip[i][0] * radius, tip[i][1] * radius, 0.5f + tip[i][2] * radius,
                      tip[i][0], tip[i][1], tip[i][2], 0, 0};
            edge[i] = {out[i].x * 1.25f, out[i].y * 1.25f, out[i].z, D3DCOLOR_XRGB(255, 0, 0)};
        }
    };
    MmdVertex vertices[6];
    EdgeVertex edges[6];
    mesh(0.4f, vertices, edges);
    IDirect3DVertexBuffer9* vb = nullptr;
    IDirect3DVertexBuffer9* vb2 = nullptr;
    IDirect3DIndexBuffer9* ib = nullptr;
    device->CreateVertexBuffer(sizeof(vertices), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb, nullptr);
    device->CreateVertexBuffer(sizeof(edges), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &vb2, nullptr);
    device->CreateIndexBuffer(sizeof(faces), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED,
                              &ib, nullptr);
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);
    wchar_t folder[MAX_PATH], path[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    GetTempFileNameW(folder, L"mds", 0, path);
    if (FILE* file = _wfopen(path, L"wb")) {
        std::fwrite(kClosedMesh, 1, sizeof(kClosedMesh) - 1, file);
        std::fclose(file);
    }
    ID3DXEffect* fx = nullptr;
    std::string errors;
    effect::CreateNativeEffect(device, path, nullptr, &fx, &errors);
    Check(fx != nullptr, name, "closed-mesh effect: " + errors);
    if (vb && vb2 && ib && back && readback && fx) {
        void* data = nullptr;
        const auto write = [&](IDirect3DVertexBuffer9* to, const void* from, std::size_t bytes) {
            to->Lock(0, 0, &data, 0);
            std::memcpy(data, from, bytes);
            to->Unlock();
        };
        write(vb, vertices, sizeof(vertices));
        write(vb2, edges, sizeof(edges));
        ib->Lock(0, 0, &data, 0);
        std::memcpy(data, faces, sizeof(faces));
        ib->Unlock();
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetRenderState(D3DRS_LIGHTING, FALSE);

        using Image = std::vector<DWORD>;
        const auto draw = [&](bool edge, UINT firstTriangle, UINT triangles, bool closed) {
            device->BeginScene();
            device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
            if (edge) {
                device->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
                device->SetStreamSource(0, vb2, 0, sizeof(EdgeVertex));
            } else {
                device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
                device->SetStreamSource(0, vb, 0, sizeof(MmdVertex));
            }
            device->SetIndices(ib);
            UINT passes = 0;
            if (closed) {
                fx->Begin(&passes, 0);
                fx->BeginPass(0);
            }
            device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 6, firstTriangle * 3, triangles);
            if (closed) {
                fx->EndPass();
                fx->End();
            }
            device->EndScene();
            Image image(64 * 64, 0);
            D3DLOCKED_RECT locked{};
            if (SUCCEEDED(device->GetRenderTargetData(back, readback)) &&
                SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                for (int y = 0; y < 64; ++y)
                    for (int x = 0; x < 64; ++x)
                        image[y * 64 + x] = reinterpret_cast<const DWORD*>(
                            static_cast<const BYTE*>(locked.pBits) + y * locked.Pitch)[x] & 0xFFFFFF;
                readback->UnlockRect();
            }
            return image;
        };
        const auto expect = [&](const Image& image, int x, int y, DWORD want, const char* what) {
            char text[160];
            std::snprintf(text, sizeof(text), "pre-tessellation, %s: (%d, %d) = 0x%06lX", what, x, y,
                          static_cast<unsigned long>(image[y * 64 + x]));
            Check(image[y * 64 + x] == want, name, text);
        };
        // The front and the back half have their own factor.
        const auto set = [&](UINT factor, bool pn, UINT backFactor) {
            const d3d9rhi::PreTessellationRange ranges[2] = {{0, 12, factor}, {12, 12, backFactor}};
            Check(d3d9rhi::SetPreTessellation(device, ib, vb, vb2, 6, ranges, 2, pn), name,
                  "SetPreTessellation");
        };
        // (39, 24) lies between the flat diamond and the bulging outline.
        const Image plain = draw(false, 0, 8, false);
        expect(plain, 31, 31, 0xFFFFFF, "original centre");
        expect(plain, 39, 24, 0, "original outline");
        set(4, false, 2);
        const Image flat = draw(false, 0, 8, false);
        int changed = 0;
        for (std::size_t i = 0; i < flat.size(); ++i)
            changed += flat[i] != plain[i];
        Check(changed <= 4, name, "flat subdivision keeps the shape: " + std::to_string(changed));
        set(4, true, 2);
        const Image seam = draw(false, 0, 8, false);
        expect(seam, 39, 24, 0, "an edge between two factors stays straight");
        set(4, true, 4);
        const Image bent = draw(false, 0, 8, false);
        expect(bent, 31, 31, 0xFFFFFF, "PN centre");
        expect(bent, 39, 24, 0xFFFFFF, "PN outline");
        const Image one = draw(false, 0, 1, false);
        expect(one, 39, 24, 0xFFFFFF, "one triangle of the range");
        expect(one, 24, 39, 0, "other triangles not drawn");
        const Image third = draw(false, 2, 1, false);
        expect(third, 24, 39, 0xFFFFFF, "a later triangle");
        expect(third, 39, 24, 0, "a later triangle only");
        const Image rim = draw(true, 0, 8, false);
        expect(rim, 40, 23, 0xFF0000, "edge buffer follows the bent surface");
        const Image welded = draw(false, 0, 8, true);
        expect(welded, 31, 31, 0x00FF00, "adjacency across the subdivided mesh");
        expect(welded, 36, 27, 0x00FF00, "adjacency inside the subdivided mesh");
        // Smaller after a rewrite: the cached vertices are rebuilt.
        mesh(0.2f, vertices, edges);
        write(vb, vertices, sizeof(vertices));
        write(vb2, edges, sizeof(edges));
        const Image shrunk = draw(false, 0, 8, false);
        expect(shrunk, 31, 31, 0xFFFFFF, "rewritten centre");
        expect(shrunk, 39, 24, 0, "rewritten outline");
        set(1, true, 1);
        const Image off = draw(false, 0, 8, false);
        expect(off, 31, 31, 0xFFFFFF, "turned off");
        device->SetStreamSource(0, nullptr, 0, 0);
        device->SetIndices(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
        device->SetRenderState(D3DRS_LIGHTING, TRUE);
    }
    if (fx)
        fx->Release();
    DeleteFileW(path);
    if (readback)
        readback->Release();
    if (back)
        back->Release();
    if (ib)
        ib->Release();
    if (vb2)
        vb2->Release();
    if (vb)
        vb->Release();
}

bool Run(rhi::Backend backend, const char* name) {
    std::string error;
    IDirect3D9* d3d = d3d9rhi::CreateDirect3D9OnRhi(backend, {}, &error);
    if (d3d == nullptr) {
        std::printf("[%s] SKIP: %s\n", name, error.c_str());
        return false;
    }
    HWND window = CreateTestWindow();
    D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = 64;
    pp.BackBufferHeight = 64;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = window;
    pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9* device = nullptr;
    HRESULT hr = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    Check(SUCCEEDED(hr) && device != nullptr, name, "CreateDevice");
    if (device == nullptr) {
        d3d->Release();
        DestroyWindow(window);
        return true;
    }
    D3DCAPS9 caps{};
    device->GetDeviceCaps(&caps);
    Check(caps.PixelShaderVersion >= D3DPS_VERSION(3, 0), name, "SM3 caps");

    device->BeginScene();
    device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, D3DCOLOR_XRGB(0, 0, 255), 1.0f, 0);

    // Left half: FFP, pre-transformed, triangle fan, vertex colour.
    const DWORD red = D3DCOLOR_XRGB(255, 0, 0);
    const RhwVertex fan[4] = {{0, 0, 0.5f, 1, red}, {32, 0, 0.5f, 1, red}, {32, 64, 0.5f, 1, red},
                              {0, 64, 0.5f, 1, red}};
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    Check(SUCCEEDED(device->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, fan, sizeof(RhwVertex))), name,
          "DrawPrimitiveUP fan");

    // Right half: translated vs_3_0 / ps_3_0.
    const auto vsCode = Compile("VS", "vs_3_0");
    const auto psCode = Compile("PS", "ps_3_0");
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    Check(!vsCode.empty() && SUCCEEDED(device->CreateVertexShader(
                                 reinterpret_cast<const DWORD*>(vsCode.data()), &vs)),
          name, "CreateVertexShader");
    Check(!psCode.empty() && SUCCEEDED(device->CreatePixelShader(
                                 reinterpret_cast<const DWORD*>(psCode.data()), &ps)),
          name, "CreatePixelShader");
    IDirect3DTexture9* texture = nullptr;
    Check(SUCCEEDED(device->CreateTexture(2, 2, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &texture,
                                          nullptr)),
          name, "CreateTexture");
    if (texture != nullptr) {
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(texture->LockRect(0, &locked, nullptr, 0))) {
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 2; ++x)
                    reinterpret_cast<DWORD*>(static_cast<BYTE*>(locked.pBits) + y * locked.Pitch)[x] =
                        D3DCOLOR_ARGB(255, 255, 255, 0); // yellow
            texture->UnlockRect(0);
        }
    }
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
        {0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0},
        D3DDECL_END()};
    IDirect3DVertexDeclaration9* decl = nullptr;
    device->CreateVertexDeclaration(elements, &decl);
    const Vertex quad[4] = {{0, 1, 0.5f, 0, 0}, {1, 1, 0.5f, 1, 0}, {0, -1, 0.5f, 0, 1},
                            {1, -1, 0.5f, 1, 1}};
    IDirect3DVertexBuffer9* vb = nullptr;
    Check(SUCCEEDED(device->CreateVertexBuffer(sizeof(quad), D3DUSAGE_WRITEONLY, 0,
                                               D3DPOOL_MANAGED, &vb, nullptr)),
          name, "CreateVertexBuffer");
    if (vb != nullptr) {
        void* data = nullptr;
        vb->Lock(0, 0, &data, 0);
        std::memcpy(data, quad, sizeof(quad));
        vb->Unlock();
    }
    // Identity, transposed for the column-major register layout FXC uses.
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float tint[4] = {1.0f, 0.5f, 1.0f, 1.0f};
    device->SetVertexShader(vs);
    device->SetPixelShader(ps);
    device->SetVertexShaderConstantF(0, identity, 4);
    device->SetPixelShaderConstantF(4, tint, 1);
    device->SetTexture(0, texture);
    device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    device->SetVertexDeclaration(decl);
    device->SetStreamSource(0, vb, 0, sizeof(Vertex));
    Check(SUCCEEDED(device->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2)), name, "DrawPrimitive");
    device->EndScene();

    // Read back the back buffer.
    IDirect3DSurface9* back = nullptr;
    IDirect3DSurface9* readback = nullptr;
    device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    device->CreateOffscreenPlainSurface(64, 64, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &readback, nullptr);
    Check(back != nullptr && readback != nullptr &&
              SUCCEEDED(device->GetRenderTargetData(back, readback)),
          name, "GetRenderTargetData");
    if (readback != nullptr) {
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(readback->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            const auto pixel = [&](int x, int y) {
                return reinterpret_cast<const DWORD*>(static_cast<const BYTE*>(locked.pBits) +
                                                      y * locked.Pitch)[x];
            };
            const DWORD l = pixel(16, 32), r = pixel(48, 32);
            char what[128];
            std::snprintf(what, sizeof(what), "left 0x%08lX expected red", static_cast<unsigned long>(l));
            Check(Near((l >> 16) & 0xFF, 255) && Near((l >> 8) & 0xFF, 0) && Near(l & 0xFF, 0), name, what);
            std::snprintf(what, sizeof(what), "right 0x%08lX expected 255,128,0", static_cast<unsigned long>(r));
            Check(Near((r >> 16) & 0xFF, 255) && Near((r >> 8) & 0xFF, 128) && Near(r & 0xFF, 0), name, what);
            readback->UnlockRect();
        }
    }
    Check(SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)), name, "Present");
    RunResourceFeatures(d3d, device, name);
    for (const UINT factor : {1u, 4u}) {
        RunTangents(device, name, factor);
        RunDerivedInputs(device, name, factor);
    }
    RunPreTessellation(device, name);
    RunMirroredTangents(device, name);
    RunSkinnedTangents(device, name);
    RunStageParameters(device, name);
    RunComputeHostSlots(device, name);
    RunSharedParameters(device, name);
    RunStageFeatures(device, name);
    RunGeometryFeatures(device, name);

    if (readback)
        readback->Release();
    if (back)
        back->Release();
    device->SetVertexShader(nullptr);
    device->SetPixelShader(nullptr);
    device->SetTexture(0, nullptr);
    device->SetStreamSource(0, nullptr, 0, 0);
    device->SetVertexDeclaration(nullptr);
    if (vb)
        vb->Release();
    if (decl)
        decl->Release();
    if (texture)
        texture->Release();
    if (vs)
        vs->Release();
    if (ps)
        ps->Release();
    device->Release();
    d3d->Release();
    DestroyWindow(window);
    std::printf("[%s] done\n", name);
    return true;
}

} // namespace

int main() {
    const bool ran11 = Run(rhi::Backend::D3D11, "D3D9 on D3D11");
    const bool ran12 = Run(rhi::Backend::D3D12, "D3D9 on D3D12");
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    if (!ran11 && !ran12)
        return 77;
    std::printf("PASS\n");
    return 0;
}

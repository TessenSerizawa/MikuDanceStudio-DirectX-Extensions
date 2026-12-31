// What a draw costs the CPU on DX11 / DX12: many small draws in the ways MMD and MME
// make them, and their picture, which must not depend on what was drawn before.
//   draw_cost_test [--frames N]
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/rhi/rhi.hpp"

using namespace mikudancestudio;

namespace {
constexpr int kModels = 40, kMaterials = 25, kSize = 256;
int g_failures = 0;
void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAILED: %s\n", what.c_str());
        ++g_failures;
    }
}

const char kShader[] = R"(
float4x4 world : register(c0);
float4 tint : register(c4);
sampler2D image : register(s0);
struct Out { float4 pos : POSITION; float2 uv : TEXCOORD0; };
Out VS(float3 p : POSITION, float3 n : NORMAL, float2 uv : TEXCOORD0) {
    Out o;
    o.pos = mul(float4(p, 1), world);
    o.uv = uv;
    return o;
}
float4 PS(float2 uv : TEXCOORD0) : COLOR0 { return tex2D(image, uv) * tint; }
)";

struct Vertex {
    float p[3], n[3], uv[2];
};

struct Scene {
    IDirect3DDevice9* device;
    IDirect3DVertexBuffer9* vertices[2] = {};
    IDirect3DIndexBuffer9* indices = nullptr;
    IDirect3DTexture9* textures[3] = {};
    IDirect3DVertexShader9* vs = nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    IDirect3DVertexDeclaration9* layout = nullptr;
    IDirect3DStateBlock9* saved = nullptr;
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;

    explicit Scene(IDirect3DDevice9* d) : device(d) {
        const Vertex quad[2][4] = {{{{0, 0, .5f}, {0, 0, -1}, {0, 0}},
                                    {{1, 0, .5f}, {0, 0, -1}, {4, 0}},
                                    {{0, 1, .5f}, {0, 0, -1}, {0, 4}},
                                    {{1, 1, .5f}, {0, 0, -1}, {4, 4}}},
                                   {{{0, 0, .5f}, {0, 0, -1}, {0, 0}},
                                    {{.5f, 0, .5f}, {0, 0, -1}, {1, 0}},
                                    {{0, 1, .5f}, {0, 0, -1}, {0, 1}},
                                    {{.5f, 1, .5f}, {0, 0, -1}, {1, 1}}}};
        void* data = nullptr;
        for (int i = 0; i < 2; ++i) {
            device->CreateVertexBuffer(sizeof(quad[i]), D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED,
                                       &vertices[i], nullptr);
            vertices[i]->Lock(0, 0, &data, 0);
            std::memcpy(data, quad[i], sizeof(quad[i]));
            vertices[i]->Unlock();
        }
        device->CreateIndexBuffer(12, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &indices,
                                  nullptr);
        indices->Lock(0, 0, &data, 0);
        const WORD order[] = {0, 1, 2, 2, 1, 3};
        std::memcpy(data, order, sizeof(order));
        indices->Unlock();
        for (int t = 0; t < 3; ++t) {
            device->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &textures[t],
                                  nullptr);
            D3DLOCKED_RECT locked{};
            textures[t]->LockRect(0, &locked, nullptr, 0);
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x)
                    reinterpret_cast<DWORD*>(static_cast<char*>(locked.pBits) +
                                             y * locked.Pitch)[x] =
                        0xFF000000u | ((x + y + t) % 3 == 0 ? 0xFFFFFFu : 0x204060u << t);
            textures[t]->UnlockRect(0);
        }
        for (int i = 0; i < 2; ++i) {
            rhi::ShaderCompileRequest request;
            request.source = kShader;
            request.length = sizeof(kShader) - 1;
            request.entryPoint = i == 0 ? "VS" : "PS";
            request.target = i == 0 ? "vs_3_0" : "ps_3_0";
            rhi::ShaderCompileResult result;
            Check(rhi::CompileShaderEx(request, &result), "compile: " + result.messages);
            const auto* code = reinterpret_cast<const DWORD*>(result.bytecode.data());
            if (i == 0)
                device->CreateVertexShader(code, &vs);
            else
                device->CreatePixelShader(code, &ps);
        }
        const D3DVERTEXELEMENT9 elements[] = {
            {0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0},
            {0, 12, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_NORMAL, 0},
            {0, 24, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0},
            D3DDECL_END()};
        device->CreateVertexDeclaration(elements, &layout);
        // What an effect saves around itself.
        device->BeginStateBlock();
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
        device->SetTexture(0, nullptr);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        const float zero[20] = {};
        device->SetVertexShaderConstantF(0, zero, 4);
        device->SetPixelShaderConstantF(4, zero, 1);
        device->EndStateBlock(&saved);
        device->CreateRenderTarget(kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE,
                                   &target, nullptr);
        device->CreateOffscreenPlainSurface(kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &copy,
                                            nullptr);
        Check(vs && ps && layout && saved && target && copy, "resources");
    }
    ~Scene() {
        IUnknown* all[] = {vertices[0], vertices[1], indices, textures[0], textures[1], textures[2],
                           vs,          ps,          layout,  saved,       target,      copy};
        for (IUnknown* object : all)
            if (object != nullptr)
                object->Release();
    }
    static D3DMATRIX Place(int model, int material) {
        D3DMATRIX m{};
        m._11 = 2.0f / kMaterials;
        m._22 = 2.0f / kModels;
        m._33 = m._44 = 1;
        m._41 = -1 + 2.0f * static_cast<float>(material) / kMaterials;
        m._42 = 1 - 2.0f * static_cast<float>(model + 1) / kModels;
        return m;
    }
    // One draw.  `kind`: 0 fixed function, 1 shaders, 2 shaders inside a saved state.
    void Draw(int kind, int model, int material) {
        const D3DMATRIX place = Place(model, material);
        const float red = static_cast<float>(material % 5) / 4,
                    green = static_cast<float>(model % 3) / 2;
        if (kind == 2)
            saved->Capture();
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, material % 4 == 3);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
        device->SetRenderState(D3DRS_DESTBLEND, material % 8 == 7 ? D3DBLEND_ONE : D3DBLEND_ZERO);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetSamplerState(0, D3DSAMP_ADDRESSU,
                                model % 2 ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
        device->SetStreamSource(0, vertices[model % 2], 0, sizeof(Vertex));
        device->SetIndices(indices);
        device->SetTexture(0, material % 6 == 5 ? nullptr : textures[material % 3]);
        if (kind == 0) {
            D3DMATERIAL9 m{};
            m.Diffuse = {red, green, 0.5f, 1};
            device->SetVertexShader(nullptr);
            device->SetPixelShader(nullptr);
            device->SetFVF(D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_TEX1);
            device->SetMaterial(&m);
            device->SetTransform(D3DTS_WORLD, &place);
        } else {
            const float tint[4] = {red, green, 0.5f, 1};
            device->SetVertexShader(vs);
            device->SetPixelShader(ps);
            device->SetVertexDeclaration(layout);
            const D3DMATRIX t = {place._11, 0, 0, place._41, 0, place._22, 0, place._42,
                                 0,         0, 1, 0,         0, 0,         0, 1};
            device->SetVertexShaderConstantF(0, &t._11, 4);
            device->SetPixelShaderConstantF(4, tint, 1);
        }
        device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
        if (kind == 2)
            saved->Apply();
    }
    void Begin(IDirect3DSurface9* where) {
        device->SetRenderTarget(0, where);
        device->SetDepthStencilSurface(nullptr);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        D3DLIGHT9 light{};
        light.Type = D3DLIGHT_DIRECTIONAL;
        light.Diffuse = {1, 1, 1, 1};
        light.Direction = {0, 0, 1};
        device->SetLight(0, &light);
        device->LightEnable(0, TRUE);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF102030u, 1, 0);
    }
    std::vector<DWORD> Read() {
        std::vector<DWORD> pixels;
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(target, copy)) &&
            SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            for (int y = 0; y < kSize; ++y) {
                const auto* row = reinterpret_cast<const DWORD*>(
                    static_cast<const char*>(locked.pBits) + y * locked.Pitch);
                pixels.insert(pixels.end(), row, row + kSize);
            }
            copy->UnlockRect();
        }
        Check(pixels.size() == std::size_t(kSize) * kSize, "read back");
        return pixels;
    }
};

double Now() {
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

bool Run(rhi::Backend backend, const std::string& name, int frames) {
    std::string error;
    IDirect3D9* d3d = d3d9rhi::CreateDirect3D9OnRhi(backend, {}, &error);
    if (d3d == nullptr) {
        std::printf("%s unavailable: %s\n", name.c_str(), error.c_str());
        return false;
    }
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr,
                                  nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = pp.BackBufferHeight = 64;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = window;
    pp.Windowed = TRUE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9* device = nullptr;
    d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    Check(device != nullptr, name + ": device");
    if (device != nullptr) {
        Scene scene(device);
        IDirect3DSurface9* back = nullptr;
        device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
        const char* const kinds[] = {"fixed function", "shaders", "shaders, state saved"};
        std::vector<DWORD> pictures[3];
        for (int kind = 0; kind < 3; ++kind) {
            std::vector<double> times;
            for (int f = 0; f < frames; ++f) {
                scene.Begin(scene.target);
                const double start = Now();
                for (int model = 0; model < kModels; ++model)
                    for (int material = 0; material < kMaterials; ++material)
                        scene.Draw(kind, model, material);
                times.push_back(Now() - start);
                device->EndScene();
                device->SetRenderTarget(0, back);
                device->Present(nullptr, nullptr, nullptr, nullptr);
            }
            pictures[kind] = scene.Read();
            std::nth_element(times.begin(), times.begin() + times.size() / 2, times.end());
            unsigned long long hash = 14695981039346656037ull;
            for (const DWORD p : pictures[kind])
                hash = (hash ^ p) * 1099511628211ull;
            std::printf("%s %s: %.2f us per draw (picture %016llx)\n", name.c_str(), kinds[kind],
                        times[times.size() / 2] * 1000 / (kModels * kMaterials), hash);
        }
        Check(pictures[1] == pictures[2], name + ": the same with a saved state");
        // The same picture when the kinds take turns, in another order, with states set
        // twice and textures and buffers made and dropped in between.
        for (int kind = 0; kind < 2; ++kind) {
            scene.Begin(scene.target);
            for (int n = 0; n < kModels * kMaterials; ++n) {
                const int at = (n * 387) % (kModels * kMaterials);
                scene.Draw(1 - kind, at / kMaterials, at % kMaterials);
                IDirect3DTexture9* brief = nullptr;
                if (n % 50 == 0 &&
                    SUCCEEDED(device->CreateTexture(8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                    &brief, nullptr))) {
                    device->SetTexture(0, brief);
                    device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
                    device->SetTexture(0, nullptr);
                    brief->Release();
                }
                const D3DRECT cell{static_cast<LONG>(at % kMaterials) * kSize / kMaterials, 0, 1,
                                   1};
                if (n % 70 == 0) // a clear in the middle uses states of its own
                    device->Clear(1, &cell, D3DCLEAR_TARGET, 0xFF102030u, 1, 0);
                device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
                scene.Draw(kind, at / kMaterials, at % kMaterials);
            }
            // Blended cells were drawn over other colours: draw everything once more.
            device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xFF102030u, 1, 0);
            for (int n = kModels * kMaterials; n-- > 0;)
                scene.Draw(kind, n / kMaterials, n % kMaterials);
            device->EndScene();
            const std::vector<DWORD> again = scene.Read();
            std::size_t different = 0;
            for (std::size_t i = 0; i < again.size(); ++i)
                different += again[i] != pictures[kind][i];
            Check(different == 0, name + " " + kinds[kind] + ": " + std::to_string(different) +
                                      " pixels depend on the draws before");
        }
        if (back != nullptr)
            back->Release();
    }
    if (device != nullptr)
        device->Release();
    d3d->Release();
    DestroyWindow(window);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    int frames = 12;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::strcmp(argv[i], "--frames") == 0)
            frames = (std::max)(1, std::atoi(argv[i + 1]));
    const bool ran11 = Run(rhi::Backend::D3D11, "D3D11", frames);
    const bool ran12 = Run(rhi::Backend::D3D12, "D3D12", frames);
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    if (!ran11 && !ran12)
        return 77;
    std::printf("PASS\n");
    return 0;
}

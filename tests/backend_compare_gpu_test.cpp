// Draws the same scenes with DX9 and with the DX11 / DX12 backends and compares
// the images.  DX9 is the reference: it matches the original program pixel for
// pixel (native_scene_*).
//
//   backend_compare_gpu_test [--output folder] [--model file.pmx|pmd]
//                            [--effect model.fx] [--scene-effect post.fx]
//
// --effect goes to the model, --scene-effect (a post effect such as ray.fx) to an
// accessory, as in MMD.  Effects that change with time draw another picture every
// run; DX9 is run twice for them and what differs there is not held against the others.
//
// Every backend and scene set runs in a process of its own, so a crash or a lost
// device ends only that set.  The folder gets index.html with the images side by
// side and report.json.  Exit 77 without DX9 or without both other backends.
#include <omp.h>

#include "scene_effect_fixture.hpp"
#include "image_compare.hpp"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <map>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"

namespace {

using Microsoft::WRL::ComPtr;
using Path = std::filesystem::path;

const wchar_t* const kBackends[] = {L"dx9", L"dx11", L"dx12"};
constexpr int kAgain = 3; // DX9 a second time
const wchar_t* const kFolders[] = {L"dx9", L"dx11", L"dx12", L"dx9_again"};
enum Set { kFixed, kEffect, kMme, kPost, kGiven };
struct Job {
    Set set;
    const char* name;
    int samples;
};
const Job kJobs[] = {{kFixed, "fixed", 0},        {kEffect, "effect", 0},       {kMme, "mme", 0},
                     {kPost, "post", 0},          {kFixed, "fixed_msaa4", 4},   {kFixed, "fixed_msaa8", 8},
                     {kEffect, "effect_msaa8", 8}, {kMme, "mme_msaa8", 8},      {kPost, "post_msaa8", 8},
                     {kGiven, "given", 0},        {kGiven, "given_msaa8", 8}};

IDirect3D9* CreateRhiDirect3D(rhi::Backend backend) {
    std::string error;
    IDirect3D9* d3d = d3d9rhi::CreateDirect3D9OnRhi(backend, {}, &error);
    if (d3d == nullptr)
        std::printf("unavailable: %s\n", error.c_str());
    return d3d;
}

// ---------------------------------------------------------------------------
// Child process: draws one set with one backend
// ---------------------------------------------------------------------------

struct Recorder {
    Path folder;

    // Raw pixels first, then the name: the parent only sees complete images.
    void Save(const std::string& name, char kind, const std::vector<DWORD>& pixels, UINT size) {
        std::ofstream raw(folder / (name + ".raw"), std::ios::binary);
        raw.write(reinterpret_cast<const char*>(pixels.data()),
                  static_cast<std::streamsize>(pixels.size() * sizeof(DWORD)));
        Check(raw.good(), "write image");
        raw.close();
        std::ofstream list(folder / "images.txt", std::ios::app);
        list << name << ' ' << kind << ' ' << size << '\n';
    }
    void Save(const std::string& name, const Image& image) {
        Save(name, 'c', image.color, kSize);
        Save(name + "_shadow", 'd', image.shadow, kSize);
    }
};

struct View {
    D3DXMATRIX world, camera, projection;
};

// Fits the model into the picture; `side` looks from the upper right.
View MakeView(MMDApp& app, const mdl::ModelRecord& model, bool side) {
    D3DXVECTOR3 center(1, .5f, 0);
    float distance = 5;
    if (model.physicsMode == 2 && model.vertexCount != 0) {
        float low[3] = {1e9f, 1e9f, 1e9f}, high[3] = {-1e9f, -1e9f, -1e9f};
        for (unsigned i = 0; i < model.vertexCount; ++i)
            for (int c = 0; c < 3; ++c) {
                low[c] = std::min(low[c], model.pmxVertices[i].position[c]);
                high[c] = std::max(high[c], model.pmxVertices[i].position[c]);
            }
        center = D3DXVECTOR3((low[0] + high[0]) / 2, (low[1] + high[1]) / 2, 0);
        distance = std::max({high[0] - low[0], high[1] - low[1], 1.0f}) * 2.2f + std::max(0.0f, high[2] - low[2]);
    }
    const D3DXVECTOR3 eye(center.x + (side ? distance * .35f : 0), center.y + (side ? distance * .1f : 0), -distance);
    const D3DXVECTOR3 up(0, 1, 0);
    View view;
    D3DXMatrixIdentity(&view.world);
    D3DXMatrixLookAtLH(&view.camera, &eye, &center, &up);
    D3DXMatrixPerspectiveFovLH(&view.projection, 3.14159265358979323846f / 6, 1, .1f, 1000);
    std::memcpy(app.CameraPosition(), &center, sizeof center);
    app.ViewOffsetX() = eye.x;
    app.ViewOffsetY() = eye.y;
    app.CameraDistance() = eye.z;
    return view;
}

// Fixed-function materials and outlines (MMD without the shader option).
void DrawFixedSet(Fixture& f, mdl::ModelRecord& model, Recorder& out) {
    auto& app = *f.app;
    app.state.selfShadowEnabled = 0;
    f.renderer->standardEffectAvailable = 0;
    for (int side : {0, 1}) {
        View view = MakeView(app, model, side != 0);
        for (float edge : {0.0f, 1.0f}) {
            model.edgeScale = edge;
            UpdateModelVertexBuffers(&app, &model, &view.world._11);
            RenderTarget target(f.device);
            InitRenderStates(&app);
            Hr(f.device->SetTransform(D3DTS_WORLD, &view.world), "world");
            Hr(f.device->SetTransform(D3DTS_VIEW, &view.camera), "view");
            Hr(f.device->SetTransform(D3DTS_PROJECTION, &view.projection), "projection");
            Hr(f.device->SetLight(0, &app.SceneLight()), "light");
            Hr(f.device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW), "cull");
            Hr(f.device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE), "alpha test");
            Hr(f.device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER), "alpha function");
            Hr(f.device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, kBackground, 1, 0), "clear");
            Hr(f.device->BeginScene(), "begin");
            DrawModelMaterials(&app, &model);
            if (edge > 0) {
                Hr(f.device->SetRenderState(D3DRS_LIGHTING, FALSE), "edge lighting");
                Hr(f.device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW), "edge cull");
                Hr(f.device->SetTexture(0, nullptr), "edge texture");
                DrawModelEdgeGeometry(&app, &model, false);
            }
            Hr(f.device->EndScene(), "end");
            out.Save(std::string(side ? "side" : "front") + (edge > 0 ? "_outline" : ""), 'c', target.Pixels(), kSize);
        }
    }
}

void PrepareEffectScene(Fixture& f, mdl::ModelRecord& model) {
    auto& app = *f.app;
    app.CameraMode() = 1;
    app.PlaybackActive() = 1;
    app.ShadowDistance() = .01125f;
    app.SelfShadowMode() = 1;
    app.state.selfShadowEnabled = 1;
    model.shadowEnabled = 1;
    D3DXMATRIX identity;
    D3DXMatrixIdentity(&identity);
    std::memcpy(&app.ViewRotationTransform(), &identity, sizeof identity);
}

// MMD's shaders: self shadow, light directions, ground shadow, accessories.
void DrawEffectSet(Fixture& f, mdl::ModelRecord& model, Recorder& out) {
    auto& app = *f.app;
    PrepareEffectScene(f, model);
    CompositeScene composite(f);
    const float alpha = model.materials[0].diffuse[3];
    for (int shader : {3, 2}) {
        StandardEffect effect(*f.renderer, f.device, shader);
        for (int scenario = 1; scenario <= 6; ++scenario) {
            View view = MakeView(app, model, scenario == 6);
            UpdateModelVertexBuffers(&app, &model, &view.world._11);
            app.SelfShadowMode() = scenario == 1 || scenario == 3 ? 1 : 2;
            app.ResetSceneLight();
            if (scenario == 3 || scenario == 4) {
                const D3DVECTOR direction{1, -1, scenario == 3 ? -20.0f : 20.0f};
                app.SceneLight().Direction = direction;
                std::memcpy(app.LightDirection(), &direction, sizeof direction);
            }
            const bool combined = scenario >= 5;
            app.GroundGridEnabled() = app.GroundShadowEnabled() = combined;
            for (int i = 0; i < 2; ++i)
                app.AccessorySlot(i)->visible = combined;
            model.materials[0].diffuse[3] = scenario == 5 ? alpha * .6f : alpha;
            static const char* const names[] = {"",           "shadow1",     "shadow2", "light_front",
                                                "light_back", "translucent", "composite"};
            const std::string name = "sm" + std::to_string(shader) + "_" + names[scenario];
            out.Save(name, Draw(f, effect, view.camera, view.projection, view.world, {}, name));
        }
    }
    model.materials[0].diffuse[3] = alpha;
}

// Post effects in the usual MME form: the scene goes to a texture, passes over
// the whole screen follow.  Every texture has its own depth buffer: with
// multisampling DX9 draws nothing into a texture beside the screen's depth buffer.
// The loops are written out: d3dx9_32 (x86) does not unroll them and refuses tex2D inside.
Path WritePostEffect(Fixture& f, bool mipmaps) {
    const Path path = f.directory / (mipmaps ? "post_mips.fx" : "post_blur.fx");
    std::ofstream file(path);
    file << R"FX(
float Script : STANDARDSGLOBAL <
 string ScriptOutput="color"; string ScriptClass="scene"; string ScriptOrder="postprocess";
> = 0.8;
float2 ViewportSize : VIEWPORTPIXELSIZE;
static float2 TexelHalf = float2(0.5,0.5)/ViewportSize;
float4 ClearColor = {0.69,0.72,0.75,0};
float ClearDepth = 1;
texture2D DepthMap : RENDERDEPTHSTENCILTARGET < float2 ViewPortRatio={1,1}; string Format="D24S8"; >;
texture2D BlurDepth : RENDERDEPTHSTENCILTARGET < float2 ViewPortRatio={0.5,0.5}; string Format="D24S8"; >;
)FX";
    file << "texture2D Scene : RENDERCOLORTARGET < float2 ViewPortRatio={1,1}; int MipLevels=" << (mipmaps ? 0 : 1)
         << "; string Format=\"A16B16G16R16F\"; >;\n";
    file << R"FX(
sampler2D SceneSampler = sampler_state { texture=<Scene>;
 MinFilter=LINEAR; MagFilter=LINEAR; MipFilter=LINEAR; AddressU=CLAMP; AddressV=CLAMP; };
texture2D Blur : RENDERCOLORTARGET < float2 ViewPortRatio={0.5,0.5}; int MipLevels=1; string Format="A8R8G8B8"; >;
sampler2D BlurSampler = sampler_state { texture=<Blur>;
 MinFilter=LINEAR; MagFilter=LINEAR; MipFilter=NONE; AddressU=CLAMP; AddressV=CLAMP; };
struct VsOut { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VsOut VS(float4 pos : POSITION, float2 uv : TEXCOORD0) { VsOut o; o.pos=pos; o.uv=uv+TexelHalf; return o; }
VsOut HalfVS(float4 pos : POSITION, float2 uv : TEXCOORD0) { VsOut o; o.pos=pos; o.uv=uv+TexelHalf*2; return o; }
float4 BlurPS(float2 uv : TEXCOORD0) : COLOR {
 float4 c=0;
)FX";
    for (int i = -4; i <= 4; ++i)
        file << " c+=tex2D(SceneSampler,uv+float2(" << i * 2 << ",0)/ViewportSize)/9;\n";
    file << R"FX(
 return c;
}
float4 FinalPS(float2 uv : TEXCOORD0) : COLOR {
 float4 c=tex2D(SceneSampler,uv);
)FX";
    if (mipmaps) {
        file << " c.rgb=lerp(c.rgb,tex2Dlod(SceneSampler,float4(uv,0,3)).rgb,0.5);\n";
    } else {
        file << " float4 b=0;\n";
        for (int i = -4; i <= 4; ++i)
            file << " b+=tex2D(BlurSampler,uv+float2(0," << i * 2 << ")/ViewportSize)/9;\n";
        file << " c.rgb=lerp(c.rgb,b.rgb,0.5);\n";
    }
    file << R"FX(
 return float4(c.rgb*(1-0.4*uv.y*uv.x),1);
}
technique Post < string Script =
 "RenderColorTarget0=Scene; RenderDepthStencilTarget=DepthMap;"
 "ClearSetColor=ClearColor; ClearSetDepth=ClearDepth; Clear=Color; Clear=Depth; ScriptExternal=Color;"
 "RenderColorTarget0=Blur; RenderDepthStencilTarget=BlurDepth; Pass=BlurX;"
 "RenderColorTarget0=; RenderDepthStencilTarget=; Pass=Final;";
> {
 pass BlurX < string Script="Draw=Buffer;"; > { AlphaBlendEnable=FALSE; AlphaTestEnable=FALSE; ZEnable=FALSE;
  VertexShader=compile vs_3_0 HalfVS(); PixelShader=compile ps_3_0 BlurPS(); }
 pass Final < string Script="Draw=Buffer;"; > { AlphaBlendEnable=FALSE; AlphaTestEnable=FALSE; ZEnable=FALSE;
  VertexShader=compile vs_3_0 VS(); PixelShader=compile ps_3_0 FinalPS(); }
}
)FX";
    file.close();
    Check(file.good(), "write post effect");
    return path;
}

// Scenes through MMEffect.
//   mme    nothing assigned, an off-screen target
//   post   the two post effects above
//   given  the effects from the command line
void DrawMmeSet(Fixture& f, mdl::ModelRecord& model, Set set, const Path& modelEffect, const Path& sceneEffect,
                Recorder& out) {
    auto& app = *f.app;
    PrepareEffectScene(f, model);
    CompositeScene composite(f);
    if (set == kGiven)
        app.AccessorySlot(1)->visible = 0;
    StandardEffect effect(*f.renderer, f.device, 3);
    View view = MakeView(app, model, false);
    UpdateModelVertexBuffers(&app, &model, &view.world._11);
    EnableWindow(GetDlgItem(f.window, panel::kCurrentFrameEdit), FALSE);
    MmeHostInitializeRuntime(GetModuleHandleW(nullptr));
    mikudancestudio::mme::OnDeviceCreated(&app, f.window);
    struct HostLifetime {
        MMDApp& app;
        ~HostLifetime() {
            mikudancestudio::mme::OnDeviceDestroyed(&app);
            MmeHostShutdownRuntime();
        }
    } host{app};
    const auto draw = [&](const std::string& name) {
        return Draw(f, effect, view.camera, view.projection, view.world, {}, name);
    };
    const auto modelId = reinterpret_cast<std::uintptr_t>(&model);
    const auto accessoryId = reinterpret_cast<std::uintptr_t>(app.AccessorySlot(0));
    const auto assign = [](std::uintptr_t id, const Path& path) {
        Check(::mme::MmeAssignEffect(id, -1, path.string()), "assign effect");
        auto* entry = ::mme::MmeGetContext()->findModel(id);
        auto* binding = entry ? ::mme::MmeActiveModelBinding(entry) : nullptr;
        if (binding == nullptr || !binding->sas || ::mme::SasHadErrors(binding->sas)) {
            if (binding != nullptr && binding->sas)
                std::printf("%s\n", ::mme::SasGetLog(binding->sas));
            Check(false, "the effect loads without errors");
        }
    };
    const Image plain = draw("unassigned"); // also registers the objects
    Check(MmeHostEffectsActive() != 0, "MME host initialized");
    if (set == kMme) {
        out.Save("unassigned", plain);
        AssignOffscreenEffect(f);
        out.Save("offscreen", draw("offscreen"));
        out.Save("offscreen_target", 'o', CheckOffscreen(f), 64);
    } else if (set == kPost) {
        for (const bool mipmaps : {false, true}) {
            assign(accessoryId, WritePostEffect(f, mipmaps));
            const std::string name = mipmaps ? "mipmaps" : "blur";
            const Image image = draw(name);
            Check(image.color != plain.color, "the post effect changes the picture");
            out.Save(name, image);
        }
    } else {
        if (!modelEffect.empty())
            assign(modelId, modelEffect);
        if (!sceneEffect.empty())
            assign(accessoryId, sceneEffect);
        for (int frame = 0; frame < 3; ++frame) // effects that use the previous frame
            draw("warm-up");
        out.Save("effects", draw("effects"));
    }
}

int RunChild(int backend, Set set, int samples, const std::wstring& modelName, const Path& modelEffect,
             const Path& sceneEffect, const Path& folder) {
    omp_set_dynamic(0);
    omp_set_num_threads(4);
    if (backend == 1)
        createDirect3D9 = [] { return CreateRhiDirect3D(rhi::Backend::D3D11); };
    else if (backend == 2)
        createDirect3D9 = [] { return CreateRhiDirect3D(rhi::Backend::D3D12); };
    const HHOOK hook = SetWindowsHookExW(WH_CBT, CloseUnexpectedDialog, nullptr, GetCurrentThreadId());
    struct HookLifetime {
        HHOOK hook;
        ~HookLifetime() { UnhookWindowsHookEx(hook); }
    } hookLifetime{hook};
    Fixture f(false, D3DCREATE_HARDWARE_VERTEXPROCESSING);
    if (!f.ready)
        return 77;
    D3DCAPS9 caps{};
    Hr(f.device->GetDeviceCaps(&caps), "device caps");
    if (caps.DeviceType != D3DDEVTYPE_HAL || (caps.PixelShaderVersion >> 8 & 255) < 3)
        return 77;
    Check((d3d9rhi::GetRhiDevice(f.device) != nullptr) == (backend == 1 || backend == 2),
          "the requested backend is used");
    if (samples > 1) {
        const auto type = static_cast<D3DMULTISAMPLE_TYPE>(samples);
        for (const D3DFORMAT format : {D3DFMT_A8R8G8B8, D3DFMT_D24S8})
            if (FAILED(f.d3d->CheckDeviceMultiSampleType(0, D3DDEVTYPE_HAL, format, TRUE, type, nullptr)))
                return 78;
        renderSamples = static_cast<unsigned>(samples);
    }
    D3DADAPTER_IDENTIFIER9 adapter{};
    Hr(f.d3d->GetAdapterIdentifier(0, 0, &adapter), "adapter");
    const rhi::Device* native = d3d9rhi::GetRhiDevice(f.device);
    std::ofstream(folder / "gpu.txt") << (native != nullptr ? native->Description() : adapter.Description);

    Path path = modelName;
    if (modelName == L"pmd") {
        path = f.directory / L"model.pmd";
        WriteModel(path);
    } else if (modelName == L"pmx") {
        path = f.directory / L"model.pmx";
        WriteComplexModel(path, false, true); // SDEF, UV and material morphs, sphere maps
    }
    auto& model = f.LoadModelFile(path, 0, 1);
    SharedToons toons(f);
    auto& app = *f.app;
    app.ResetSceneLight();
    app.CameraFov() = 30;
    app.GroundGridEnabled() = app.GroundShadowEnabled() = 0;
    f.renderer->maxAnisotropy = caps.MaxAnisotropy;
    app.SetSelectedModelSlot(0);
    SeekModelFrame(model, 0, 0);
    ModelApplyMorphs(&model);
    SetPhysicsMode(&model, 0, app.ModelSlots(), 0);
    SetPhysicsMode(&model, 1, app.ModelSlots(), 0);
    Recorder recorder{folder};
    if (set == kFixed)
        DrawFixedSet(f, model, recorder);
    else if (set == kEffect)
        DrawEffectSet(f, model, recorder);
    else
        DrawMmeSet(f, model, set, modelEffect, sceneEffect, recorder);
    Check(dialogs == 0, "unexpected dialog");
    return 0;
}

// ---------------------------------------------------------------------------
// Parent process: starts the children, compares, writes the report
// ---------------------------------------------------------------------------

DWORD Start(const std::wstring& arguments) {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(exe) + L"\" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    std::fflush(stdout);
    if (!CreateProcessW(exe, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process))
        return GetLastError() | 0x10000;
    DWORD code = 1;
    if (WaitForSingleObject(process.hProcess, 900000) == WAIT_TIMEOUT)
        TerminateProcess(process.hProcess, 258);
    WaitForSingleObject(process.hProcess, 10000);
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

void WritePng(IWICImagingFactory* factory, const Path& path, std::vector<std::uint32_t> pixels, UINT size) {
    for (auto& pixel : pixels)
        pixel |= 0xFF000000;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    Hr(factory->CreateStream(&stream), "PNG stream");
    Hr(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "PNG file");
    Hr(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "PNG encoder");
    Hr(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "PNG encoder start");
    Hr(encoder->CreateNewFrame(&frame, nullptr), "PNG frame");
    Hr(frame->Initialize(nullptr), "PNG frame start");
    Hr(frame->SetSize(size, size), "PNG size");
    Hr(frame->SetPixelFormat(&format), "PNG format");
    Hr(frame->WritePixels(size, size * 4, size * size * 4, reinterpret_cast<BYTE*>(pixels.data())), "PNG pixels");
    Hr(frame->Commit(), "PNG frame end");
    Hr(encoder->Commit(), "PNG end");
}

struct RawImage {
    char kind = 'c'; // c colour on the scene background, o off-screen colour, d depth
    UINT size = 0;
    std::vector<std::uint32_t> bits;

    std::vector<float> Depth() const {
        std::vector<float> depth(bits.size());
        std::memcpy(depth.data(), bits.data(), bits.size() * sizeof(float));
        return depth;
    }
    std::vector<std::uint32_t> Visible() const {
        if (kind != 'd')
            return bits;
        std::vector<std::uint32_t> grey;
        for (float value : Depth())
            grey.push_back(static_cast<std::uint32_t>(std::clamp(value, 0.0f, 1.0f) * 255) * 0x010101);
        return grey;
    }
};

std::map<std::string, RawImage> ReadImages(const Path& folder) {
    std::map<std::string, RawImage> images;
    std::ifstream list(folder / "images.txt");
    std::string name;
    RawImage image;
    while (list >> name >> image.kind >> image.size) {
        image.bits.resize(static_cast<std::size_t>(image.size) * image.size);
        std::ifstream raw(folder / (name + ".raw"), std::ios::binary);
        raw.read(reinterpret_cast<char*>(image.bits.data()), static_cast<std::streamsize>(image.bits.size() * 4));
        Check(raw.gcount() == static_cast<std::streamsize>(image.bits.size() * 4), "read image");
        images[name] = image;
    }
    return images;
}

std::string ReadLine(const Path& path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return line;
}

int RunParent(const std::wstring& model, const std::wstring& modelEffect, const std::wstring& sceneEffect,
              const Path& output) {
    std::filesystem::create_directories(output);
    ComPtr<IWICImagingFactory> factory;
    Hr(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                        reinterpret_cast<void**>(factory.GetAddressOf())),
       "image encoder");
    std::vector<std::wstring> models = {L"pmd", L"pmx"};
    if (!model.empty())
        models.push_back(model);

    std::ofstream html(output / "index.html"), json(output / "report.json");
    html << "<!doctype html><meta charset=utf-8><title>DX9 / DX11 / DX12</title><style>body{font:14px sans-serif}"
            "td{vertical-align:top;padding:4px}img{width:256px;image-rendering:pixelated}.bad{color:#c00;font-weight:bold}"
            "</style><p>Differences are shown 16 times brighter. off = a channel differs by more than 8, "
            "unmatched = the colour is not beside it either. With multisampling (msaa) off = more than 64."
            "<table>\n";
    json << "[";
    unsigned compared = 0, failed = 0;
    bool available[3] = {true, true, true}, first = true;
    std::string gpu[3];
    for (std::size_t m = 0; m < models.size(); ++m) {
        const std::string modelLabel = m < 2 ? (m == 0 ? "pmd" : "pmx") : "model";
        for (const Job& job : kJobs) {
            const bool given = job.set == kGiven;
            if (given && ((modelEffect.empty() && sceneEffect.empty()) || m + 1 != models.size()))
                continue;
            const std::string group = modelLabel + "_" + job.name;
            std::map<std::string, RawImage> images[4];
            bool unsupported = false;
            for (int backend = 0; backend < (given ? 4 : 3) && !unsupported; ++backend) {
                if (backend != kAgain && !available[backend])
                    continue;
                const Path folder = output / group / kFolders[backend];
                std::error_code ignored;
                std::filesystem::remove_all(folder, ignored);
                std::filesystem::create_directories(folder);
                std::printf("== %s %ls\n", group.c_str(), kFolders[backend]);
                const DWORD code =
                    Start(L"--child " + std::to_wstring(backend) + L" " + std::to_wstring(job.set) + L" " +
                          std::to_wstring(job.samples) + L" \"" + models[m] + L"\" \"" +
                          (modelEffect.empty() ? L"-" : modelEffect) + L"\" \"" +
                          (sceneEffect.empty() ? L"-" : sceneEffect) + L"\" \"" + folder.wstring() + L"\"");
                if (code == 78) {
                    unsupported = true;
                    std::printf("%ls has no %dx multisampling, skipped\n", kFolders[backend], job.samples);
                    continue;
                }
                if (code == 77) {
                    available[backend] = false;
                    std::printf("%ls is not available\n", kBackends[backend]);
                    if (backend == 0)
                        return 77;
                    continue;
                }
                if (code != 0) {
                    ++failed;
                    std::printf("FAIL: %s with %ls ended with %08lX\n", group.c_str(), kFolders[backend],
                                static_cast<unsigned long>(code));
                    html << "<tr><td class=bad colspan=6>" << group << ": " << Path(kFolders[backend]).string()
                         << " did not finish (see the test output)\n";
                }
                images[backend] = ReadImages(folder);
                if (backend != kAgain)
                    gpu[backend] = ReadLine(folder / "gpu.txt");
            }
            if (unsupported)
                images[0].clear();
            for (const auto& item : images[0]) {
                const std::string& name = item.first;
                const RawImage& reference = item.second;
                const Path folder = output / group;
                const auto referencePixels = reference.Visible();
                WritePng(factory.Get(), folder / (name + "_dx9.png"), referencePixels, reference.size);
                html << "<tr><td>" << group << "<br>" << name << "<td>DX9<br><img src=\"" << group << "/" << name
                     << "_dx9.png\">";
                bool varies = false; // DX9 does not repeat its own picture
                for (int backend : {kAgain, 1, 2}) {
                    const auto found = images[backend].find(name);
                    if (found == images[backend].end() || found->second.size != reference.size)
                        continue; // the failed child was counted above
                    const RawImage& image = found->second;
                    const int size = static_cast<int>(reference.size);
                    // An off-screen target has no background to leave out: compare all of it.
                    const ImageStats stats =
                        reference.kind == 'd'
                            ? CompareDepth(reference.Depth(), image.Depth(), size, size)
                            : CompareColor(reference.bits, image.bits, size, size,
                                           reference.kind == 'o' ? 0x00010203 : kBackground,
                                           job.samples > 1 ? 64 : 8);
                    const bool passed = stats.Passed(job.samples > 1);
                    const std::string label = Path(kFolders[backend]).string();
                    if (backend == kAgain) {
                        varies = !passed;
                    } else {
                        ++compared;
                        failed += !passed && !varies;
                    }
                    std::printf("%s %s %s %s: drawn=%zu different=%zu off=%zu unmatched=%zu max=%u mean=%.4f\n",
                                passed ? "ok  " : varies ? "VARY" : "FAIL", label.c_str(), group.c_str(), name.c_str(), stats.drawn,
                                stats.different, stats.visible, stats.unmatched, stats.maximum, stats.mean);
                    const auto pixels = image.Visible();
                    std::vector<std::uint32_t> difference(pixels.size());
                    if (varies && backend == kAgain)
                        std::printf("     this effect changes with time; compare the pictures by eye\n");
                    for (std::size_t i = 0; i < pixels.size(); ++i)
                        for (int shift = 0; shift < 24; shift += 8)
                            difference[i] |= static_cast<std::uint32_t>(std::min(
                                                 255, ChannelDifference(referencePixels[i], pixels[i], shift) * 16))
                                             << shift;
                    WritePng(factory.Get(), folder / (name + "_" + label + ".png"), pixels, image.size);
                    WritePng(factory.Get(), folder / (name + "_" + label + "_diff.png"), difference, image.size);
                    html << "<td" << (passed ? "" : " class=bad") << ">" << label << ": off " << stats.visible
                         << ", unmatched " << stats.unmatched << " / " << stats.drawn << "<br><img src=\"" << group
                         << "/" << name << "_" << label << ".png\"><td>difference<br><img src=\"" << group << "/"
                         << name << "_" << label << "_diff.png\">";
                    json << (first ? "\n" : ",\n") << "{\"backend\":\"" << label << "\",\"scene\":\"" << group << "/"
                         << name << "\",\"passed\":" << (passed ? "true" : "false") << ",\"drawn\":" << stats.drawn
                         << ",\"different\":" << stats.different << ",\"off\":" << stats.visible
                         << ",\"unmatched\":" << stats.unmatched << ",\"max\":" << stats.maximum
                         << ",\"mean\":" << stats.mean << "}";
                    first = false;
                }
                html << "\n";
            }
            for (const wchar_t* folder : kFolders) { // the pictures replace the raw files
                std::error_code ignored;
                std::filesystem::remove_all(output / group / folder, ignored);
            }
        }
    }
    json << "\n]\n";
    html << "</table>\n";
    for (int backend = 0; backend < 3; ++backend)
        std::printf("%ls: %s\n", kBackends[backend], available[backend] ? gpu[backend].c_str() : "not available");
    std::printf("%u images compared, %u failures\n%ls\n", compared, failed, (output / "index.html").c_str());
    if (!available[1] && !available[2])
        return 77;
    return failed == 0 && compared != 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    int result = 1;
    try {
        if (argc == 9 && std::wstring(argv[1]) == L"--child") {
            const auto optional = [](const wchar_t* path) { return std::wstring(path) == L"-" ? Path() : Path(path); };
            result = RunChild(_wtoi(argv[2]), static_cast<Set>(_wtoi(argv[3])), _wtoi(argv[4]), argv[5],
                              optional(argv[6]), optional(argv[7]), argv[8]);
        } else {
            std::wstring model, modelEffect, sceneEffect;
            Path output = L"backend-compare";
            Check(argc % 2 == 1, "expected --output/--model/--effect/--scene-effect with a path each");
            for (int i = 1; i + 1 < argc; i += 2) {
                const std::wstring option(argv[i]);
                const Path path = std::filesystem::absolute(argv[i + 1]);
                if (option == L"--output")
                    output = path;
                else if (option == L"--model")
                    model = path.wstring();
                else if (option == L"--effect")
                    modelEffect = path.wstring();
                else if (option == L"--scene-effect")
                    sceneEffect = path.wstring();
                else
                    Check(false, "unknown option");
            }
            Hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM");
            result = RunParent(model, modelEffect, sceneEffect, std::filesystem::absolute(output));
            CoUninitialize();
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "backend comparison: %s\n", error.what());
    }
    return result;
}

// MikuDanceStudio extension, for plug-ins: what an effect contains, and the
// pixels of its textures.
#include "mme_host_api.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <wrl/client.h>

#include "mmeffect/effect_engine.h"
#include "mmeffect/emm_manager.h"
#include "mmeffect/material_bind.h"
#include "mmeffect/mme_context.h"
#include "mmeffect/mme_util.h"
#include "mmeffect/model_data.h"
#include "mmeffect/sas_exec.h"
#include "mmeffect/texture_value.h"

namespace {

using Microsoft::WRL::ComPtr;

// A small JSON writer.  Texts are converted first: a backslash can be the
// second byte of a character in the system code page.
class Json {
public:
    std::wstring text;

    Json& key(const wchar_t* name) {
        comma();
        text += L'"';
        text += name;
        text += L"\":";
        fresh_ = true;
        return *this;
    }
    void open(wchar_t bracket) {
        comma();
        text += bracket;
        fresh_ = true;
    }
    void close(wchar_t bracket) {
        text += bracket;
        fresh_ = false;
    }
    void value(const std::string& narrow) {
        comma();
        text += L'"';
        for (const wchar_t c : mme::MmeAnsiToWide(narrow.c_str())) {
            if (c == L'"' || c == L'\\') {
                text += L'\\';
                text += c;
            } else if (c < 0x20) {
                wchar_t code[8];
                swprintf_s(code, L"\\u%04x", static_cast<unsigned>(c));
                text += code;
            } else {
                text += c;
            }
        }
        text += L'"';
    }
    void value(const char* narrow) { value(std::string(narrow != nullptr ? narrow : "")); }
    void value(bool on) {
        comma();
        text += on ? L"true" : L"false";
    }
    void value(int number) {
        comma();
        text += std::to_wstring(number);
    }
    void value(float number) {
        comma();
        wchar_t digits[40];
        swprintf_s(digits, L"%.7g", static_cast<double>(number));
        text += std::isfinite(number) ? digits : L"null";
    }

private:
    void comma() {
        if (!fresh_)
            text += L',';
        fresh_ = false;
    }
    bool fresh_ = true;
};

// Bytes per pixel of the formats that DecodeTextureValues() knows; 0 for others.
UINT PixelSize(D3DFORMAT format)
{
    switch (format) {
    case D3DFMT_R3G3B2: case D3DFMT_A8: return 1;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4:
    case D3DFMT_X4R4G4B4: case D3DFMT_R16F: return 2;
    case D3DFMT_R8G8B8: return 3;
    case D3DFMT_A8R8G8B8: case D3DFMT_X8R8G8B8: case D3DFMT_A8B8G8R8: case D3DFMT_X8B8G8R8:
    case D3DFMT_A2B10G10R10: case D3DFMT_A2R10G10B10: case D3DFMT_G16R16: case D3DFMT_G16R16F:
    case D3DFMT_R32F: return 4;
    case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: return 8;
    case D3DFMT_A32B32G32R32F: return 16;
    default: return 0;
    }
}

std::string FormatName(D3DFORMAT format)
{
    static const struct { D3DFORMAT format; const char* name; } names[] = {
        {D3DFMT_R8G8B8, "R8G8B8"}, {D3DFMT_A8R8G8B8, "A8R8G8B8"}, {D3DFMT_X8R8G8B8, "X8R8G8B8"},
        {D3DFMT_A8B8G8R8, "A8B8G8R8"}, {D3DFMT_X8B8G8R8, "X8B8G8R8"}, {D3DFMT_R5G6B5, "R5G6B5"},
        {D3DFMT_A8, "A8"}, {D3DFMT_L8, "L8"}, {D3DFMT_A8L8, "A8L8"}, {D3DFMT_L16, "L16"},
        {D3DFMT_A2B10G10R10, "A2B10G10R10"}, {D3DFMT_A2R10G10B10, "A2R10G10B10"},
        {D3DFMT_G16R16, "G16R16"}, {D3DFMT_A16B16G16R16, "A16B16G16R16"}, {D3DFMT_R16F, "R16F"},
        {D3DFMT_G16R16F, "G16R16F"}, {D3DFMT_A16B16G16R16F, "A16B16G16R16F"}, {D3DFMT_R32F, "R32F"},
        {D3DFMT_G32R32F, "G32R32F"}, {D3DFMT_A32B32G32R32F, "A32B32G32R32F"},
        {D3DFMT_DXT1, "DXT1"}, {D3DFMT_DXT2, "DXT2"}, {D3DFMT_DXT3, "DXT3"}, {D3DFMT_DXT4, "DXT4"},
        {D3DFMT_DXT5, "DXT5"}, {D3DFMT_D24S8, "D24S8"}, {D3DFMT_D16, "D16"}};
    for (const auto& entry : names)
        if (entry.format == format)
            return entry.name;
    return "format " + std::to_string(static_cast<unsigned>(format));
}

HRESULT TextureSurface(IDirect3DBaseTexture9* base, int level, int face, IDirect3DSurface9** surface)
{
    if (base == nullptr || level < 0 || static_cast<DWORD>(level) >= base->GetLevelCount() || face < 0 || face > 5)
        return E_INVALIDARG;
    if (base->GetType() == D3DRTYPE_TEXTURE)
        return static_cast<IDirect3DTexture9*>(base)->GetSurfaceLevel(static_cast<UINT>(level), surface);
    if (base->GetType() == D3DRTYPE_CUBETEXTURE)
        return static_cast<IDirect3DCubeTexture9*>(base)->GetCubeMapSurface(
            static_cast<D3DCUBEMAP_FACES>(face), static_cast<UINT>(level), surface);
    return E_NOTIMPL;
}

// Render targets belong to the assignment; everything else is set as a parameter.
ComPtr<IDirect3DBaseTexture9> TextureOf(ID3DXEffect* effect, const mme::SasEffect* sas, const char* name)
{
    ComPtr<IDirect3DBaseTexture9> texture;
    if (sas != nullptr)
        for (const auto& resource : sas->resources)
            if (resource.name == name) {
                if (resource.semanticId == mme::kSasRenderDepthStencilTarget)
                    return nullptr; // the parameter holds a placeholder, not the depth buffer
                if (resource.texture != nullptr)
                    texture = resource.texture.get();
            }
    if (!texture)
        if (const D3DXHANDLE handle = effect->GetParameterByName(nullptr, name))
            effect->GetTexture(handle, &texture);
    return texture;
}

void WriteTexture(Json& json, IDirect3DBaseTexture9* texture)
{
    json.open(L'{');
    ComPtr<IDirect3DSurface9> surface;
    D3DSURFACE_DESC desc{};
    if (SUCCEEDED(TextureSurface(texture, 0, 0, &surface)) && SUCCEEDED(surface->GetDesc(&desc))) {
        json.key(L"width").value(static_cast<int>(desc.Width));
        json.key(L"height").value(static_cast<int>(desc.Height));
        json.key(L"format").value(FormatName(desc.Format));
        json.key(L"levels").value(static_cast<int>(texture->GetLevelCount()));
        json.key(L"render_target").value((desc.Usage & D3DUSAGE_RENDERTARGET) != 0);
        if (texture->GetType() == D3DRTYPE_CUBETEXTURE)
            json.key(L"cube").value(true);
    } else {
        json.key(L"volume").value(true);
    }
    json.close(L'}');
}

const char* TypeName(const D3DXPARAMETER_DESC& desc)
{
    switch (desc.Type) {
    case D3DXPT_BOOL: return "bool";
    case D3DXPT_INT: return "int";
    case D3DXPT_FLOAT: return "float";
    case D3DXPT_STRING: return "string";
    case D3DXPT_TEXTURE: case D3DXPT_TEXTURE1D: case D3DXPT_TEXTURE2D: case D3DXPT_TEXTURE3D:
    case D3DXPT_TEXTURECUBE: return "texture";
    case D3DXPT_SAMPLER: case D3DXPT_SAMPLER1D: case D3DXPT_SAMPLER2D: case D3DXPT_SAMPLER3D:
    case D3DXPT_SAMPLERCUBE: return "sampler";
    default: return "other";
    }
}

void WriteParameter(Json& json, ID3DXEffect* effect, const mme::SasEffect* sas, D3DXHANDLE handle)
{
    D3DXPARAMETER_DESC desc{};
    if (FAILED(effect->GetParameterDesc(handle, &desc)) || desc.Name == nullptr)
        return;
    const std::string type = TypeName(desc);
    if (type == "sampler" || type == "other")
        return;
    json.open(L'{');
    json.key(L"name").value(desc.Name);
    const bool numbers = desc.Class <= D3DXPC_MATRIX_COLUMNS;
    std::string full = type;
    if (numbers && desc.Class >= D3DXPC_MATRIX_ROWS)
        full += std::to_string(desc.Rows) + "x" + std::to_string(desc.Columns);
    else if (numbers && desc.Columns > 1)
        full += std::to_string(desc.Columns);
    if (desc.Elements > 0)
        full += "[" + std::to_string(desc.Elements) + "]";
    json.key(L"type").value(full);
    if (desc.Semantic != nullptr && desc.Semantic[0] != '\0')
        json.key(L"semantic").value(desc.Semantic);
    if (numbers) {
        constexpr UINT kMost = 64;
        float values[kMost] = {};
        const UINT count = desc.Rows * desc.Columns * (std::max)(1u, desc.Elements);
        const UINT shown = (std::min)(count, kMost);
        if (shown > 0 && SUCCEEDED(effect->GetFloatArray(handle, values, shown))) {
            json.key(L"value");
            if (count > 1)
                json.open(L'[');
            for (UINT i = 0; i < shown; ++i)
                json.value(values[i]);
            if (count > 1)
                json.close(L']');
            if (shown < count)
                json.key(L"value_cut").value(true);
        }
    } else if (type == "string") {
        const char* text = nullptr;
        if (SUCCEEDED(effect->GetString(handle, &text)))
            json.key(L"value").value(text);
    } else if (const auto texture = TextureOf(effect, sas, desc.Name)) {
        json.key(L"texture");
        WriteTexture(json, texture.Get());
    }
    if (sas != nullptr)
        for (const auto& control : sas->controls)
            if (control.param == handle) {
                json.key(L"control_object").value(control.objectName);
                json.key(L"item").value(control.itemName);
            }
    json.close(L'}');
}

const char* MmdPassName(int pass)
{
    switch (pass) {
    case mme::kSasPassObject: return "object";
    case mme::kSasPassObjectSS: return "object_ss";
    case mme::kSasPassZplot: return "zplot";
    case mme::kSasPassEdge: return "edge";
    case mme::kSasPassShadow: return "shadow";
    default: return "other";
    }
}

std::wstring Describe(ID3DXEffect* effect, const mme::SasEffect* sas, const std::string& path)
{
    Json json;
    json.open(L'{');
    json.key(L"path").value(path);
    if (sas != nullptr) {
        json.key(L"order").value(sas->scriptOrder == mme::kSasOrderStandard      ? "standard"
                                 : sas->scriptOrder == mme::kSasOrderPostprocess ? "postprocess"
                                                                                 : "preprocess");
        json.key(L"script_failed").value(sas->runFailed);
    }
    D3DXTECHNIQUE_DESC current{};
    if (const D3DXHANDLE handle = effect->GetCurrentTechnique())
        if (SUCCEEDED(effect->GetTechniqueDesc(handle, &current)))
            json.key(L"last_technique").value(current.Name);
    json.key(L"techniques").open(L'[');
    if (sas != nullptr)
        for (const auto& technique : sas->techniques) {
            json.open(L'{');
            json.key(L"name").value(technique.name);
            json.key(L"mmd_pass").value(MmdPassName(technique.mmdPass));
            const auto flag = [&json](const wchar_t* name, signed char value) {
                if (value >= 0)
                    json.key(name).value(value != 0);
            };
            flag(L"use_texture", technique.useTexture);
            flag(L"use_spheremap", technique.useSpheremap);
            flag(L"use_toon", technique.useToon);
            if (!technique.allSubsets) { // ranges first -> last
                json.key(L"subsets").open(L'[');
                for (const auto& range : technique.subsets) {
                    json.open(L'[');
                    json.value(range.first);
                    json.value(range.second);
                    json.close(L']');
                }
                json.close(L']');
            }
            json.key(L"usable").value(technique.hardwareOk && technique.shaderMixOk && technique.shaderCapsOk);
            json.key(L"passes").open(L'[');
            for (const auto& pass : technique.passes)
                json.value(pass.name);
            json.close(L']');
            json.close(L'}');
        }
    json.close(L']');
    json.key(L"parameters").open(L'[');
    D3DXEFFECT_DESC desc{};
    if (SUCCEEDED(effect->GetDesc(&desc)))
        for (UINT i = 0; i < desc.Parameters; ++i)
            if (const D3DXHANDLE handle = effect->GetParameter(nullptr, i))
                WriteParameter(json, effect, sas, handle);
    json.close(L']');
    json.close(L'}');
    return json.text;
}

int CopyOut(const std::wstring& text, wchar_t* out, int capacity)
{
    if (out != nullptr && capacity > 0)
        wcsncpy_s(out, static_cast<size_t>(capacity), text.c_str(), _TRUNCATE);
    return static_cast<int>((std::min<size_t>)(text.size(), 0x7FFFFFFE));
}

// The assignment that is used for this row of the dialog's tab.
const mme::MaterialBinding* BindingOf(int tab, unsigned long long id, int material)
{
    const auto* const context = mme::MmeGetContext();
    mme::ModelData* const model = context ? context->findModel(id) : nullptr;
    if (model == nullptr || tab < 0)
        return nullptr;
    unsigned turn = 0;
    if (tab > 0) {
        int index = 0;
        for (const auto& pass : context->renderPassList)
            if (pass.offscreen && ++index == tab)
                turn = pass.turnId;
        if (turn == 0)
            return nullptr;
    }
    const auto* const binding = context->effects.find({turn, model, material < 0 ? -1 : material}, true);
    return binding != nullptr && binding->effect != nullptr ? binding : nullptr;
}

} // namespace

int __cdecl MmeHostDescribeEffect(int tab, unsigned long long object_id, int material, wchar_t* text, int capacity)
{
    const auto* const binding = BindingOf(tab, object_id, material);
    return binding == nullptr ? 0 : CopyOut(Describe(binding->effect, binding->sas, binding->effectPath), text, capacity);
}

int __cdecl MmeHostCheckEffect(const wchar_t* path, int* compiled, wchar_t* text, int capacity)
{
    auto* const context = mme::MmeGetContext();
    if (context == nullptr || path == nullptr)
        return 0;
    const std::string file = mme::MmeWideToAnsi(path);
    const auto loaded = mme::MmeEngineLoadEffectFile(context->device(), file);
    if (loaded == nullptr)
        return 0;
    *compiled = loaded->effect != nullptr ? 1 : 0;
    if (loaded->effect != nullptr)
        return CopyOut(Describe(loaded->effect, loaded->sas, file), text, capacity);
    Json json;
    json.open(L'{');
    json.key(L"path").value(file);
    json.key(L"errors").value(loaded->errorText);
    json.close(L'}');
    mme::MmeEngineUnloadEffectFile(file, loaded);
    return CopyOut(json.text, text, capacity);
}

int __cdecl MmeHostReadTexture(int tab, unsigned long long object_id, int material, const wchar_t* name, int level,
                               int face, int* width, int* height, wchar_t (*format)[32], float* rgba, int capacity)
{
    const auto* const binding = BindingOf(tab, object_id, material);
    if (binding == nullptr || name == nullptr)
        return 0;
    const auto texture = TextureOf(binding->effect, binding->sas, mme::MmeWideToAnsi(name).c_str());
    ComPtr<IDirect3DSurface9> source;
    D3DSURFACE_DESC desc{};
    if (!texture || FAILED(TextureSurface(texture.Get(), level, face, &source)) || FAILED(source->GetDesc(&desc)))
        return 0;
    *width = static_cast<int>(desc.Width);
    *height = static_cast<int>(desc.Height);
    wcscpy_s(*format, mme::MmeAnsiToWide(FormatName(desc.Format).c_str()).c_str());
    const UINT size = PixelSize(desc.Format);
    if (size == 0)
        return -1;
    const unsigned long long pixels = static_cast<unsigned long long>(desc.Width) * desc.Height;
    if (rgba == nullptr)
        return 1;
    if (capacity < 0 || static_cast<unsigned long long>(capacity) < pixels * 4)
        return -1;
    if (desc.Pool == D3DPOOL_DEFAULT) {
        ComPtr<IDirect3DDevice9> device;
        ComPtr<IDirect3DSurface9> flat, copy;
        if ((desc.Usage & D3DUSAGE_RENDERTARGET) == 0 || FAILED(source->GetDevice(&device)))
            return -1;
        if (level != 0 || texture->GetType() != D3DRTYPE_TEXTURE) {
            // The DX11 / DX12 layer reads back level 0 of plain textures only.
            if (FAILED(device->CreateRenderTarget(desc.Width, desc.Height, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE,
                                                  &flat, nullptr)) ||
                FAILED(device->StretchRect(source.Get(), nullptr, flat.Get(), nullptr, D3DTEXF_NONE)))
                return -1;
            source = flat;
        }
        if (FAILED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM,
                                                       &copy, nullptr)) ||
            FAILED(device->GetRenderTargetData(source.Get(), copy.Get())))
            return -1;
        source = copy;
    }
    D3DLOCKED_RECT lock{};
    if (FAILED(source->LockRect(&lock, nullptr, D3DLOCK_READONLY)))
        return -1;
    bool good = true;
    for (UINT y = 0; y < desc.Height && good; ++y)
        good = mme::DecodeTextureValues(
            desc.Format, static_cast<const char*>(lock.pBits) + static_cast<ptrdiff_t>(lock.Pitch) * y,
            static_cast<size_t>(desc.Width) * size,
            reinterpret_cast<D3DXVECTOR4*>(rgba + static_cast<size_t>(y) * desc.Width * 4), desc.Width);
    source->UnlockRect();
    return good ? 1 : -1;
}

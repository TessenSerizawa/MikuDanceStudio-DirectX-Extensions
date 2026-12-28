// ===========================================================================
// MikuDanceStudio RHI - shader compilation (FXC + DXC) and reflection
// ===========================================================================
// FXC: d3dcompiler_47.dll (ships with Windows 10+).  DXC: dxcompiler.dll and
// dxil.dll from the DirectX Shader Compiler release, placed next to the EXE
// (dxil.dll signs the DXIL; D3D12 refuses unsigned DXIL on most systems).
// Both DLLs are loaded lazily so the application starts without them.
// ===========================================================================
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d12shader.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>

#include <cstring>
#include <mutex>
#include <string_view>

#include "mikudancestudio/rhi/rhi.hpp"
#include "mikudancestudio/rhi/shader_reflection.hpp"
#include "rhi_cache.hpp"

namespace mikudancestudio::rhi {
namespace {

using Microsoft::WRL::ComPtr;

// ---- FXC -------------------------------------------------------------------
using PFN_D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                          ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**,
                                          ID3DBlob**);
using PFN_D3DPreprocessFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                             ID3DInclude*, ID3DBlob**, ID3DBlob**);
using PFN_D3DReflectFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, REFIID, void**);

struct Fxc {
    HMODULE module = nullptr;
    PFN_D3DCompileFn compile = nullptr;
    PFN_D3DPreprocessFn preprocess = nullptr;
    PFN_D3DReflectFn reflect = nullptr;
};

const Fxc& GetFxc() {
    static Fxc fxc = [] {
        Fxc f;
        f.module = LoadLibraryA("d3dcompiler_47.dll");
        if (f.module != nullptr) {
            f.compile = reinterpret_cast<PFN_D3DCompileFn>(GetProcAddress(f.module, "D3DCompile"));
            f.preprocess =
                reinterpret_cast<PFN_D3DPreprocessFn>(GetProcAddress(f.module, "D3DPreprocess"));
            f.reflect = reinterpret_cast<PFN_D3DReflectFn>(GetProcAddress(f.module, "D3DReflect"));
        }
        return f;
    }();
    return fxc;
}

// ---- DXC -------------------------------------------------------------------
struct Dxc {
    HMODULE module = nullptr;
    HMODULE validator = nullptr;
    ComPtr<IDxcUtils> utils;
    ComPtr<IDxcCompiler3> compiler;
    std::string error;
};

std::mutex g_dxcMutex;

Dxc& GetDxc() {
    static Dxc dxc = [] {
        Dxc d;
        // dxil.dll must be loadable for DXC to sign its output.
        d.validator = LoadLibraryA("dxil.dll");
        d.module = LoadLibraryA("dxcompiler.dll");
        if (d.module == nullptr) {
            d.error = "dxcompiler.dll was not found (place dxcompiler.dll and dxil.dll next to "
                      "the EXE to use SM6 effects)";
            return d;
        }
        auto create = reinterpret_cast<DxcCreateInstanceProc>(
            GetProcAddress(d.module, "DxcCreateInstance"));
        if (create == nullptr ||
            FAILED(create(CLSID_DxcUtils, __uuidof(IDxcUtils),
                          reinterpret_cast<void**>(d.utils.GetAddressOf()))) ||
            FAILED(create(CLSID_DxcCompiler, __uuidof(IDxcCompiler3),
                          reinterpret_cast<void**>(d.compiler.GetAddressOf())))) {
            d.error = "dxcompiler.dll is too old (IDxcCompiler3 is required)";
            d.utils.Reset();
            d.compiler.Reset();
            return d;
        }
        if (d.validator == nullptr)
            d.error = "dxil.dll was not found: DXIL will be unsigned and D3D12 may reject it";
        return d;
    }();
    return dxc;
}

std::wstring Widen(const std::string& text) {
    if (text.empty())
        return std::wstring();
    const int length = MultiByteToWideChar(CP_ACP, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(length > 0 ? length - 1 : 0), L'\0');
    if (length > 1)
        MultiByteToWideChar(CP_ACP, 0, text.c_str(), -1, wide.data(), length);
    return wide;
}

std::string DirectoryOf(const char* path) {
    std::string p = path != nullptr ? path : "";
    const auto slash = p.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".") : p.substr(0, slash);
}

std::string BlobText(IDxcResult* result) {
    ComPtr<IDxcBlobUtf8> errors;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8),
                                    reinterpret_cast<void**>(errors.GetAddressOf()), nullptr)) &&
        errors != nullptr && errors->GetStringLength() > 0)
        return std::string(errors->GetStringPointer(), errors->GetStringLength());
    return std::string();
}

// Runs DXC with `args`; `kind` selects the output blob.
bool RunDxc(const char* source, std::size_t length, const char* sourceName,
            const std::vector<std::wstring>& args, DXC_OUT_KIND kind,
            std::vector<std::uint8_t>* output, std::string* messages) {
    std::lock_guard<std::mutex> lock(g_dxcMutex);
    Dxc& dxc = GetDxc();
    if (dxc.compiler == nullptr) {
        if (messages != nullptr)
            *messages = dxc.error;
        return false;
    }
    std::vector<LPCWSTR> argv;
    for (const auto& a : args)
        argv.push_back(a.c_str());
    const std::wstring name = Widen(sourceName != nullptr ? sourceName : "shader");
    argv.insert(argv.begin(), name.c_str()); // first positional = source name

    ComPtr<IDxcIncludeHandler> include;
    dxc.utils->CreateDefaultIncludeHandler(&include);
    DxcBuffer buffer{source, length, DXC_CP_ACP};
    ComPtr<IDxcResult> result;
    if (FAILED(dxc.compiler->Compile(&buffer, argv.data(), static_cast<UINT32>(argv.size()),
                                     include.Get(), __uuidof(IDxcResult),
                                     reinterpret_cast<void**>(result.GetAddressOf())))) {
        if (messages != nullptr)
            *messages = "IDxcCompiler3::Compile failed";
        return false;
    }
    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (messages != nullptr)
        *messages = BlobText(result.Get());
    if (FAILED(status))
        return false;
    ComPtr<IDxcBlob> blob;
    if (FAILED(result->GetOutput(kind, __uuidof(IDxcBlob),
                                 reinterpret_cast<void**>(blob.GetAddressOf()), nullptr)) ||
        blob == nullptr)
        return false;
    const auto* bytes = static_cast<const std::uint8_t*>(blob->GetBufferPointer());
    output->assign(bytes, bytes + blob->GetBufferSize());
    if (dxc.validator == nullptr && kind == DXC_OUT_OBJECT && messages != nullptr)
        *messages += (messages->empty() ? "" : "\n") + dxc.error;
    return true;
}

std::vector<std::wstring> DxcCommonArgs(const char* sourceName,
                                        const std::vector<ShaderDefine>& defines) {
    std::vector<std::wstring> args;
    args.push_back(L"-I");
    args.push_back(Widen(DirectoryOf(sourceName)));
    // Effect syntax that survives the effect front end only triggers warnings.
    args.push_back(L"-Wno-effects-syntax");
    for (const auto& d : defines) {
        args.push_back(L"-D");
        args.push_back(Widen(d.value.empty() ? d.name : d.name + "=" + d.value));
    }
    return args;
}

std::vector<D3D_SHADER_MACRO> FxcMacros(const std::vector<ShaderDefine>& defines) {
    std::vector<D3D_SHADER_MACRO> macros;
    for (const auto& d : defines)
        macros.push_back({d.name.c_str(), d.value.empty() ? "1" : d.value.c_str()});
    macros.push_back({nullptr, nullptr});
    return macros;
}

} // namespace

bool IsShaderModel6Target(const char* target) {
    if (target == nullptr)
        return false;
    const char* underscore = std::strchr(target, '_');
    return underscore != nullptr && underscore[1] == '6' && underscore[2] == '_';
}

bool IsDxilBytecode(const void* bytecode, std::size_t size) {
    // A DXBC container holds a "DXIL" part for SM6 shaders and "SHEX"/"SHDR"
    // for SM4/5.  Search the part table for the DXIL fourcc.
    if (bytecode == nullptr || size < 32)
        return false;
    const auto* bytes = static_cast<const std::uint8_t*>(bytecode);
    if (std::memcmp(bytes, "DXBC", 4) != 0)
        return false;
    std::uint32_t partCount = 0;
    std::memcpy(&partCount, bytes + 28, 4);
    for (std::uint32_t i = 0; i < partCount && 32 + (i + 1) * 4 <= size; ++i) {
        std::uint32_t offset = 0;
        std::memcpy(&offset, bytes + 32 + i * 4, 4);
        if (offset + 4 <= size && std::memcmp(bytes + offset, "DXIL", 4) == 0)
            return true;
    }
    return false;
}

bool DxcAvailable(std::string* error) {
    std::lock_guard<std::mutex> lock(g_dxcMutex);
    Dxc& dxc = GetDxc();
    if (error != nullptr)
        *error = dxc.error;
    return dxc.compiler != nullptr;
}

namespace {

bool CompileShaderUncached(const ShaderCompileRequest& request, ShaderCompileResult* result);

// Sources with #include depend on other files the key cannot see; those are
// always compiled.  Everything the emulation generates (translated D3D9
// shaders, fixed-function shaders) and preprocessed effect code qualifies.
bool Cacheable(const ShaderCompileRequest& request) {
    if (!cache::Enabled() || request.source == nullptr || request.length == 0)
        return false;
    const std::string_view source(request.source, request.length);
    return source.find("#include") == std::string_view::npos;
}

cache::Key CompileKey(const ShaderCompileRequest& request, bool dxil) {
    cache::Key key;
    key.Add("mds-shader-v1");
    key.Add(request.source, request.length);
    key.AddValue(request.length);
    key.Add(request.entryPoint);
    key.Add(request.target);
    key.AddValue(request.legacySyntax);
    key.AddValue(request.rowMajorMatrices);
    key.AddValue(request.hlslVersion);
    for (const auto& define : request.defines) {
        key.Add(define.name);
        key.Add(define.value);
    }
    key.AddValue(dxil);
    cache::AddModuleIdentity(&key, dxil ? GetDxc().module : GetFxc().module);
    return key;
}

} // namespace

bool CompileShaderEx(const ShaderCompileRequest& request, ShaderCompileResult* result) {
    const bool dxil = IsShaderModel6Target(request.target);
    if (!Cacheable(request))
        return CompileShaderUncached(request, result);
    if (dxil && !DxcAvailable(nullptr))
        return CompileShaderUncached(request, result); // reports the missing DLL
    const cache::Key key = CompileKey(request, dxil);
    result->messages.clear();
    result->dxil = dxil;
    if (cache::Load(dxil ? "dxc" : "fxc", key, &result->bytecode))
        return true; // warnings are not kept; a cached shader compiled before
    if (!CompileShaderUncached(request, result))
        return false;
    cache::Store(dxil ? "dxc" : "fxc", key, result->bytecode.data(), result->bytecode.size());
    return true;
}

namespace {

bool CompileShaderUncached(const ShaderCompileRequest& request, ShaderCompileResult* result) {
    result->bytecode.clear();
    result->messages.clear();
    result->dxil = false;
    if (IsShaderModel6Target(request.target)) {
        std::vector<std::wstring> args = DxcCommonArgs(request.sourceName, request.defines);
        args.push_back(L"-E");
        args.push_back(Widen(request.entryPoint));
        args.push_back(L"-T");
        args.push_back(Widen(request.target));
        args.push_back(L"-O3");
        if (request.rowMajorMatrices)
            args.push_back(L"-Zpr");
        if (request.hlslVersion != 0) {
            args.push_back(L"-HV");
            args.push_back(std::to_wstring(request.hlslVersion));
        }
        result->dxil = true;
        return RunDxc(request.source, request.length, request.sourceName, args, DXC_OUT_OBJECT,
                      &result->bytecode, &result->messages);
    }

    const Fxc& fxc = GetFxc();
    if (fxc.compile == nullptr) {
        result->messages = "d3dcompiler_47.dll is not available";
        return false;
    }
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    if (request.legacySyntax)
        flags |= D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY;
    if (request.rowMajorMatrices)
        flags |= D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
    auto macros = FxcMacros(request.defines);
    ID3DBlob* code = nullptr;
    ID3DBlob* messages = nullptr;
    const HRESULT hr = fxc.compile(request.source, request.length, request.sourceName,
                                   macros.data(), D3D_COMPILE_STANDARD_FILE_INCLUDE,
                                   request.entryPoint, request.target, flags, 0, &code, &messages);
    if (messages != nullptr) {
        result->messages.assign(static_cast<const char*>(messages->GetBufferPointer()),
                                messages->GetBufferSize());
        messages->Release();
    }
    if (FAILED(hr) || code == nullptr) {
        if (code != nullptr)
            code->Release();
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(code->GetBufferPointer());
    result->bytecode.assign(bytes, bytes + code->GetBufferSize());
    code->Release();
    return true;
}

} // namespace

bool CompileShader(const char* source, std::size_t length, const char* sourceName,
                   const char* entryPoint, const char* target, bool legacySyntax,
                   std::vector<std::uint8_t>* bytecode, std::string* errors) {
    ShaderCompileRequest request;
    request.source = source;
    request.length = length;
    request.sourceName = sourceName;
    request.entryPoint = entryPoint;
    request.target = target;
    request.legacySyntax = legacySyntax;
    ShaderCompileResult result;
    const bool ok = CompileShaderEx(request, &result);
    if (errors != nullptr)
        *errors = result.messages;
    if (ok)
        *bytecode = std::move(result.bytecode);
    return ok;
}

bool PreprocessShader(const char* source, std::size_t length, const char* sourceName,
                      const std::vector<ShaderDefine>& defines, bool useDxc,
                      std::string* output, std::string* errors) {
    if (useDxc) {
        std::vector<std::wstring> args = DxcCommonArgs(sourceName, defines);
        args.push_back(L"-P");
        args.push_back(L"-T");
        args.push_back(L"ps_6_0"); // the target only feeds predefined macros
        std::vector<std::uint8_t> text;
        std::string messages;
        const bool ok = RunDxc(source, length, sourceName, args, DXC_OUT_HLSL, &text, &messages);
        if (errors != nullptr)
            *errors = messages;
        if (!ok)
            return false;
        output->assign(reinterpret_cast<const char*>(text.data()), text.size());
        while (!output->empty() && output->back() == '\0')
            output->pop_back();
        return true;
    }
    const Fxc& fxc = GetFxc();
    if (fxc.preprocess == nullptr) {
        if (errors != nullptr)
            *errors = "d3dcompiler_47.dll is not available";
        return false;
    }
    auto macros = FxcMacros(defines);
    ID3DBlob* text = nullptr;
    ID3DBlob* messages = nullptr;
    const HRESULT hr = fxc.preprocess(source, length, sourceName, macros.data(),
                                      D3D_COMPILE_STANDARD_FILE_INCLUDE, &text, &messages);
    if (errors != nullptr) {
        errors->clear();
        if (messages != nullptr)
            errors->assign(static_cast<const char*>(messages->GetBufferPointer()),
                           messages->GetBufferSize());
    }
    if (messages != nullptr)
        messages->Release();
    if (FAILED(hr) || text == nullptr) {
        if (text != nullptr)
            text->Release();
        return false;
    }
    output->assign(static_cast<const char*>(text->GetBufferPointer()), text->GetBufferSize());
    text->Release();
    while (!output->empty() && output->back() == '\0')
        output->pop_back();
    return true;
}

bool ReflectShader(const std::vector<std::uint8_t>& bytecode, ShaderReflection* out,
                   std::string* error) {
    *out = ShaderReflection{};
    ComPtr<ID3D12ShaderReflection> reflection;
    bool hasSpaces = true;
    if (IsDxilBytecode(bytecode.data(), bytecode.size())) {
        std::lock_guard<std::mutex> lock(g_dxcMutex);
        Dxc& dxc = GetDxc();
        if (dxc.utils == nullptr) {
            if (error != nullptr)
                *error = dxc.error;
            return false;
        }
        DxcBuffer buffer{bytecode.data(), bytecode.size(), 0};
        if (FAILED(dxc.utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection),
                                               reinterpret_cast<void**>(reflection.GetAddressOf())))) {
            if (error != nullptr)
                *error = "IDxcUtils::CreateReflection failed";
            return false;
        }
    } else {
        const Fxc& fxc = GetFxc();
        // The d3dcompiler_47.dll of Windows 8.1, the one usually installed into
        // Wine, only knows ID3D11ShaderReflection.  Its functions and structures
        // are the same, except for two register-space members at the end of
        // D3D12_SHADER_INPUT_BIND_DESC, which it leaves undefined.
        static const IID kD3D11Reflection = {
            0x8d536ca1, 0x0cca, 0x4956, {0xa8, 0x37, 0x78, 0x69, 0x63, 0x75, 0x55, 0x84}};
        const auto reflect = [&](REFIID iid) {
            return SUCCEEDED(fxc.reflect(bytecode.data(), bytecode.size(), iid,
                                         reinterpret_cast<void**>(reflection.ReleaseAndGetAddressOf())));
        };
        if (fxc.reflect == nullptr ||
            (!reflect(__uuidof(ID3D12ShaderReflection)) &&
             !(hasSpaces = false, reflect(kD3D11Reflection)))) {
            if (error != nullptr)
                *error = "D3DReflect failed";
            return false;
        }
    }

    D3D12_SHADER_DESC desc{};
    reflection->GetDesc(&desc);
    const UINT shaderType = (desc.Version >> 16) & 0xFFFF; // D3D12_SHADER_VERSION_TYPE
    if (shaderType == 2) { // geometry
        out->adjacencyInput = desc.InputPrimitive == D3D_PRIMITIVE_TRIANGLE_ADJ;
        const int topology = static_cast<int>(desc.GSOutputTopology);
        out->outputTopology = topology == 1 ? 1 : topology == 3 ? 2 : 3;
    }
    if (shaderType == 3 && desc.InputPrimitive >= D3D_PRIMITIVE_1_CONTROL_POINT_PATCH) // hull
        out->patchPoints = static_cast<std::uint32_t>(desc.InputPrimitive) -
                           static_cast<std::uint32_t>(D3D_PRIMITIVE_1_CONTROL_POINT_PATCH) + 1;
    if (((desc.Version >> 16) & 0xFFFF) == 5) // D3D12_SHVER_COMPUTE_SHADER
        reflection->GetThreadGroupSize(&out->threadGroup[0], &out->threadGroup[1], &out->threadGroup[2]);
    for (UINT i = 0; i < desc.InputParameters; ++i) {
        D3D12_SIGNATURE_PARAMETER_DESC p{};
        if (FAILED(reflection->GetInputParameterDesc(i, &p)))
            continue;
        ShaderInputInfo input;
        input.semantic = p.SemanticName != nullptr ? p.SemanticName : "";
        input.index = p.SemanticIndex;
        input.systemValue = p.SystemValueType != D3D_NAME_UNDEFINED;
        input.componentType = p.ComponentType == D3D_REGISTER_COMPONENT_UINT32   ? 1
                              : p.ComponentType == D3D_REGISTER_COMPONENT_SINT32 ? 2
                                                                                 : 0;
        out->inputs.push_back(input);
    }
    for (UINT i = 0; i < desc.BoundResources; ++i) {
        D3D12_SHADER_INPUT_BIND_DESC bind{};
        if (FAILED(reflection->GetResourceBindingDesc(i, &bind)))
            continue;
        if (!hasSpaces)
            bind.Space = 0;
        ShaderResourceInfo info;
        info.name = bind.Name != nullptr ? bind.Name : "";
        info.bindPoint = bind.BindPoint;
        info.bindCount = bind.BindCount;
        info.space = bind.Space;
        switch (bind.Type) {
        case D3D_SIT_CBUFFER:
            info.kind = ShaderResourceKind::ConstantBuffer;
            break;
        case D3D_SIT_TEXTURE:
            info.kind = ShaderResourceKind::Texture;
            if (bind.Dimension == D3D_SRV_DIMENSION_BUFFER) {
                info.kind = ShaderResourceKind::BufferSrv;
                info.typedBuffer = true;
            }
            break;
        case D3D_SIT_SAMPLER:
            info.kind = ShaderResourceKind::Sampler;
            info.comparisonSampler = (bind.uFlags & D3D_SIF_COMPARISON_SAMPLER) != 0;
            break;
        case D3D_SIT_UAV_RWTYPED:
            info.kind = ShaderResourceKind::UavTexture;
            if (bind.Dimension == D3D_SRV_DIMENSION_TEXTURE2D)
                info.uavDimension = UavDimension::Texture2D;
            else if (bind.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY)
                info.uavDimension = UavDimension::Texture2DArray;
            else if (bind.Dimension == D3D_SRV_DIMENSION_TEXTURE3D)
                info.uavDimension = UavDimension::Texture3D;
            else if (bind.Dimension == D3D_SRV_DIMENSION_BUFFER) {
                info.kind = ShaderResourceKind::UavBuffer;
                info.uavDimension = UavDimension::Buffer;
                info.typedBuffer = true;
            } else
                info.kind = ShaderResourceKind::Other;
            break;
        case D3D_SIT_UAV_RWSTRUCTURED:
        case D3D_SIT_UAV_RWBYTEADDRESS:
            info.kind = ShaderResourceKind::UavBuffer;
            info.uavDimension = UavDimension::Buffer;
            info.structureStride = bind.Type == D3D_SIT_UAV_RWSTRUCTURED ? bind.NumSamples : 0;
            break;
        case D3D_SIT_UAV_APPEND_STRUCTURED:
        case D3D_SIT_UAV_CONSUME_STRUCTURED:
        case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
            info.kind = ShaderResourceKind::UavBuffer;
            info.uavDimension = UavDimension::Buffer;
            info.structureStride = bind.NumSamples;
            info.counter = bind.Type == D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER ? 2 : 1;
            break;
        case D3D_SIT_STRUCTURED:
        case D3D_SIT_BYTEADDRESS:
            info.kind = ShaderResourceKind::BufferSrv;
            info.structureStride = bind.Type == D3D_SIT_STRUCTURED ? bind.NumSamples : 0;
            break;
        default:
            info.kind = ShaderResourceKind::Other;
            break;
        }
        out->resources.push_back(info);

        if (info.kind != ShaderResourceKind::ConstantBuffer || bind.BindPoint != 0 ||
            bind.Space != 0)
            continue;
        ID3D12ShaderReflectionConstantBuffer* cb =
            reflection->GetConstantBufferByName(bind.Name);
        D3D12_SHADER_BUFFER_DESC cbDesc{};
        if (cb == nullptr || FAILED(cb->GetDesc(&cbDesc)))
            continue;
        out->globalsName = info.name;
        out->globalsSize = cbDesc.Size;
        for (UINT v = 0; v < cbDesc.Variables; ++v) {
            ID3D12ShaderReflectionVariable* variable = cb->GetVariableByIndex(v);
            D3D12_SHADER_VARIABLE_DESC vd{};
            D3D12_SHADER_TYPE_DESC td{};
            if (variable == nullptr || FAILED(variable->GetDesc(&vd)) ||
                FAILED(variable->GetType()->GetDesc(&td)))
                continue;
            ShaderVariableInfo var;
            var.name = vd.Name != nullptr ? vd.Name : "";
            var.offset = vd.StartOffset;
            var.size = vd.Size;
            var.rows = td.Rows;
            var.columns = td.Columns;
            var.elements = td.Elements;
            var.matrix = td.Class == D3D_SVC_MATRIX_ROWS || td.Class == D3D_SVC_MATRIX_COLUMNS;
            var.columnMajor = td.Class == D3D_SVC_MATRIX_COLUMNS;
            switch (td.Type) {
            case D3D_SVT_FLOAT:
                var.baseType = ShaderBaseType::Float;
                break;
            case D3D_SVT_INT:
                var.baseType = ShaderBaseType::Int;
                break;
            case D3D_SVT_UINT:
                var.baseType = ShaderBaseType::UInt;
                break;
            case D3D_SVT_BOOL:
                var.baseType = ShaderBaseType::Bool;
                break;
            default:
                var.baseType = ShaderBaseType::Other;
                break;
            }
            out->globals.push_back(var);
        }
    }
    return true;
}

} // namespace mikudancestudio::rhi

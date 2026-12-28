// ===========================================================================
// MikuDanceStudio effect runtime (see fx_effect.hpp)
// ===========================================================================
#include "mikudancestudio/effect/fx_effect.hpp"

#include <algorithm>
#include <thread>
#include <set>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <map>
#include <regex>
#include <sstream>
#include <unordered_map>

#include "mikudancestudio/rhi/shader_reflection.hpp"

namespace mikudancestudio::effect {
namespace {

constexpr std::uint32_t kMaxConstantBytes = rhi::kMaxConstantRegisters * 16;

struct CompiledShader {
    std::unique_ptr<rhi::Shader> shader;
    rhi::ShaderReflection reflection;
};

constexpr int kAlphaTestParameter = -2; // StageBinding::variableParameter of kAlphaTestVariable

struct StageBinding {
    std::shared_ptr<CompiledShader> compiled;
    std::vector<int> variableParameter; // per reflection.globals entry, -1 = unbound
    struct TextureSlot {
        std::uint32_t slot;
        int parameter; // texture-class parameter, -1 = none
    };
    std::vector<TextureSlot> textures;
    struct SamplerSlot {
        std::uint32_t slot;
        rhi::SamplerDesc desc;
        // Declared without sampler_state (`SamplerState S : register(s0);`):
        // keeps the host's sampler, like MME's `sampler MMDSamp0 : register(s0)`.
        bool inherit = false;
    };
    std::vector<SamplerSlot> samplers;
    // StructuredBuffer / ByteAddressBuffer / Texture declared with
    // `< string Resource = "Name"; >`: an effect-owned resource.
    struct OwnedSlot {
        std::uint32_t slot;
        int owned; // index into Impl::owned
    };
    std::vector<OwnedSlot> owned;
};

// Resources the effect itself owns (compute shaders write them, any shader
// reads them): RW declarations without a `Texture` annotation.
struct OwnedResource {
    enum class Kind { StructuredBuffer, RawBuffer, TypedBuffer, Texture2D, Texture3D };
    Kind kind = Kind::StructuredBuffer;
    std::string name;
    std::uint32_t count = 0;  // structured: elements (Count); raw: bytes (Size)
    std::uint32_t stride = 0; // structured: from reflection
    std::uint32_t width = 0, height = 1, depth = 1, mipLevels = 1;
    rhi::Format format = rhi::Format::RGBA16_Float;
    bool used = false, streamOutput = false, indirectArgs = false;
    // What stream output writes here (`DrawAuto` reads it back as vertices).
    std::vector<rhi::StreamOutputElement> captured;
    std::uint32_t capturedStride = 0;
    int capturedTopology = 0;
    rhi::BufferCounter counter = rhi::BufferCounter::None;
    std::unique_ptr<rhi::Buffer> buffer;
    std::unique_ptr<rhi::Texture> texture;
};

struct PassData {
    StageBinding stages[rhi::kShaderStageCount];
    // Compute shader run at BeginPass: RWTexture2D slot -> texture parameter.
    StageBinding compute;
    struct UavSlot {
        std::uint32_t slot;
        int parameter;     // texture parameter named by the RW declaration's `Texture` annotation
        int owned = -1;    // or an effect-owned resource
        std::uint32_t mip = 0; // `int MipLevel` annotation (MME textures)
        bool array = false;    // RWTexture2DArray: the texture must be a cube
    };
    std::vector<UavSlot> uavs;
    std::vector<UavSlot> graphicsUavs; // RW resources of VS ... PS
    std::vector<int> resetAtBegin;     // ResetCounter of a pass without compute (owned indices)
    std::uint32_t dispatch[3] = {0, 0, 0}; // pass annotation `string Dispatch = "x,y,z"` (0: automatic)
    std::uint32_t iterations = 1;          // `int Iterations = N`
    std::uint32_t resetCounters = 0;       // `string ResetCounter = "A,B"` (UAV slot bits)
    int indirectArgs = -1;                 // `string DispatchIndirect = "Name[,offset]"`
    std::uint32_t indirectOffset = 0;
    struct CounterCopy {
        int source, target;
        std::uint32_t offset;
    };
    std::vector<CounterCopy> counterCopies; // `string CopyCount = "Buffer,Args[,offset]; ..."`
    int dispatchParameter = -1, dispatchOwned = -1; // `string Dispatch = "TextureName"`
    bool hasCompute = false;
    bool hasPixelShader = false;
    std::vector<FxStateAssignment> states;
    std::unordered_map<std::uint64_t, std::unique_ptr<rhi::Pipeline>> pipelines;
    bool hasVertexShader = false;
    bool warnedAlphaTest = false;
    // Stream output (ConstructGSWithSO) into an effect-owned buffer.
    std::vector<rhi::StreamOutputElement> streamOutput;
    std::vector<std::unique_ptr<std::string>> streamOutputSemantics;
    std::uint32_t streamOutputStrides[rhi::kMaxStreamOutputs] = {};
    int streamOutputTargets[rhi::kMaxStreamOutputs] = {-1, -1, -1, -1}; // indices into Impl::owned
    std::uint32_t rasterizedStream = 0;
    int indirectDraw = -1, capturedDraw = -1; // `DrawIndirect` / `DrawAuto` (owned indices)
    std::uint32_t indirectDrawOffset = 0;
    int drawTopology = 0;                     // `Topology` of DrawIndirect (rhi::Topology)
    std::uint32_t viewportCount = 0;          // `Viewports`
    float viewports[rhi::kMaxViewports][4] = {};
    int layeredParameter = -1;                // `LayeredTarget`
    bool layeredClear = false;
    bool adjacency = false;                   // the geometry shader reads triangleadj
    std::uint32_t patchPoints = 0;            // InputPatch size of the hull shader
    std::vector<std::unique_ptr<std::string>> fillerSemantics; // names of zero-stream inputs

    // Move-only: MSVC's unordered_map move is not noexcept, so without this
    // std::vector<PassData> would instantiate the (deleted) copy constructor.
    PassData() = default;
    PassData(const PassData&) = delete;
    PassData& operator=(const PassData&) = delete;
    PassData(PassData&&) = default;
    PassData& operator=(PassData&&) = default;
};

// The first RW resource of a pass: what an automatic dispatch covers.
struct UavFirst {
    rhi::Texture* texture = nullptr;
    std::uint32_t mip = 0;
    std::uint32_t elements = 0; // a buffer
};

struct ParamValue {
    std::vector<float> data;
    bool integer = false;
    rhi::Texture* texture = nullptr;
};

std::string Upper(std::string text) {
    for (auto& c : text)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

template <typename T> void HashInto(std::uint64_t* hash, const T& value) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        *hash ^= bytes[i];
        *hash *= 1099511628211ull;
    }
}

std::uint32_t RequiredShaderModel(const std::string& target) {
    const auto u = target.find('_');
    if (u == std::string::npos || u + 3 >= target.size())
        return 0x50;
    const int major = target[u + 1] - '0';
    const int minor = target[u + 3] - '0';
    if (major < 6)
        return 0x50; // everything below SM6 is compiled to SM5
    return static_cast<std::uint32_t>((major << 4) | minor);
}

// Profile actually handed to the compiler.
// FXC reports "file(line,col[-col]): error X1234: ..." without the code;
// quote the line with a caret under the column (first 8 diagnostics).
std::string AddSourceExcerpts(const std::string& messages, const std::string& mainName,
                              const std::string& mainSource) {
    static const std::regex re(R"re(^(.*)\((\d+),(\d+)(?:-\d+)?\)\s*:\s*(error|warning))re");
    // FXC names files as the preprocessor's #line wrote them: absolute and
    // with escaped backslashes ("C:\\dir\\a.fx").  Compare base names.
    const auto baseName = [](const std::string& path) {
        std::string name = path.substr(path.find_last_of("\\/") + 1);
        for (auto& c : name)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return name;
    };
    const std::string mainBase = baseName(mainName);
    std::map<std::string, std::vector<std::string>> files;
    const auto linesOf = [&](const std::string& name) -> const std::vector<std::string>& {
        auto found = files.find(name);
        if (found != files.end())
            return found->second;
        std::string text;
        if (name.empty() || name == mainName || baseName(name) == mainBase) {
            text = mainSource;
        } else {
            std::ifstream in(name, std::ios::binary);
            std::ostringstream all;
            all << in.rdbuf();
            text = all.str();
        }
        std::vector<std::string> lines;
        std::istringstream stream(text);
        for (std::string line; std::getline(stream, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            lines.push_back(line);
        }
        return files.emplace(name, std::move(lines)).first->second;
    };
    std::ostringstream out;
    std::istringstream in(messages);
    int quoted = 0;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        for (std::size_t at = line.find("\\\\"); at != std::string::npos; at = line.find("\\\\", at + 1))
            line.erase(at, 1); // "C:\\a\\b.fx" -> "C:\a\b.fx"
        out << line << "\n";
        std::smatch m;
        if (quoted >= 8 || !std::regex_search(line, m, re))
            continue;
        const auto& lines = linesOf(m[1].str());
        const int number = std::atoi(m[2].str().c_str());
        const int column = std::atoi(m[3].str().c_str());
        if (number < 1 || number > static_cast<int>(lines.size()))
            continue;
        std::string code = lines[static_cast<std::size_t>(number - 1)];
        for (auto& c : code)
            if (c == '\t')
                c = ' ';
        char prefix[16];
        std::snprintf(prefix, sizeof(prefix), "%6d | ", number);
        out << prefix << code << "\n"
            << std::string(9 + static_cast<std::size_t>((std::max)(0, column - 1)), ' ') << "^\n";
        ++quoted;
    }
    return out.str();
}

std::string CompileTarget(const std::string& profile, rhi::ShaderStage stage, bool sm6Effect) {
    static const char* const kPrefixes[] = {"vs", "ps", "gs", "hs", "ds", "cs"};
    const char* prefix = kPrefixes[static_cast<int>(stage)];
    if (rhi::IsShaderModel6Target(profile.c_str()))
        return profile;
    // Legacy profiles: FXC SM5 (backwards compatible) - or, inside an SM6
    // effect, DXC SM6.0 so the whole effect uses one compiler.
    return std::string(prefix) + (sm6Effect ? "_6_0" : "_5_0");
}

void WriteVariable(const rhi::ShaderVariableInfo& v, const ParamValue& value,
                   std::vector<std::uint8_t>* buffer) {
    const bool asInt = v.baseType == rhi::ShaderBaseType::Int ||
                       v.baseType == rhi::ShaderBaseType::UInt ||
                       v.baseType == rhi::ShaderBaseType::Bool;
    const auto put = [&](std::uint32_t offset, std::size_t index) {
        if (index >= value.data.size() || offset + 4 > buffer->size())
            return;
        const float f = value.data[index];
        if (asInt) {
            const std::int32_t i = v.baseType == rhi::ShaderBaseType::Bool
                                       ? (f != 0.0f ? 1 : 0)
                                       : static_cast<std::int32_t>(f);
            std::memcpy(buffer->data() + offset, &i, 4);
        } else {
            std::memcpy(buffer->data() + offset, &f, 4);
        }
    };
    const std::uint32_t elements = (std::max)(1u, v.elements);
    if (v.matrix) {
        const std::uint32_t rows = v.rows, cols = v.columns;
        // Host matrices are 4x4 row-major (D3DXMATRIX); tightly packed RxC
        // data is accepted too.
        const bool padded4x4 = value.data.size() >= static_cast<std::size_t>(elements) * 16;
        const std::uint32_t registersPerElement = v.columnMajor ? cols : rows;
        for (std::uint32_t e = 0; e < elements; ++e) {
            const std::uint32_t base = v.offset + e * registersPerElement * 16;
            for (std::uint32_t r = 0; r < rows; ++r) {
                for (std::uint32_t c = 0; c < cols; ++c) {
                    const std::size_t src = padded4x4 ? e * 16 + r * 4 + c : e * rows * cols + r * cols + c;
                    const std::uint32_t dst = v.columnMajor ? base + c * 16 + r * 4 : base + r * 16 + c * 4;
                    put(dst, src);
                }
            }
        }
        return;
    }
    const std::uint32_t components = v.rows * v.columns;
    if (v.elements == 0) {
        for (std::uint32_t k = 0; k < components; ++k)
            put(v.offset + k * 4, k);
        return;
    }
    for (std::uint32_t e = 0; e < elements; ++e) { // array elements start on registers
        for (std::uint32_t k = 0; k < components; ++k)
            put(v.offset + e * 16 + k * 4, e * components + k);
    }
}

} // namespace

struct FxEffect::Impl {
    rhi::Device* device = nullptr;
    FxEffectOptions options;
    std::string sourceName;
    std::string originalSource; // the effect file's text, for error excerpts
    FxDocument doc;
    bool sm6 = false;
    std::vector<std::string> warnings;
    std::vector<ParamValue> values;
    std::vector<std::vector<PassData>> passes; // [technique][pass]
    std::vector<rhi::VertexElement> layout;
    std::uint64_t layoutHash = 0;
    std::unique_ptr<rhi::Buffer> zeroStream; // stride-0 zeros (rhi::kZeroVertexStream)
    std::vector<OwnedResource> owned;
    // Shaders compiled in parallel before the passes are bound (Compile).
    std::map<std::string, std::pair<bool, rhi::ShaderCompileResult>> precompiled;
    bool streamOutputAppend = false; // later draws of a pass append to its stream output
    FxPassExtras hostExtras;         // the device's alpha test (SetHostAlphaTest)
    ParamValue alphaTest;            // kAlphaTestVariable for the current draw
    bool alphaTestSupported = false; // the pixel shaders carry the alpha test

    bool Compile(std::string* error);
    bool CollectOwned(std::string* error);
    bool CreateOwned(std::string* error);
    int OwnedIndex(const std::string& name) const;
    int OwnedReferenceFor(const std::string& resourceName) const; // `Resource` annotation
    bool ParseStreamOutput(const std::string& declaration, std::uint32_t slot, PassData* data,
                           std::string* error);
    bool DrawAnnotations(const FxPass& pass, PassData* data, std::string* error);
    bool BindStage(const FxShaderCall& call, rhi::ShaderStage stage, const std::string& source,
                   const std::map<std::string, std::string>& entries,
                   std::map<std::string, std::shared_ptr<CompiledShader>>* cache,
                   StageBinding* binding, std::string* error,
                   std::vector<PassData::UavSlot>* uavs = nullptr);
    int TextureParameterFor(const std::string& resourceName) const;
    bool ResolveUavs(const std::vector<PassData::UavSlot>& slots, rhi::Texture** textures,
                     std::uint32_t* mips, rhi::Buffer** buffers, UavFirst* first,
                     std::string* error) const;
    bool ComputeAnnotations(const FxPass& pass, PassData* data, std::string* error);
    bool UavTargetFor(const std::string& resourceName, PassData::UavSlot* slot, std::string* error);
    const FxParameter* SamplerParameterFor(const std::string& resourceName) const;
    void UploadStage(rhi::Context& context, rhi::ShaderStage stage, const StageBinding& b) const;
};

namespace {
std::string CallKey(const FxShaderCall& call) {
    std::string key = call.profile + "|" + call.function;
    for (const auto& a : call.arguments)
        key += "|" + a;
    return key;
}
} // namespace

int FxEffect::Impl::TextureParameterFor(const std::string& resourceName) const {
    const std::string name = resourceName.substr(0, resourceName.find('+'));
    for (std::size_t i = 0; i < doc.parameters.size(); ++i) {
        const auto& p = doc.parameters[i];
        if (p.name != name)
            continue;
        if (p.klass == FxParameterClass::Texture)
            return static_cast<int>(i);
        if (p.klass == FxParameterClass::Sampler) {
            // Legacy combined sampler: FXC names the texture after the sampler.
            rhi::SamplerDesc unused;
            std::string textureName;
            BuildSamplerDesc(p.samplerStates, &unused, &textureName, nullptr);
            for (std::size_t j = 0; j < doc.parameters.size(); ++j) {
                if (doc.parameters[j].name == textureName)
                    return static_cast<int>(j);
            }
        }
    }
    return -1;
}

namespace {

std::string AnnotationValue(const FxParameter& p, const char* name) {
    for (const auto& a : p.annotations)
        if (Upper(a.name) == name)
            return a.value;
    return std::string();
}

// Integer annotation values may be constant expressions after the
// preprocessor (`int Size = BINS * 4;` -> "64 * 4"): + - * / % and parentheses.
struct IntExpression {
    const char* p;
    bool ok = true;
    void Skip() {
        while (*p == ' ' || *p == '\t')
            ++p;
    }
    long long Primary() {
        Skip();
        if (*p == '(') {
            ++p;
            const long long v = Sum();
            Skip();
            if (*p == ')')
                ++p;
            else
                ok = false;
            return v;
        }
        if (*p == '-') {
            ++p;
            return -Primary();
        }
        char* end = nullptr;
        const long long v = std::strtoll(p, &end, 0);
        if (end == p)
            ok = false;
        p = end;
        while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L')
            ++p;
        return v;
    }
    long long Product() {
        long long v = Primary();
        for (;;) {
            Skip();
            const char op = *p;
            if (op != '*' && op != '/' && op != '%')
                return v;
            ++p;
            const long long r = Primary();
            if ((op == '/' || op == '%') && r == 0) {
                ok = false;
                return 0;
            }
            v = op == '*' ? v * r : op == '/' ? v / r : v % r;
        }
    }
    long long Sum() {
        long long v = Product();
        for (;;) {
            Skip();
            const char op = *p;
            if (op != '+' && op != '-')
                return v;
            ++p;
            const long long r = Product();
            v = op == '+' ? v + r : v - r;
        }
    }
};

// Element type of an RWBuffer<T> / Buffer<T> -> view format.
bool TypedFormat(const std::string& type, rhi::Format* out) {
    using F = rhi::Format;
    static const std::pair<const char*, F> formats[] = {
        {"float", F::R32_Float}, {"float2", F::RG32_Float}, {"float4", F::RGBA32_Float},
        {"int", F::R32_SInt},    {"int2", F::RG32_SInt},    {"int4", F::RGBA32_SInt},
        {"uint", F::R32_UInt},   {"uint2", F::RG32_UInt},   {"uint4", F::RGBA32_UInt},
    };
    for (const auto& [name, format] : formats)
        if (type == name) {
            *out = format;
            return true;
        }
    return false;
}

std::uint32_t AnnotationUInt(const FxParameter& p, const char* name, std::uint32_t fallback) {
    const std::string v = AnnotationValue(p, name);
    if (v.empty())
        return fallback;
    IntExpression e{v.c_str()};
    const long long value = e.Sum();
    e.Skip();
    if (!e.ok || *e.p != '\0' || value < 0 || value > 0x7FFFFFFF)
        return fallback;
    return static_cast<std::uint32_t>(value);
}

// MME format names (string Format = "...") for effect-owned textures.
bool OwnedFormat(const std::string& text, rhi::Format* format) {
    const std::string f = Upper(text);
    using F = rhi::Format;
    static const std::pair<const char*, F> kFormats[] = {
        {"A8R8G8B8", F::RGBA8_UNorm},       {"X8R8G8B8", F::RGBA8_UNorm},
        {"A8B8G8R8", F::RGBA8_UNorm},       {"X8B8G8R8", F::RGBA8_UNorm},
        {"A16B16G16R16F", F::RGBA16_Float}, {"A32B32G32R32F", F::RGBA32_Float},
        {"A16B16G16R16", F::RGBA16_UNorm},  {"G16R16F", F::RG16_Float},
        {"G32R32F", F::RG32_Float},         {"R16F", F::R16_Float},
        {"R32F", F::R32_Float},             {"A2B10G10R10", F::RGB10A2_UNorm},
        {"L8", F::R8_UNorm},                {"R8", F::R8_UNorm},
        {"L16", F::R16_UNorm},
    };
    for (const auto& k : kFormats) {
        if (f == k.first || f == std::string("D3DFMT_") + k.first) {
            *format = k.second;
            return true;
        }
    }
    return false;
}

bool StartsWithNoCase(const std::string& text, const char* prefix) {
    return Upper(text.substr(0, std::strlen(prefix))) == prefix;
}

} // namespace

int FxEffect::Impl::OwnedIndex(const std::string& name) const {
    for (std::size_t i = 0; i < owned.size(); ++i)
        if (owned[i].name == name)
            return static_cast<int>(i);
    return -1;
}

int FxEffect::Impl::OwnedReferenceFor(const std::string& resourceName) const {
    const FxParameter* p = doc.FindParameter(resourceName.substr(0, resourceName.find('+')));
    if (p == nullptr)
        return -1;
    const std::string target = AnnotationValue(*p, "RESOURCE");
    return target.empty() ? -1 : OwnedIndex(target);
}

// RW declarations without `Texture` (and without `Resource`) are resources
// of the effect: RWStructuredBuffer < int Count >, RWByteAddressBuffer
// < int Size >, RWTexture2D / RWTexture3D < int Width, Height, Depth;
// string Format; int MipLevels >.
bool FxEffect::Impl::CollectOwned(std::string* error) {
    for (const auto& p : doc.parameters) {
        if (p.klass != FxParameterClass::Other ||
            !(StartsWithNoCase(p.type, "RW") || StartsWithNoCase(p.type, "APPENDSTRUCTUREDBUFFER") ||
              StartsWithNoCase(p.type, "CONSUMESTRUCTUREDBUFFER")))
            continue;
        if (!AnnotationValue(p, "TEXTURE").empty() || !AnnotationValue(p, "RESOURCE").empty())
            continue;
        OwnedResource r;
        r.name = p.name;
        const std::string where = "resource '" + p.name + "': ";
        if (StartsWithNoCase(p.type, "RWBUFFER")) {
            r.kind = OwnedResource::Kind::TypedBuffer;
            r.count = AnnotationUInt(p, "COUNT", 0);
            if (r.count == 0) {
                *error = where + "needs an element count: < int Count = 1024; >";
                return false;
            }
            // RWBuffer<float4> -> R32G32B32A32_FLOAT; `Format` overrides (UNORM data).
            std::string element;
            const auto open = p.type.find('<');
            for (std::size_t i = open == std::string::npos ? p.type.size() : open + 1;
                 i < p.type.size() && p.type[i] != '>'; ++i)
                if (!std::isspace(static_cast<unsigned char>(p.type[i])))
                    element += p.type[i];
            const std::string format = AnnotationValue(p, "FORMAT");
            if (!format.empty() ? !OwnedFormat(format, &r.format) : !TypedFormat(element, &r.format)) {
                *error = where + (format.empty()
                                      ? "element type '" + element + "' needs 1, 2 or 4 "
                                        "components of float / int / uint (or a Format annotation)"
                                      : "unsupported Format \"" + format + "\"");
                return false;
            }
        } else if (StartsWithNoCase(p.type, "RWSTRUCTUREDBUFFER") ||
                   StartsWithNoCase(p.type, "APPENDSTRUCTUREDBUFFER") ||
                   StartsWithNoCase(p.type, "CONSUMESTRUCTUREDBUFFER")) {
            r.kind = OwnedResource::Kind::StructuredBuffer;
            r.count = AnnotationUInt(p, "COUNT", 0);
            if (r.count == 0) {
                *error = where + "needs an element count: < int Count = 1024; >";
                return false;
            }
        } else if (StartsWithNoCase(p.type, "RWBYTEADDRESSBUFFER")) {
            r.kind = OwnedResource::Kind::RawBuffer;
            r.count = (AnnotationUInt(p, "SIZE", 0) + 3) & ~3u;
            if (r.count == 0) {
                *error = where + "needs a size in bytes: < int Size = 65536; >";
                return false;
            }
        } else if (StartsWithNoCase(p.type, "RWTEXTURE3D") || StartsWithNoCase(p.type, "RWTEXTURE2D")) {
            if (StartsWithNoCase(p.type, "RWTEXTURE2DARRAY")) {
                *error = where + "RWTexture2DArray must name a cube RENDERCOLORTARGET: "
                                 "< string Texture = \"MyCube\"; >";
                return false;
            }
            const bool volume = StartsWithNoCase(p.type, "RWTEXTURE3D");
            r.kind = volume ? OwnedResource::Kind::Texture3D : OwnedResource::Kind::Texture2D;
            r.width = AnnotationUInt(p, "WIDTH", 0);
            r.height = AnnotationUInt(p, "HEIGHT", 0);
            r.depth = volume ? AnnotationUInt(p, "DEPTH", 0) : 1;
            r.mipLevels = (std::max)(1u, AnnotationUInt(p, "MIPLEVELS", 1));
            if (r.width == 0 || r.height == 0 || r.depth == 0) {
                *error = where + (volume ? "needs < int Width; int Height; int Depth; > (or "
                                           "string Texture naming a RENDERCOLORTARGET)"
                                         : "needs < int Width; int Height; > or string Texture "
                                           "naming a RENDERCOLORTARGET");
                return false;
            }
            const std::string format = AnnotationValue(p, "FORMAT");
            if (!format.empty() && !OwnedFormat(format, &r.format)) {
                *error = where + "unsupported Format \"" + format + "\"";
                return false;
            }
        } else {
            continue; // other RW types: reported when a shader uses them
        }
        owned.push_back(std::move(r));
    }
    return true;
}

bool FxEffect::Impl::CreateOwned(std::string* error) {
    for (auto& r : owned) {
        if (!r.used)
            continue;
        const std::string where = "resource '" + r.name + "': ";
        if (r.kind == OwnedResource::Kind::StructuredBuffer || r.kind == OwnedResource::Kind::RawBuffer ||
            r.kind == OwnedResource::Kind::TypedBuffer) {
            rhi::BufferDesc bd;
            const bool structured = r.kind == OwnedResource::Kind::StructuredBuffer;
            if (structured && r.stride == 0) {
                *error = where + "structure size unknown";
                return false;
            }
            bd.size = structured ? static_cast<std::size_t>(r.count) * r.stride : r.count;
            if (r.kind == OwnedResource::Kind::TypedBuffer) {
                bd.format = r.format;
                bd.size = static_cast<std::size_t>(r.count) * rhi::FormatSize(r.format);
            }
            bd.structureStride = structured ? r.stride : 0;
            bd.counter = r.counter;
            bd.bindFlags = rhi::BindShaderResource | rhi::BindUnorderedAccess |
                           (r.streamOutput ? rhi::BindStreamOutput : 0u) |
                           (r.indirectArgs ? rhi::BindIndirectArgs : 0u) |
                           (r.streamOutput ? rhi::BindVertex : 0u);
            std::vector<std::uint8_t> zeros(bd.size, 0);
            r.buffer = device->CreateBuffer(bd, zeros.data());
            if (r.buffer == nullptr) {
                *error = where + "the device could not create the buffer";
                return false;
            }
        } else {
            rhi::TextureDesc td;
            td.kind = r.kind == OwnedResource::Kind::Texture3D ? rhi::TextureKind::Volume
                                                                : rhi::TextureKind::Tex2D;
            td.width = r.width;
            td.height = r.height;
            td.depth = r.depth;
            td.mipLevels = r.mipLevels;
            td.format = r.format;
            td.bindFlags = rhi::BindShaderResource | rhi::BindUnorderedAccess;
            r.texture = device->CreateTexture(td, nullptr, 0);
            if (r.texture == nullptr || (r.texture->Desc().bindFlags & rhi::BindUnorderedAccess) == 0) {
                *error = where + "the GPU cannot create a writable texture of this size / format";
                return false;
            }
        }
    }
    return true;
}

// "SV_Position.xyzw; TEXCOORD0.xy; $SKIP.x" into buffer `slot`; "1:..." names
// the geometry shader's stream.
bool FxEffect::Impl::ParseStreamOutput(const std::string& declaration, std::uint32_t slot,
                                       PassData* data, std::string* error) {
    const std::size_t before = data->streamOutput.size();
    std::stringstream in(declaration);
    std::string item;
    while (std::getline(in, item, ';')) {
        std::string text;
        for (char c : item)
            if (!std::isspace(static_cast<unsigned char>(c)))
                text += c;
        if (text.empty())
            continue;
        const auto colon = text.find(':');
        std::uint8_t stream = 0;
        if (colon != std::string::npos) {
            const std::string number = text.substr(0, colon);
            if (number.size() != 1 || number[0] < '0' || number[0] > '3') {
                *error = "stream output: streams are 0..3 (\"" + item + "\")";
                return false;
            }
            stream = static_cast<std::uint8_t>(number[0] - '0');
            text = text.substr(colon + 1);
        }
        std::string name = text, mask;
        const auto dot = text.find('.');
        if (dot != std::string::npos) {
            name = text.substr(0, dot);
            mask = Upper(text.substr(dot + 1));
        }
        rhi::StreamOutputElement e;
        if (mask.empty()) {
            e.startComponent = 0;
            e.componentCount = 4;
        } else {
            const std::string order = "XYZW";
            const auto first = order.find(mask[0]);
            if (first == std::string::npos || order.find(mask) != first || mask.size() > 4) {
                *error = "stream output: component mask must be contiguous (\"" + item + "\")";
                return false;
            }
            e.startComponent = static_cast<std::uint8_t>(first);
            e.componentCount = static_cast<std::uint8_t>(mask.size());
        }
        if (Upper(name) != "$SKIP") {
            std::size_t digits = name.size();
            while (digits > 0 && std::isdigit(static_cast<unsigned char>(name[digits - 1])))
                --digits;
            const std::uint32_t index =
                digits < name.size() ? static_cast<std::uint32_t>(std::stoul(name.substr(digits))) : 0;
            data->streamOutputSemantics.push_back(std::make_unique<std::string>(name.substr(0, digits)));
            e.semantic = data->streamOutputSemantics.back()->c_str();
            e.semanticIndex = index;
        }
        e.stream = stream;
        e.slot = static_cast<std::uint8_t>(slot);
        data->streamOutput.push_back(e);
        data->streamOutputStrides[slot] += 4u * e.componentCount;
    }
    if (data->streamOutput.size() == before) {
        *error = "stream output: empty declaration";
        return false;
    }
    return true;
}

// `RWTexture2D<float4> Out < string Texture = "OutMap"; >;` writes the
// texture parameter OutMap (a RENDERCOLORTARGET of the effect; a cube with
// RWTexture2DArray), `< string Resource = "X"; >` or no annotation an
// effect-owned resource.
bool FxEffect::Impl::UavTargetFor(const std::string& resourceName, PassData::UavSlot* slot,
                                  std::string* error) {
    const std::string name = resourceName.substr(0, resourceName.find('+'));
    const FxParameter* rw = doc.FindParameter(name);
    if (rw == nullptr) {
        *error = "'" + name + "' is not declared at file scope";
        return false;
    }
    const std::string target = AnnotationValue(*rw, "TEXTURE");
    slot->array = StartsWithNoCase(rw->type, "RWTEXTURE2DARRAY");
    if (target.empty()) {
        const std::string alias = AnnotationValue(*rw, "RESOURCE");
        slot->owned = OwnedIndex(alias.empty() ? name : alias);
        if (slot->owned < 0) {
            *error = "'" + name + "' names no resource: add < string Texture = \"MyRenderTarget\"; > "
                     "or the size annotations of an effect resource";
            return false;
        }
        owned[static_cast<std::size_t>(slot->owned)].used = true;
        slot->parameter = -1;
        return true;
    }
    slot->mip = AnnotationUInt(*rw, "MIPLEVEL", 0);
    for (std::size_t i = 0; i < doc.parameters.size(); ++i) {
        if (doc.parameters[i].name == target && doc.parameters[i].klass == FxParameterClass::Texture) {
            slot->parameter = static_cast<int>(i);
            return true;
        }
    }
    *error = "'" + name + "': texture parameter '" + target + "' not found";
    return false;
}

const FxParameter* FxEffect::Impl::SamplerParameterFor(const std::string& resourceName) const {
    const std::string name = resourceName.substr(0, resourceName.find('+'));
    const FxParameter* p = doc.FindParameter(name);
    return p != nullptr && p->klass == FxParameterClass::Sampler ? p : nullptr;
}

bool FxEffect::Impl::BindStage(const FxShaderCall& call, rhi::ShaderStage stage,
                               const std::string& source,
                               const std::map<std::string, std::string>& entries,
                               std::map<std::string, std::shared_ptr<CompiledShader>>* cache,
                               StageBinding* binding, std::string* error,
                               std::vector<PassData::UavSlot>* uavs) {
    const std::string target = CompileTarget(call.profile, stage, sm6);
    const std::string entry = entries.at(CallKey(call));
    const std::string key = target + "|" + entry;
    auto found = cache->find(key);
    if (found == cache->end()) {
        if (RequiredShaderModel(target) > device->MaxShaderModel()) {
            char message[256];
            const std::uint32_t have = device->MaxShaderModel();
            std::snprintf(message, sizeof(message),
                          "%s needs shader model %u.%u but the %s device supports %u.%u%s",
                          call.profile.c_str(), RequiredShaderModel(target) >> 4,
                          RequiredShaderModel(target) & 0xF, device->Description(), have >> 4,
                          have & 0xF,
                          device->GetBackend() == rhi::Backend::D3D11
                              ? " (SM6 effects require --renderer=dx12)"
                              : "");
            *error = message;
            return false;
        }
        rhi::ShaderCompileRequest request;
        request.source = source.data();
        request.length = source.size();
        request.sourceName = sourceName.c_str();
        request.entryPoint = entry.c_str();
        request.target = target.c_str();
        request.legacySyntax = !sm6;
        request.hlslVersion = options.hlslVersion;
        rhi::ShaderCompileResult result;
        bool compiledOk = false;
        auto pre = precompiled.find(key);
        if (pre != precompiled.end()) { // compiled in parallel by Compile()
            compiledOk = pre->second.first;
            result = std::move(pre->second.second);
            precompiled.erase(pre);
        } else {
            compiledOk = rhi::CompileShaderEx(request, &result);
        }
        if (!compiledOk) {
            *error = call.function + " (" + target + "):\n" +
                     (sm6 ? result.messages // DXC already quotes the source line
                          : AddSourceExcerpts(result.messages, sourceName, originalSource));
            return false;
        }
        if (!result.messages.empty())
            warnings.push_back(call.function + " (" + target + "): " + result.messages);
        auto compiled = std::make_shared<CompiledShader>();
        std::string reflectError;
        if (!rhi::ReflectShader(result.bytecode, &compiled->reflection, &reflectError)) {
            *error = call.function + ": reflection failed: " + reflectError;
            return false;
        }
        const std::uint32_t textureLimit =
            stage == rhi::ShaderStage::Vertex ? rhi::kMaxVertexTextures : rhi::kMaxPixelTextures;
        const bool compute = stage == rhi::ShaderStage::Compute;
        for (const auto& r : compiled->reflection.resources) {
            std::string problem;
            if (r.space != 0)
                problem = "register space " + std::to_string(r.space) + " is not supported";
            else if (r.kind == rhi::ShaderResourceKind::ConstantBuffer && r.bindPoint != 0)
                problem = "only one constant buffer (b0 or globals) is supported";
            else if ((r.kind == rhi::ShaderResourceKind::Texture ||
                      r.kind == rhi::ShaderResourceKind::Sampler ||
                      r.kind == rhi::ShaderResourceKind::BufferSrv) &&
                     r.bindPoint + r.bindCount >
                         (r.kind == rhi::ShaderResourceKind::Sampler
                              ? (std::min)(textureLimit, rhi::kMaxSamplers)
                              : textureLimit))
                problem = "slot " + std::to_string(r.bindPoint) + " exceeds the " +
                          std::to_string(textureLimit) + " slots of this stage";
            else if ((r.kind == rhi::ShaderResourceKind::UavTexture ||
                      r.kind == rhi::ShaderResourceKind::UavBuffer) && !compute && r.bindPoint == 0)
                problem = "u0 belongs to render target 0: declare graphics-stage RW resources with "
                          "register(u1) or higher";
            else if ((r.kind == rhi::ShaderResourceKind::UavTexture ||
                      r.kind == rhi::ShaderResourceKind::UavBuffer) &&
                     r.bindPoint + r.bindCount > rhi::kMaxComputeUavs)
                problem = "slot u" + std::to_string(r.bindPoint) + " exceeds u0..u" +
                          std::to_string(rhi::kMaxComputeUavs - 1);
            else if (r.kind == rhi::ShaderResourceKind::BufferSrv && OwnedReferenceFor(r.name) < 0)
                problem = "a StructuredBuffer / ByteAddressBuffer must name the effect resource it "
                          "reads: < string Resource = \"MyBuffer\"; >";
            else if (r.kind == rhi::ShaderResourceKind::Other)
                problem = "this kind of resource is not supported in effects";
            if (!problem.empty()) {
                *error = call.function + ": resource '" + r.name + "': " + problem;
                return false;
            }
        }
        if (compiled->reflection.globalsSize > kMaxConstantBytes) {
            *error = call.function + ": constants use " +
                     std::to_string(compiled->reflection.globalsSize) + " bytes (limit " +
                     std::to_string(kMaxConstantBytes) + ")";
            return false;
        }
        compiled->shader = device->CreateShader(stage, result.bytecode.data(),
                                                result.bytecode.size());
        if (compiled->shader == nullptr) {
            *error = call.function + ": the device rejected the shader bytecode";
            return false;
        }
        found = cache->emplace(key, std::move(compiled)).first;
    }

    binding->compiled = found->second;
    const auto& reflection = found->second->reflection;
    for (const auto& variable : reflection.globals) {
        int index = variable.name == kAlphaTestVariable ? kAlphaTestParameter : -1;
        for (std::size_t i = 0; i < doc.parameters.size(); ++i) {
            if (doc.parameters[i].name == variable.name) {
                index = static_cast<int>(i);
                break;
            }
        }
        binding->variableParameter.push_back(index);
    }
    for (const auto& r : reflection.resources) {
        // Structure size of an effect-owned structured buffer (both the
        // writing and the reading declarations report it).
        if (r.structureStride != 0 && (r.kind == rhi::ShaderResourceKind::UavBuffer ||
                                       r.kind == rhi::ShaderResourceKind::BufferSrv)) {
            int index = r.kind == rhi::ShaderResourceKind::BufferSrv ? OwnedReferenceFor(r.name) : -1;
            if (index < 0) {
                const FxParameter* rw = doc.FindParameter(r.name);
                const std::string alias = rw != nullptr ? AnnotationValue(*rw, "RESOURCE") : "";
                index = OwnedIndex(alias.empty() ? r.name : alias);
            }
            if (index >= 0) {
                auto& o = owned[static_cast<std::size_t>(index)];
                if (o.stride != 0 && o.stride != r.structureStride) {
                    *error = call.function + ": '" + r.name + "' reads '" + o.name +
                             "' with a different structure size";
                    return false;
                }
                o.stride = r.structureStride;
            }
        }
        for (std::uint32_t k = 0; k < r.bindCount; ++k) {
            const int ownedRef = (r.kind == rhi::ShaderResourceKind::Texture ||
                                  r.kind == rhi::ShaderResourceKind::BufferSrv)
                                     ? OwnedReferenceFor(r.name)
                                     : -1;
            if (ownedRef >= 0) {
                owned[static_cast<std::size_t>(ownedRef)].used = true;
                binding->owned.push_back({r.bindPoint + k, ownedRef});
            } else if (r.kind == rhi::ShaderResourceKind::Texture) {
                int parameter = TextureParameterFor(r.name);
                // `Texture2D X : register(tN);` without a semantic names a host
                // slot (MME `register(sN)` convention): leave it to the host.
                if (parameter >= 0) {
                    const auto& tp = doc.parameters[static_cast<std::size_t>(parameter)];
                    if (tp.klass == FxParameterClass::Texture && tp.semantic.empty() &&
                        !tp.registerHint.empty() && tp.initializer.empty() &&
                        r.bindPoint + k < rhi::kHostTextureSlots)
                        parameter = -1;
                }
                binding->textures.push_back({r.bindPoint + k, parameter});
            } else if (r.kind == rhi::ShaderResourceKind::Sampler) {
                StageBinding::SamplerSlot slot{r.bindPoint + k, {}};
                const FxParameter* p = SamplerParameterFor(r.name);
                if (p != nullptr && !p->samplerStates.empty()) {
                    std::string textureName;
                    BuildSamplerDesc(p->samplerStates, &slot.desc, &textureName, &warnings);
                } else {
                    slot.inherit = true;
                }
                if (r.comparisonSampler)
                    slot.desc.comparisonEnable = true;
                binding->samplers.push_back(slot);
            } else if ((r.kind == rhi::ShaderResourceKind::UavTexture ||
                        r.kind == rhi::ShaderResourceKind::UavBuffer) && uavs != nullptr) {
                std::string uavError;
                PassData::UavSlot slot{r.bindPoint + k, -1};
                if (!UavTargetFor(r.name, &slot, &uavError)) {
                    *error = call.function + ": " + uavError;
                    return false;
                }
                if (slot.owned >= 0) {
                    const auto kind = owned[static_cast<std::size_t>(slot.owned)].kind;
                    const bool buffer = r.typedBuffer ? kind == OwnedResource::Kind::TypedBuffer
                                                      : kind == OwnedResource::Kind::StructuredBuffer ||
                                                            kind == OwnedResource::Kind::RawBuffer;
                    const bool matches =
                        r.kind == rhi::ShaderResourceKind::UavBuffer
                            ? buffer
                            : (r.uavDimension == rhi::UavDimension::Texture3D
                                   ? kind == OwnedResource::Kind::Texture3D
                                   : kind == OwnedResource::Kind::Texture2D);
                    if (!matches) {
                        *error = call.function + ": '" + r.name + "' does not match the type of '" +
                                 owned[static_cast<std::size_t>(slot.owned)].name + "'";
                        return false;
                    }
                    if (r.counter != 0) {
                        auto& o = owned[static_cast<std::size_t>(slot.owned)];
                        const auto counter = static_cast<rhi::BufferCounter>(r.counter);
                        if (o.counter != rhi::BufferCounter::None && o.counter != counter) {
                            *error = call.function + ": '" + o.name + "' is used both with "
                                     "IncrementCounter and as an append / consume buffer";
                            return false;
                        }
                        o.counter = counter;
                    }
                } else if (r.kind != rhi::ShaderResourceKind::UavTexture ||
                           r.uavDimension == rhi::UavDimension::Texture3D) {
                    *error = call.function + ": '" + r.name + "': a `Texture` annotation can only "
                             "name a RENDERCOLORTARGET for RWTexture2D (2D) / RWTexture2DArray (cube)";
                    return false;
                }
                bool duplicate = false; // the same register seen from another stage
                for (const auto& other : *uavs) {
                    if (other.slot != slot.slot)
                        continue;
                    if (other.parameter != slot.parameter || other.owned != slot.owned ||
                        other.mip != slot.mip) {
                        *error = call.function + ": u" + std::to_string(slot.slot) +
                                 " names different resources in two stages: '" + r.name + "'";
                        return false;
                    }
                    duplicate = true;
                }
                if (!duplicate)
                    uavs->push_back(slot);
            }
        }
    }
    return true;
}

// Iterations / ResetCounter / DispatchIndirect / CopyCount of a compute pass.
bool FxEffect::Impl::ComputeAnnotations(const FxPass& pass, PassData* data, std::string* error) {
    const auto split = [](const std::string& text, char separator) {
        std::vector<std::string> parts;
        std::stringstream in(text);
        std::string item;
        while (std::getline(in, item, separator)) {
            const auto first = item.find_first_not_of(" \t\r\n");
            if (first != std::string::npos)
                parts.push_back(item.substr(first, item.find_last_not_of(" \t\r\n") - first + 1));
        }
        return parts;
    };
    // A buffer by its name, or by an alias declared with `Resource`.
    const auto resolve = [this](const std::string& name) {
        const int index = OwnedIndex(name);
        return index >= 0 ? index : OwnedReferenceFor(name);
    };
    const auto offsetOf = [](const std::vector<std::string>& parts, std::size_t at) {
        return at < parts.size() ? static_cast<std::uint32_t>(std::strtoul(parts[at].c_str(), nullptr, 0))
                                 : 0u;
    };
    const auto args = [&](const std::string& name, std::uint32_t offset, std::uint32_t bytes,
                          const char* what) {
        const int index = resolve(name);
        if (index < 0 || owned[static_cast<std::size_t>(index)].kind != OwnedResource::Kind::RawBuffer ||
            offset % 4 != 0 ||
            static_cast<std::uint64_t>(offset) + bytes > owned[static_cast<std::size_t>(index)].count) {
            *error = std::string(what) + " needs a RWByteAddressBuffer < int Size; > and an offset "
                     "inside it (multiple of 4): " + name;
            return -1;
        }
        owned[static_cast<std::size_t>(index)].used = true;
        return index;
    };
    for (const auto& a : pass.annotations) {
        const std::string key = Upper(a.name);
        if (key == "ITERATIONS") {
            const auto n = std::strtol(a.value.c_str(), nullptr, 0);
            if (n < 1 || n > 1024) {
                *error = "Iterations must be 1..1024";
                return false;
            }
            data->iterations = static_cast<std::uint32_t>(n);
        } else if (key == "RESETCOUNTER") {
            for (const auto& name : split(a.value, ',')) {
                const int index = resolve(name);
                std::uint32_t bits = 0;
                for (const auto& u : data->uavs)
                    if (index >= 0 && u.owned == index &&
                        owned[static_cast<std::size_t>(index)].counter != rhi::BufferCounter::None)
                        bits |= 1u << u.slot;
                if (bits == 0) {
                    *error = "ResetCounter: '" + name + "' is no counter / append buffer this pass writes";
                    return false;
                }
                data->resetCounters |= bits;
            }
        } else if (key == "DISPATCHINDIRECT") {
            const auto parts = split(a.value, ',');
            if (parts.empty())
                continue;
            data->indirectOffset = offsetOf(parts, 1);
            data->indirectArgs = args(parts[0], data->indirectOffset, 12, "DispatchIndirect");
            if (data->indirectArgs < 0)
                return false;
            owned[static_cast<std::size_t>(data->indirectArgs)].indirectArgs = true;
            for (const auto& u : data->uavs)
                if (u.owned == data->indirectArgs) {
                    *error = "DispatchIndirect: the pass cannot also write '" + parts[0] + "'";
                    return false;
                }
            for (const auto& o : data->compute.owned)
                if (o.owned == data->indirectArgs) {
                    *error = "DispatchIndirect: the pass cannot also read '" + parts[0] + "'";
                    return false;
                }
        } else if (key == "COPYCOUNT") {
            for (const auto& copy : split(a.value, ';')) {
                const auto parts = split(copy, ',');
                const int source = parts.size() >= 2 ? resolve(parts[0]) : -1;
                if (source < 0 ||
                    owned[static_cast<std::size_t>(source)].counter == rhi::BufferCounter::None) {
                    *error = "CopyCount = \"Buffer,Target[,offset]\" needs a counter / append buffer "
                             "used by this or an earlier pass: " + copy;
                    return false;
                }
                const std::uint32_t offset = offsetOf(parts, 2);
                const int target = args(parts[1], offset, 4, "CopyCount");
                if (target < 0)
                    return false;
                data->counterCopies.push_back({source, target, offset});
            }
        }
    }
    return true;
}

// Viewports / LayeredTarget / DrawIndirect / Topology / DrawAuto of a drawing pass.
bool FxEffect::Impl::DrawAnnotations(const FxPass& pass, PassData* data, std::string* error) {
    const auto find = [this](const std::string& name) {
        const int index = OwnedIndex(name);
        return index >= 0 ? index : OwnedReferenceFor(name);
    };
    for (const auto& a : pass.annotations) {
        const std::string key = Upper(a.name);
        std::string value = a.value;
        const auto first = value.find_first_not_of(" \t\r\n");
        value = first == std::string::npos
                    ? std::string()
                    : value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
        if (key == "VIEWPORTS") {
            std::stringstream in(value);
            std::string item;
            while (std::getline(in, item, ';')) {
                if (item.find_first_not_of(" \t\r\n") == std::string::npos)
                    continue;
                float v[4];
                if (data->viewportCount >= rhi::kMaxViewports ||
                    std::sscanf(item.c_str(), "%f , %f , %f , %f", &v[0], &v[1], &v[2], &v[3]) != 4 ||
                    v[2] <= 0 || v[3] <= 0) {
                    *error = "Viewports = \"x,y,w,h; ...\" takes up to 8 rectangles as fractions of "
                             "the render target";
                    return false;
                }
                std::copy(v, v + 4, data->viewports[data->viewportCount++]);
            }
        } else if (key == "LAYEREDTARGET") {
            for (std::size_t i = 0; i < doc.parameters.size(); ++i)
                if (doc.parameters[i].name == value &&
                    doc.parameters[i].klass == FxParameterClass::Texture)
                    data->layeredParameter = static_cast<int>(i);
            if (data->layeredParameter < 0) {
                *error = "LayeredTarget names no cube RENDERCOLORTARGET: " + value;
                return false;
            }
        } else if (key == "LAYEREDCLEAR") {
            data->layeredClear = std::strtol(value.c_str(), nullptr, 0) != 0 || Upper(value) == "TRUE";
        } else if (key == "DRAWINDIRECT") {
            const auto comma = value.find(',');
            std::string name = value.substr(0, comma);
            name.erase(name.find_last_not_of(" \t\r\n") + 1);
            data->indirectDrawOffset =
                comma == std::string::npos
                    ? 0u
                    : static_cast<std::uint32_t>(std::strtoul(value.c_str() + comma + 1, nullptr, 0));
            const int index = find(name);
            if (index < 0 || owned[static_cast<std::size_t>(index)].kind != OwnedResource::Kind::RawBuffer ||
                data->indirectDrawOffset % 4 != 0 ||
                static_cast<std::uint64_t>(data->indirectDrawOffset) + 16 >
                    owned[static_cast<std::size_t>(index)].count) {
                *error = "DrawIndirect needs a RWByteAddressBuffer < int Size; > holding 4 uints at "
                         "the offset: " + value;
                return false;
            }
            owned[static_cast<std::size_t>(index)].used = true;
            owned[static_cast<std::size_t>(index)].indirectArgs = true;
            data->indirectDraw = index;
        } else if (key == "TOPOLOGY") {
            const std::string name = Upper(value);
            const std::pair<const char*, rhi::Topology> topologies[] = {
                {"POINTLIST", rhi::Topology::PointList},
                {"LINELIST", rhi::Topology::LineList},
                {"LINESTRIP", rhi::Topology::LineStrip},
                {"TRIANGLELIST", rhi::Topology::TriangleList},
                {"TRIANGLESTRIP", rhi::Topology::TriangleStrip}};
            for (const auto& [text, topology] : topologies)
                if (name == text)
                    data->drawTopology = static_cast<int>(topology);
            if (data->drawTopology == 0) {
                *error = "unknown Topology: " + value;
                return false;
            }
        } else if (key == "DRAWAUTO") {
            const int index = find(value);
            if (index < 0 || !owned[static_cast<std::size_t>(index)].streamOutput) {
                *error = "DrawAuto names no buffer that an earlier pass captures with stream output: " +
                         value;
                return false;
            }
            data->capturedDraw = index;
        }
    }
    if (data->capturedDraw >= 0 && data->indirectDraw >= 0) {
        *error = "a pass takes DrawAuto or DrawIndirect, not both";
        return false;
    }
    if (data->capturedDraw >= 0) {
        for (const int target : data->streamOutputTargets)
            if (target == data->capturedDraw) {
                *error = "DrawAuto cannot draw the buffer the pass writes";
                return false;
            }
    }
    return true;
}

bool FxEffect::Impl::Compile(std::string* error) {
    if (!CollectOwned(error))
        return false;
    // One shared source: clean HLSL plus a wrapper per distinct shader call.
    std::string source = sm6 ? ModernizeTypeNames(doc.cleanSource) : doc.cleanSource;
    std::map<std::string, std::string> entries;
    // The alpha test variable is a plain global.  An effect with its own
    // cbuffer has no room for a second one, and a wrapper would lose the
    // [earlydepthstencil] attribute: those keep their shaders as they are.
    static const std::regex noAlphaTest(R"(\bcbuffer\b|\bConstantBuffer\s*<|\bearlydepthstencil\b)");
    alphaTestSupported = !doc.hasConstantBuffer && !std::regex_search(source, noAlphaTest);
    for (const auto& technique : doc.techniques) {
        for (const auto& pass : technique.passes) {
            const FxShaderCall* calls[] = {&pass.vertexShader, &pass.pixelShader,
                                           &pass.geometryShader, &pass.hullShader,
                                           &pass.domainShader, &pass.computeShader};
            for (int stage = 0; stage < 6; ++stage) {
                const FxShaderCall* call = calls[stage];
                if (!call->present() || entries.count(CallKey(*call)) != 0)
                    continue;
                if (entries.empty()) { // errors in generated code must not point into the .fx
                    source += "\n#line 1 \"<MikuDanceStudio entry wrappers>\"\n";
                    if (alphaTestSupported)
                        source += kAlphaTestSource;
                }
                std::string wrapper, entry, wrapError;
                const std::string name = "__mds_entry" + std::to_string(entries.size());
                if (!BuildEntryWrapper(doc, *call, name, &wrapper, &entry, &wrapError,
                                       alphaTestSupported && stage == 1)) {
                    *error = "technique '" + technique.name + "' pass '" + pass.name +
                             "': " + wrapError;
                    return false;
                }
                source += sm6 ? ModernizeTypeNames(wrapper) : wrapper;
                entries.emplace(CallKey(*call), entry);
            }
        }
    }

    // Compile every distinct shader of the effect on worker threads first
    // (FXC is thread-safe; DXC serializes itself); BindStage then picks the
    // results up in pass order, so errors are reported as before.
    {
        struct Job {
            std::string key, target, entry;
        };
        std::vector<Job> jobs;
        std::set<std::string> seen;
        static const rhi::ShaderStage kStages[] = {rhi::ShaderStage::Vertex, rhi::ShaderStage::Pixel,
                                                   rhi::ShaderStage::Geometry, rhi::ShaderStage::Hull,
                                                   rhi::ShaderStage::Domain, rhi::ShaderStage::Compute};
        for (const auto& technique : doc.techniques) {
            for (const auto& pass : technique.passes) {
                const FxShaderCall* calls[] = {&pass.vertexShader, &pass.pixelShader,
                                               &pass.geometryShader, &pass.hullShader,
                                               &pass.domainShader, &pass.computeShader};
                for (int stage = 0; stage < 6; ++stage) {
                    if (!calls[stage]->present())
                        continue;
                    const std::string target = CompileTarget(calls[stage]->profile, kStages[stage], sm6);
                    if (RequiredShaderModel(target) > device->MaxShaderModel())
                        continue; // BindStage reports it
                    const std::string entry = entries.at(CallKey(*calls[stage]));
                    const std::string key = target + "|" + entry;
                    if (seen.insert(key).second)
                        jobs.push_back({key, target, entry});
                }
            }
        }
        if (jobs.size() > 1) {
            std::vector<std::pair<bool, rhi::ShaderCompileResult>> results(jobs.size());
            std::atomic<std::size_t> next{0};
            const auto worker = [&] {
                for (std::size_t i = next++; i < jobs.size(); i = next++) {
                    rhi::ShaderCompileRequest request;
                    request.source = source.data();
                    request.length = source.size();
                    request.sourceName = sourceName.c_str();
                    request.entryPoint = jobs[i].entry.c_str();
                    request.target = jobs[i].target.c_str();
                    request.legacySyntax = !sm6;
                    request.hlslVersion = options.hlslVersion;
                    results[i].first = rhi::CompileShaderEx(request, &results[i].second);
                }
            };
            const unsigned hardware = (std::max)(1u, std::thread::hardware_concurrency());
            const std::size_t threads = (std::min<std::size_t>)(jobs.size(), (std::min)(hardware, 8u));
            std::vector<std::thread> pool;
            for (std::size_t i = 1; i < threads; ++i)
                pool.emplace_back(worker);
            worker();
            for (auto& t : pool)
                t.join();
            for (std::size_t i = 0; i < jobs.size(); ++i)
                precompiled.emplace(jobs[i].key, std::move(results[i]));
        }
    }

    std::map<std::string, std::shared_ptr<CompiledShader>> cache;
    passes.resize(doc.techniques.size());
    for (std::size_t t = 0; t < doc.techniques.size(); ++t) {
        const auto& technique = doc.techniques[t];
        passes[t].resize(technique.passes.size());
        for (std::size_t p = 0; p < technique.passes.size(); ++p) {
            const auto& pass = technique.passes[p];
            PassData& data = passes[t][p];
            data.states = pass.states;
            data.hasVertexShader = pass.vertexShader.present();
            const std::string where =
                "technique '" + technique.name + "' pass '" + pass.name + "': ";
            std::string stageError;
            if (pass.vertexShader.present() &&
                !BindStage(pass.vertexShader, rhi::ShaderStage::Vertex, source, entries, &cache,
                           &data.stages[0], &stageError, &data.graphicsUavs)) {
                *error = where + stageError;
                return false;
            }
            if (pass.pixelShader.present() &&
                !BindStage(pass.pixelShader, rhi::ShaderStage::Pixel, source, entries, &cache,
                           &data.stages[1], &stageError, &data.graphicsUavs)) {
                *error = where + stageError;
                return false;
            }
            const FxShaderCall* optional[] = {&pass.geometryShader, &pass.hullShader,
                                              &pass.domainShader};
            for (int k = 0; k < 3; ++k) {
                if (optional[k]->present() &&
                    !BindStage(*optional[k], static_cast<rhi::ShaderStage>(2 + k), source, entries,
                               &cache, &data.stages[2 + k], &stageError, &data.graphicsUavs)) {
                    *error = where + stageError;
                    return false;
                }
            }
            if (pass.hullShader.present() != pass.domainShader.present()) {
                *error = where + "a hull shader needs a domain shader and vice versa";
                return false;
            }
            data.hasPixelShader = pass.pixelShader.present();
            if (!pass.computeShader.present()) {
                for (const auto& a : pass.annotations) {
                    if (Upper(a.name) != "RESETCOUNTER")
                        continue;
                    std::stringstream in(a.value);
                    std::string name;
                    while (std::getline(in, name, ',')) {
                        name.erase(std::remove_if(name.begin(), name.end(),
                                                  [](unsigned char c) { return std::isspace(c); }),
                                   name.end());
                        int index = OwnedIndex(name);
                        if (index < 0)
                            index = OwnedReferenceFor(name);
                        if (index < 0 || owned[static_cast<std::size_t>(index)].counter ==
                                             rhi::BufferCounter::None) {
                            *error = where + "ResetCounter: '" + name +
                                     "' is no counter / append buffer used so far";
                            return false;
                        }
                        data.resetAtBegin.push_back(index);
                    }
                }
            }
            if (pass.computeShader.present()) {
                if (!BindStage(pass.computeShader, rhi::ShaderStage::Compute, source, entries, &cache,
                               &data.compute, &stageError, &data.uavs)) {
                    *error = where + stageError;
                    return false;
                }
                if (data.uavs.empty()) {
                    *error = where + "the compute shader writes no RW texture or buffer";
                    return false;
                }
                data.hasCompute = true;
                if (!ComputeAnnotations(pass, &data, &stageError)) {
                    *error = where + stageError;
                    return false;
                }
                for (const auto& a : pass.annotations) {
                    if (Upper(a.name) != "DISPATCH")
                        continue;
                    unsigned x = 0, y = 1, z = 1;
                    std::string value = a.value;
                    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
                        value.erase(value.begin());
                    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
                        value.pop_back();
                    if (!value.empty() && !std::isdigit(static_cast<unsigned char>(value[0]))) {
                        // "ScnMap": one thread per texel of that texture / effect resource.
                        data.dispatchOwned = OwnedIndex(value);
                        for (std::size_t i = 0; i < doc.parameters.size() && data.dispatchOwned < 0; ++i)
                            if (doc.parameters[i].name == value &&
                                doc.parameters[i].klass == FxParameterClass::Texture)
                                data.dispatchParameter = static_cast<int>(i);
                        if (data.dispatchOwned < 0 && data.dispatchParameter < 0) {
                            *error = where + "Dispatch names no texture or effect resource: " + value;
                            return false;
                        }
                        continue;
                    }
                    if (std::sscanf(value.c_str(), "%u , %u , %u", &x, &y, &z) < 1 || x == 0 ||
                        y == 0 || z == 0) {
                        *error = where + "Dispatch annotation must be \"x,y,z\" thread groups or the "
                                         "name of a texture";
                        return false;
                    }
                    data.dispatch[0] = x;
                    data.dispatch[1] = y;
                    data.dispatch[2] = z;
                }
            }
            if (!pass.geometryShader.streamOutput.empty()) {
                std::vector<std::string> targets;
                for (const auto& a : pass.annotations)
                    if (Upper(a.name) == "STREAMOUT") {
                        std::stringstream in(a.value);
                        std::string name;
                        while (std::getline(in, name, ',')) {
                            name.erase(std::remove_if(name.begin(), name.end(),
                                                      [](unsigned char c) { return std::isspace(c); }),
                                       name.end());
                            targets.push_back(name);
                        }
                    }
                std::vector<std::string> declarations{pass.geometryShader.streamOutput};
                declarations.insert(declarations.end(), pass.geometryShader.extraStreamOutputs.begin(),
                                    pass.geometryShader.extraStreamOutputs.end());
                data.rasterizedStream = static_cast<std::uint32_t>(pass.geometryShader.rasterizedStream);
                std::size_t target = 0;
                for (std::uint32_t slot = 0; slot < declarations.size(); ++slot) {
                    if (declarations[slot].empty())
                        continue;
                    const int index = target < targets.size() ? OwnedIndex(targets[target]) : -1;
                    ++target;
                    if (index < 0 ||
                        owned[static_cast<std::size_t>(index)].kind != OwnedResource::Kind::RawBuffer) {
                        *error = where + "ConstructGSWithSO needs the pass annotation string StreamOut = "
                                         "\"Name[,Name...]\" naming one RWByteAddressBuffer < int Size; > "
                                         "per declaration";
                        return false;
                    }
                    if (!ParseStreamOutput(declarations[slot], slot, &data, &stageError)) {
                        *error = where + stageError;
                        return false;
                    }
                    auto& o = owned[static_cast<std::size_t>(index)];
                    o.used = true;
                    o.streamOutput = true;
                    o.captured.clear();
                    for (const auto& e : data.streamOutput)
                        if (e.slot == slot)
                            o.captured.push_back(e);
                    o.capturedStride = data.streamOutputStrides[slot];
                    o.capturedTopology = data.stages[2].compiled->reflection.outputTopology;
                    data.streamOutputTargets[slot] = index;
                }
            }
            if (data.stages[2].compiled != nullptr)
                data.adjacency = data.stages[2].compiled->reflection.adjacencyInput;
            if (data.stages[3].compiled != nullptr)
                data.patchPoints = data.stages[3].compiled->reflection.patchPoints;
            if (!DrawAnnotations(pass, &data, &stageError)) {
                *error = where + stageError;
                return false;
            }
        }
    }
    return CreateOwned(error);
}

bool FxEffect::Impl::ResolveUavs(const std::vector<PassData::UavSlot>& slots, rhi::Texture** textures,
                                 std::uint32_t* mips, rhi::Buffer** buffers, UavFirst* first,
                                 std::string* error) const {
    bool haveFirst = false;
    for (const auto& u : slots) {
        if (u.owned >= 0) {
            const auto& r = owned[static_cast<std::size_t>(u.owned)];
            if (r.buffer != nullptr && (r.buffer->Desc().bindFlags & rhi::BindUnorderedAccess) == 0) {
                if (error != nullptr)
                    *error = "'" + r.name + "' is a stream-output target: on DX11 it can be read by "
                             "compute shaders but not written (use DX12, or copy it into another buffer)";
                return false;
            }
            buffers[u.slot] = r.buffer.get();
            textures[u.slot] = r.texture.get();
            if (!haveFirst) {
                haveFirst = true;
                first->texture = r.texture.get();
                first->elements = r.kind == OwnedResource::Kind::StructuredBuffer ? r.count : r.count / 4;
            }
            continue;
        }
        rhi::Texture* texture = values[static_cast<std::size_t>(u.parameter)].texture;
        const std::string& name = doc.parameters[static_cast<std::size_t>(u.parameter)].name;
        if (texture == nullptr) {
            if (error != nullptr)
                *error = "RW output '" + name + "' has no texture (declare it as RENDERCOLORTARGET)";
            return false;
        }
        if ((texture->Desc().bindFlags & rhi::BindUnorderedAccess) == 0) {
            if (error != nullptr)
                *error = "RW output '" + name + "' cannot be written by a shader: it must "
                         "be a single-sample RENDERCOLORTARGET (no AntiAlias) in a format the GPU can "
                         "write (e.g. \"A8R8G8B8\", \"A16B16G16R16F\", \"A32B32G32R32F\")";
            return false;
        }
        const bool cube = texture->Desc().kind == rhi::TextureKind::Cube;
        if (cube != u.array) {
            if (error != nullptr)
                *error = "RW output '" + name + "': " +
                         (u.array ? "RWTexture2DArray needs a cube texture"
                                  : "a cube texture is written with RWTexture2DArray");
            return false;
        }
        if (u.mip >= texture->Desc().mipLevels) {
            if (error != nullptr)
                *error = "RW output '" + name + "': MipLevel " + std::to_string(u.mip) +
                         " does not exist";
            return false;
        }
        textures[u.slot] = texture;
        mips[u.slot] = u.mip;
        if (!haveFirst) {
            haveFirst = true;
            first->texture = texture;
            first->mip = u.mip;
        }
    }
    return true;
}

void FxEffect::Impl::UploadStage(rhi::Context& context, rhi::ShaderStage stage,
                                 const StageBinding& b) const {
    if (b.compiled == nullptr)
        return;
    const auto& reflection = b.compiled->reflection;
    if (reflection.globalsSize > 0) {
        std::vector<std::uint8_t> bytes((reflection.globalsSize + 15) & ~15u, 0);
        for (std::size_t i = 0; i < reflection.globals.size(); ++i) {
            const int param = b.variableParameter[i];
            if (param >= 0)
                WriteVariable(reflection.globals[i], values[static_cast<std::size_t>(param)], &bytes);
            else if (param == kAlphaTestParameter)
                WriteVariable(reflection.globals[i], alphaTest, &bytes);
        }
        context.SetConstants(stage, 0, reinterpret_cast<const rhi::Float4*>(bytes.data()),
                             static_cast<std::uint32_t>(bytes.size() / 16));
    }
    // A texture that is no effect parameter (e.g. `Texture2D Shadow :
    // register(t0);`) keeps what the host bound to that slot: MMD's
    // self-shadow buffer at s0, like `sampler DefSampler : register(s0)` in MME.
    for (const auto& t : b.textures)
        if (t.parameter >= 0)
            context.SetTexture(stage, t.slot, values[static_cast<std::size_t>(t.parameter)].texture);
    for (const auto& s : b.samplers)
        if (!s.inherit)
            context.SetSampler(stage, s.slot, s.desc);
    for (const auto& o : b.owned) {
        const auto& r = owned[static_cast<std::size_t>(o.owned)];
        if (r.buffer != nullptr)
            context.SetShaderBuffer(stage, o.slot, r.buffer.get());
        else
            context.SetTexture(stage, o.slot, r.texture.get());
    }
}

// ---- FxEffect --------------------------------------------------------------

FxEffect::FxEffect(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
FxEffect::~FxEffect() = default;

std::unique_ptr<FxEffect> FxEffect::LoadFromFile(rhi::Device& device, const std::string& path,
                                                 const FxEffectOptions& options,
                                                 std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error != nullptr)
            *error = "cannot open " + path;
        return nullptr;
    }
    std::ostringstream text;
    text << file.rdbuf();
    return LoadFromMemory(device, text.str(), path, options, error);
}

std::unique_ptr<FxEffect> FxEffect::LoadFromMemory(rhi::Device& device, const std::string& source,
                                                   const std::string& sourceName,
                                                   const FxEffectOptions& options,
                                                   std::string* error) {
    auto impl = std::make_unique<Impl>();
    impl->device = &device;
    impl->options = options;
    impl->sourceName = sourceName;
    impl->originalSource = source;
    std::string scratch;
    std::string& message = error != nullptr ? *error : scratch;

    const bool sm6Raw = SourceMentionsShaderModel6(source);
    std::vector<rhi::ShaderDefine> defines = options.defines;
    defines.push_back({"MDS_EFFECT", "1"});
    if (sm6Raw)
        defines.push_back({"MDS_SM6", "1"});
    else if (SourceMentionsShaderModel4Or5(source))
        defines.push_back({"MDS_SM5", "1"});
    std::string preprocessed, preprocessErrors;
    if (!rhi::PreprocessShader(source.data(), source.size(), sourceName.c_str(), defines, sm6Raw,
                               &preprocessed, &preprocessErrors)) {
        message = sourceName + ": preprocessing failed: " + preprocessErrors;
        return nullptr;
    }
    if (!ParseFx(preprocessed, &impl->doc, &message)) {
        message = sourceName + ": " + message;
        return nullptr;
    }
    impl->sm6 = impl->doc.UsesShaderModel6();
    impl->warnings = impl->doc.warnings;
    if (impl->sm6) {
        std::string dxcError;
        if (!rhi::DxcAvailable(&dxcError)) {
            message = sourceName + ": SM6 effect: " + dxcError;
            return nullptr;
        }
        if (device.MaxShaderModel() < 0x60) {
            message = sourceName + ": SM6 effect needs DX12 with shader model 6.0 support (" +
                      device.Description() + ")";
            return nullptr;
        }
    }

    impl->values.resize(impl->doc.parameters.size());
    for (std::size_t i = 0; i < impl->doc.parameters.size(); ++i)
        impl->values[i].data = impl->doc.parameters[i].defaultValue;

    if (!impl->Compile(&message)) {
        message = sourceName + ": " + message;
        return nullptr;
    }
    return std::unique_ptr<FxEffect>(new FxEffect(std::move(impl)));
}

const FxDocument& FxEffect::Document() const {
    return impl_->doc;
}

bool FxEffect::UsesShaderModel6() const {
    return impl_->sm6;
}

const std::vector<std::string>& FxEffect::Warnings() const {
    return impl_->warnings;
}

int FxEffect::FindParameter(const std::string& name) const {
    const auto& params = impl_->doc.parameters;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (params[i].name == name)
            return static_cast<int>(i);
    }
    return -1;
}

int FxEffect::FindParameterBySemantic(const std::string& semantic) const {
    const std::string wanted = Upper(semantic);
    const auto& params = impl_->doc.parameters;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (params[i].semantic == wanted)
            return static_cast<int>(i);
    }
    return -1;
}

bool FxEffect::SetFloats(int parameter, const float* values, std::uint32_t count) {
    if (parameter < 0 || static_cast<std::size_t>(parameter) >= impl_->values.size())
        return false;
    auto& v = impl_->values[static_cast<std::size_t>(parameter)];
    v.data.assign(values, values + count);
    v.integer = false;
    return true;
}

bool FxEffect::SetInts(int parameter, const std::int32_t* values, std::uint32_t count) {
    if (parameter < 0 || static_cast<std::size_t>(parameter) >= impl_->values.size())
        return false;
    auto& v = impl_->values[static_cast<std::size_t>(parameter)];
    v.data.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
        v.data[i] = static_cast<float>(values[i]);
    v.integer = true;
    return true;
}

bool FxEffect::SetBool(int parameter, bool value) {
    const std::int32_t i = value ? 1 : 0;
    return SetInts(parameter, &i, 1);
}

bool FxEffect::SetMatrix(int parameter, const float rowMajor4x4[16]) {
    return SetFloats(parameter, rowMajor4x4, 16);
}

bool FxEffect::SetMatrixArray(int parameter, const float* rowMajor4x4, std::uint32_t count) {
    return SetFloats(parameter, rowMajor4x4, count * 16);
}

bool FxEffect::SetTexture(int parameter, rhi::Texture* texture) {
    if (parameter < 0 || static_cast<std::size_t>(parameter) >= impl_->values.size())
        return false;
    impl_->values[static_cast<std::size_t>(parameter)].texture = texture;
    return true;
}

bool FxEffect::GetFloats(int parameter, float* values, std::uint32_t count) const {
    if (parameter < 0 || static_cast<std::size_t>(parameter) >= impl_->values.size())
        return false;
    const auto& v = impl_->values[static_cast<std::size_t>(parameter)].data;
    for (std::uint32_t i = 0; i < count; ++i)
        values[i] = i < v.size() ? v[i] : 0.0f;
    return true;
}

std::uint32_t FxEffect::TechniqueCount() const {
    return static_cast<std::uint32_t>(impl_->doc.techniques.size());
}

int FxEffect::FindTechnique(const std::string& name) const {
    const auto& techniques = impl_->doc.techniques;
    for (std::size_t i = 0; i < techniques.size(); ++i) {
        if (techniques[i].name == name)
            return static_cast<int>(i);
    }
    return -1;
}

std::uint32_t FxEffect::PassCount(std::uint32_t technique) const {
    return technique < impl_->passes.size()
               ? static_cast<std::uint32_t>(impl_->passes[technique].size())
               : 0;
}

std::vector<std::pair<std::string, std::uint32_t>> FxEffect::PassVertexInputs(
    std::uint32_t technique, std::uint32_t pass) const {
    std::vector<std::pair<std::string, std::uint32_t>> inputs;
    if (technique >= impl_->passes.size() || pass >= impl_->passes[technique].size())
        return inputs;
    const auto& compiled = impl_->passes[technique][pass].stages[0].compiled;
    if (compiled == nullptr)
        return inputs;
    for (const auto& in : compiled->reflection.inputs)
        if (!in.systemValue)
            inputs.emplace_back(in.semantic, in.index);
    return inputs;
}

int FxEffect::PassInputType(std::uint32_t technique, std::uint32_t pass, const char* semantic,
                            std::uint32_t index) const {
    if (technique >= impl_->passes.size() || pass >= impl_->passes[technique].size())
        return -1;
    const auto& compiled = impl_->passes[technique][pass].stages[0].compiled;
    if (compiled == nullptr)
        return -1;
    for (const auto& in : compiled->reflection.inputs)
        if (!in.systemValue && in.index == index && Upper(in.semantic) == semantic)
            return in.componentType;
    return -1;
}

bool FxEffect::PassHasStage(std::uint32_t technique, std::uint32_t pass,
                            rhi::ShaderStage stage) const {
    const int k = static_cast<int>(stage);
    return k >= 0 && k < rhi::kShaderStageCount && technique < impl_->passes.size() &&
           pass < impl_->passes[technique].size() &&
           impl_->passes[technique][pass].stages[k].compiled != nullptr;
}

void FxEffect::SetVertexLayout(const std::vector<rhi::VertexElement>& layout) {
    impl_->layout = layout;
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto& e : layout) {
        for (const char* s = e.semantic; s != nullptr && *s != '\0'; ++s)
            HashInto(&hash, *s);
        HashInto(&hash, e.semanticIndex);
        HashInto(&hash, e.format);
        HashInto(&hash, e.offset);
        HashInto(&hash, e.stream);
    }
    impl_->layoutHash = hash;
}

void FxEffect::SetHostAlphaTest(bool enable, rhi::Compare function, float reference) {
    impl_->hostExtras.alphaTestEnable = enable;
    impl_->hostExtras.alphaFunc = function;
    impl_->hostExtras.alphaRef = reference;
}

bool FxEffect::PassNeedsAdjacency(std::uint32_t technique, std::uint32_t pass) const {
    return technique < impl_->passes.size() && pass < impl_->passes[technique].size() &&
           impl_->passes[technique][pass].adjacency;
}

std::uint32_t FxEffect::PassPatchPoints(std::uint32_t technique, std::uint32_t pass) const {
    return technique < impl_->passes.size() && pass < impl_->passes[technique].size()
               ? impl_->passes[technique][pass].patchPoints
               : 0u;
}

bool FxEffect::PassHasCompute(std::uint32_t technique, std::uint32_t pass) const {
    if (technique >= impl_->passes.size() || pass >= impl_->passes[technique].size())
        return false;
    const PassData& data = impl_->passes[technique][pass];
    return data.hasCompute || !data.graphicsUavs.empty() || !data.resetAtBegin.empty() ||
           data.layeredClear;
}

std::vector<int> FxEffect::PassComputeOutputs(std::uint32_t technique, std::uint32_t pass) const {
    std::vector<int> out;
    if (PassHasCompute(technique, pass))
        for (const auto* list : {&impl_->passes[technique][pass].uavs,
                                 &impl_->passes[technique][pass].graphicsUavs})
            for (const auto& u : *list)
                if (u.parameter >= 0)
                    out.push_back(u.parameter);
    return out;
}

bool FxEffect::PassHasStreamOutput(std::uint32_t technique, std::uint32_t pass) const {
    return technique < impl_->passes.size() && pass < impl_->passes[technique].size() &&
           std::any_of(std::begin(impl_->passes[technique][pass].streamOutputTargets),
                       std::end(impl_->passes[technique][pass].streamOutputTargets),
                       [](int target) { return target >= 0; });
}

void FxEffect::BeginStreamOutput() {
    impl_->streamOutputAppend = false;
}

bool FxEffect::DispatchPass(rhi::Context& context, std::uint32_t technique, std::uint32_t pass,
                            std::string* error, const rhi::HostSlots* host) {
    if (!PassHasCompute(technique, pass))
        return true;
    const PassData& data = impl_->passes[technique][pass];
    for (const int index : data.resetAtBegin)
        context.ResetCounter(impl_->owned[static_cast<std::size_t>(index)].buffer.get());
    if (data.layeredClear && data.layeredParameter >= 0)
        context.ClearLayeredTarget(
            impl_->values[static_cast<std::size_t>(data.layeredParameter)].texture, 0);
    if (!data.hasCompute)
        return true;
    const StageBinding& b = data.compute;
    const auto& reflection = b.compiled->reflection;
    rhi::ComputeDispatch d;
    d.shader = b.compiled->shader.get();
    std::vector<std::uint8_t> bytes;
    if (reflection.globalsSize > 0) {
        bytes.assign((reflection.globalsSize + 15) & ~15u, 0);
        for (std::size_t i = 0; i < reflection.globals.size(); ++i) {
            const int param = b.variableParameter[i];
            if (param >= 0)
                WriteVariable(reflection.globals[i], impl_->values[static_cast<std::size_t>(param)], &bytes);
        }
        d.constants = reinterpret_cast<const rhi::Float4*>(bytes.data());
        d.constantCount = static_cast<std::uint32_t>(bytes.size() / 16);
    }
    // As in the other stages, a texture that is no effect parameter keeps what
    // the host bound to that slot (compute has no slots of its own to inherit).
    for (const auto& t : b.textures) {
        if (t.slot >= rhi::kMaxPixelTextures)
            continue;
        if (t.parameter >= 0)
            d.textures[t.slot] = impl_->values[static_cast<std::size_t>(t.parameter)].texture;
        else if (host != nullptr && t.slot < rhi::kHostTextureSlots)
            d.textures[t.slot] = host->textures[t.slot];
    }
    for (const auto& o : b.owned) {
        const auto& r = impl_->owned[static_cast<std::size_t>(o.owned)];
        if (o.slot < rhi::kMaxPixelTextures) {
            d.buffers[o.slot] = r.buffer.get();
            d.textures[o.slot] = r.texture.get();
        }
    }
    for (const auto& s : b.samplers) {
        if (s.slot >= rhi::kMaxSamplers)
            continue;
        d.samplers[s.slot] = s.desc;
        if (s.inherit && host != nullptr) {
            d.samplers[s.slot] = host->samplers[s.slot];
            d.samplers[s.slot].comparisonEnable = s.desc.comparisonEnable;
            d.samplers[s.slot].comparison = s.desc.comparison;
        }
    }
    UavFirst uavFirst;
    if (!impl_->ResolveUavs(data.uavs, d.uavs, d.uavMips, d.uavBuffers, &uavFirst, error))
        return false;
    rhi::Texture* first = uavFirst.texture;
    std::uint32_t firstMip = uavFirst.mip;
    std::uint32_t firstElements = uavFirst.elements;
    if (data.dispatchParameter >= 0 || data.dispatchOwned >= 0) {
        const auto* o = data.dispatchOwned >= 0 ? &impl_->owned[static_cast<std::size_t>(data.dispatchOwned)]
                                                : nullptr;
        rhi::Texture* sized = o != nullptr ? o->texture.get()
                                           : impl_->values[static_cast<std::size_t>(data.dispatchParameter)].texture;
        if (sized != nullptr) {
            first = sized;
            firstMip = 0;
        } else if (o != nullptr) {
            first = nullptr;
            firstElements = o->kind == OwnedResource::Kind::StructuredBuffer ? o->count : o->count / 4;
        } else {
            if (error != nullptr)
                *error = "the Dispatch texture has no texture bound";
            return false;
        }
    }
    if (data.dispatch[0] != 0) {
        std::copy(std::begin(data.dispatch), std::end(data.dispatch), d.groups);
    } else {
        const std::uint32_t tx = (std::max)(1u, reflection.threadGroup[0]);
        const std::uint32_t ty = (std::max)(1u, reflection.threadGroup[1]);
        const std::uint32_t tz = (std::max)(1u, reflection.threadGroup[2]);
        if (first == nullptr) { // a buffer: one thread per element along x
            d.groups[0] = (std::max)(1u, (firstElements + tx - 1) / tx);
            d.groups[1] = d.groups[2] = 1;
        } else {
            const auto& fd = first->Desc();
            const std::uint32_t w = (std::max)(1u, fd.width >> firstMip);
            const std::uint32_t h = (std::max)(1u, fd.height >> firstMip);
            const std::uint32_t z = fd.kind == rhi::TextureKind::Cube     ? 6u
                                    : fd.kind == rhi::TextureKind::Volume ? (std::max)(1u, fd.depth >> firstMip)
                                                                          : 1u;
            d.groups[0] = (w + tx - 1) / tx;
            d.groups[1] = (h + ty - 1) / ty;
            d.groups[2] = (z + tz - 1) / tz;
        }
    }
    d.iterations = data.iterations;
    d.resetCounters = data.resetCounters;
    if (data.indirectArgs >= 0) {
        d.indirectArgs = impl_->owned[static_cast<std::size_t>(data.indirectArgs)].buffer.get();
        d.indirectOffset = data.indirectOffset;
    }
    if (!context.Dispatch(d)) {
        if (error != nullptr)
            *error = "the device could not run the compute shader";
        return false;
    }
    for (const auto& c : data.counterCopies) {
        if (!context.CopyCounter(impl_->owned[static_cast<std::size_t>(c.source)].buffer.get(),
                                 impl_->owned[static_cast<std::size_t>(c.target)].buffer.get(),
                                 c.offset)) {
            if (error != nullptr)
                *error = "the device could not copy the buffer counter";
            return false;
        }
    }
    return true;
}

bool FxEffect::ApplyPass(rhi::Context& context, std::uint32_t technique, std::uint32_t pass,
                         const rhi::PipelineDesc& hostState, std::string* error) {
    if (technique >= impl_->passes.size() || pass >= impl_->passes[technique].size()) {
        if (error != nullptr)
            *error = "technique/pass index out of range";
        return false;
    }
    PassData& data = impl_->passes[technique][pass];
    if (data.hasCompute && !data.hasVertexShader && !data.hasPixelShader) {
        if (error != nullptr)
            error->clear(); // compute-only pass: its work ran at BeginPass, nothing to draw
        return false;
    }
    if (!data.hasVertexShader) {
        if (error != nullptr)
            *error = "passes without a vertex shader (fixed-function vertex processing) are not "
                     "supported on DX11/DX12";
        return false;
    }

    // Field by field: the state structs contain padding bytes.
    std::uint64_t key = impl_->layoutHash;
    const auto& b = hostState.blend;
    const auto& r = hostState.raster;
    const auto& d = hostState.depthStencil;
    for (int v : {static_cast<int>(b.enable), static_cast<int>(b.src), static_cast<int>(b.dst),
                  static_cast<int>(b.op), static_cast<int>(b.separateAlpha),
                  static_cast<int>(b.srcAlpha), static_cast<int>(b.dstAlpha),
                  static_cast<int>(b.opAlpha), static_cast<int>(b.writeMask),
                  static_cast<int>(r.cull), static_cast<int>(r.fill), r.depthBias,
                  static_cast<int>(r.scissor), static_cast<int>(r.multisample),
                  static_cast<int>(d.depthEnable), static_cast<int>(d.depthWrite),
                  static_cast<int>(d.depthFunc), static_cast<int>(d.stencilEnable),
                  static_cast<int>(d.stencilReadMask), static_cast<int>(d.stencilWriteMask),
                  static_cast<int>(d.stencilFunc), static_cast<int>(d.stencilFail),
                  static_cast<int>(d.stencilDepthFail), static_cast<int>(d.stencilPass),
                  static_cast<int>(hostState.topology), static_cast<int>(hostState.renderTargetCount),
                  static_cast<int>(hostState.depthStencilFormat),
                  static_cast<int>(hostState.sampleCount)})
        HashInto(&key, v);
    HashInto(&key, r.slopeScaledDepthBias);
    for (const auto format : hostState.renderTargetFormats)
        HashInto(&key, static_cast<int>(format));

    rhi::PipelineDesc desc = hostState;
    FxPassExtras extras = impl_->hostExtras;
    auto found = data.pipelines.find(key);
    if (found == data.pipelines.end()) {
        std::vector<std::string> stateWarnings;
        ApplyPassStates(data.states, &desc, &extras, &stateWarnings);
        for (auto& w : stateWarnings)
            impl_->warnings.push_back(std::move(w));
        desc.vertexShader = data.stages[0].compiled ? data.stages[0].compiled->shader.get() : nullptr;
        desc.pixelShader = data.stages[1].compiled ? data.stages[1].compiled->shader.get() : nullptr;
        desc.geometryShader = data.stages[2].compiled ? data.stages[2].compiled->shader.get() : nullptr;
        desc.hullShader = data.stages[3].compiled ? data.stages[3].compiled->shader.get() : nullptr;
        desc.domainShader = data.stages[4].compiled ? data.stages[4].compiled->shader.get() : nullptr;
        if (data.drawTopology != 0 && data.indirectDraw >= 0)
            desc.topology = static_cast<rhi::Topology>(data.drawTopology);
        desc.inputLayout = impl_->layout;
        if (data.capturedDraw >= 0) {
            // The captured elements, in order, are the vertex.
            const auto& o = impl_->owned[static_cast<std::size_t>(data.capturedDraw)];
            desc.topology = o.capturedTopology == 1   ? rhi::Topology::PointList
                            : o.capturedTopology == 2 ? rhi::Topology::LineList
                                                      : rhi::Topology::TriangleList;
            desc.inputLayout.clear();
            std::uint32_t offset = 0;
            for (const auto& e : o.captured) {
                if (e.semantic != nullptr) {
                    int type = 0;
                    if (data.stages[0].compiled != nullptr)
                        for (const auto& in : data.stages[0].compiled->reflection.inputs)
                            if (in.index == e.semanticIndex && Upper(in.semantic) == Upper(e.semantic))
                                type = in.componentType;
                    using F = rhi::Format;
                    static const F formats[3][4] = {
                        {F::R32_Float, F::RG32_Float, F::RGB32_Float, F::RGBA32_Float},
                        {F::R32_UInt, F::RG32_UInt, F::RGBA32_UInt, F::RGBA32_UInt},
                        {F::R32_SInt, F::RG32_SInt, F::RGBA32_SInt, F::RGBA32_SInt}};
                    rhi::VertexElement element;
                    element.semantic = e.semantic;
                    element.semanticIndex = e.semanticIndex;
                    element.format = formats[type][e.componentCount - 1];
                    element.offset = offset;
                    element.stream = 0;
                    desc.inputLayout.push_back(element);
                }
                offset += 4u * e.componentCount;
            }
        }
        if (desc.hullShader != nullptr) {
            // Tessellation: every InputPatch-size run of the draw's vertices is
            // a patch (MMD's triangles for 3 control points).
            if (data.patchPoints == 3 && desc.topology != rhi::Topology::TriangleList) {
                if (error != nullptr)
                    *error = "3-control-point patches need triangle geometry";
                return false;
            }
            desc.patchControlPoints = (std::max)(1u, data.patchPoints);
            desc.topology = rhi::Topology::PatchList3;
        }
        if (data.adjacency && desc.hullShader == nullptr) {
            if (desc.topology != rhi::Topology::TriangleList || data.indirectDraw >= 0 ||
                data.capturedDraw >= 0) {
                if (error != nullptr)
                    *error = "triangleadj geometry shaders need the host's triangles";
                return false;
            }
            desc.topology = rhi::Topology::TriangleListAdj;
        }
        if (data.layeredParameter >= 0) {
            const rhi::Texture* target =
                impl_->values[static_cast<std::size_t>(data.layeredParameter)].texture;
            if (target == nullptr || target->Desc().kind != rhi::TextureKind::Cube) {
                if (error != nullptr)
                    *error = "LayeredTarget needs a cube RENDERCOLORTARGET";
                return false;
            }
            desc.renderTargetCount = 1;
            desc.renderTargetFormats[0] = target->Desc().format;
            for (std::uint32_t i = 1; i < rhi::kMaxRenderTargets; ++i)
                desc.renderTargetFormats[i] = rhi::Format::Unknown;
            desc.depthStencilFormat = rhi::Format::D24_UNorm_S8_UInt;
            desc.sampleCount = 1;
        }
        desc.streamOutput = data.streamOutput;
        std::copy(std::begin(data.streamOutputStrides), std::end(data.streamOutputStrides),
                  desc.streamOutputStrides);
        desc.rasterizedStream = data.rasterizedStream;
        // Vertex inputs the geometry does not carry (e.g. TEXCOORD1 on a model
        // without additional UVs) read zeros from the zero stream, as D3D9
        // tolerates; D3D11/12 would reject the layout otherwise.
        if (data.stages[0].compiled != nullptr) {
            for (const auto& in : data.stages[0].compiled->reflection.inputs) {
                if (in.systemValue)
                    continue;
                bool present = false;
                for (const auto& e : desc.inputLayout)
                    present = present || (e.semanticIndex == in.index &&
                                          Upper(e.semantic) == Upper(in.semantic));
                if (present)
                    continue;
                data.fillerSemantics.push_back(std::make_unique<std::string>(in.semantic));
                rhi::VertexElement filler;
                filler.semantic = data.fillerSemantics.back()->c_str();
                filler.semanticIndex = in.index;
                filler.format = rhi::Format::RGBA32_Float;
                filler.offset = 0;
                filler.stream = rhi::kZeroVertexStream;
                desc.inputLayout.push_back(filler);
            }
        }
        auto pipeline = impl_->device->CreatePipeline(desc);
        if (pipeline == nullptr) {
            if (error != nullptr)
                *error = "pipeline creation failed (vertex layout does not match the shader "
                         "inputs, or an invalid state combination)";
            return false;
        }
        found = data.pipelines.emplace(key, std::move(pipeline)).first;
    } else {
        ApplyPassStates(data.states, &desc, &extras, nullptr);
    }
    if (extras.alphaTestEnable && !impl_->alphaTestSupported && !data.warnedAlphaTest) {
        impl_->warnings.push_back("the alpha test is not emulated in effects that use cbuffer or "
                                  "[earlydepthstencil]; use clip() in the pixel shader");
        data.warnedAlphaTest = true;
    }
    impl_->alphaTest.data = {extras.alphaTestEnable ? 1.0f : 0.0f, static_cast<float>(extras.alphaFunc),
                             extras.alphaRef, 0.0f};

    context.SetPipeline(found->second.get());
    if (!data.graphicsUavs.empty()) {
        rhi::GraphicsUavs uavs;
        UavFirst first;
        if (!impl_->ResolveUavs(data.graphicsUavs, uavs.textures, uavs.mips, uavs.buffers, &first,
                                error))
            return false;
        context.SetGraphicsUavs(uavs);
    }
    {
        rhi::DrawOverride draw;
        bool change = false;
        if (data.indirectDraw >= 0) {
            draw.indirectArgs = impl_->owned[static_cast<std::size_t>(data.indirectDraw)].buffer.get();
            draw.indirectOffset = data.indirectDrawOffset;
            change = true;
        }
        if (data.capturedDraw >= 0) {
            const auto& o = impl_->owned[static_cast<std::size_t>(data.capturedDraw)];
            draw.capturedVertices = o.buffer.get();
            draw.capturedStride = o.capturedStride;
            change = true;
        }
        if (data.viewportCount != 0) {
            draw.viewportCount = data.viewportCount;
            std::memcpy(draw.viewports, data.viewports, sizeof(draw.viewports));
            change = true;
        }
        if (data.layeredParameter >= 0) {
            draw.layeredTarget = impl_->values[static_cast<std::size_t>(data.layeredParameter)].texture;
            change = true;
        }
        if (change)
            context.SetDrawOverride(draw);
    }
    {
        rhi::Buffer* targets[rhi::kMaxStreamOutputs] = {};
        bool captures = false;
        for (std::uint32_t i = 0; i < rhi::kMaxStreamOutputs; ++i)
            if (data.streamOutputTargets[i] >= 0) {
                targets[i] = impl_->owned[static_cast<std::size_t>(data.streamOutputTargets[i])].buffer.get();
                captures = true;
            }
        if (captures) {
            context.SetStreamOutputs(targets, rhi::kMaxStreamOutputs, impl_->streamOutputAppend);
            impl_->streamOutputAppend = true; // the pass's later draws append
        }
    }
    if (impl_->zeroStream == nullptr) {
        rhi::BufferDesc zd;
        zd.size = 64;
        zd.bindFlags = rhi::BindVertex;
        const std::uint8_t zeros[64] = {};
        impl_->zeroStream = impl_->device->CreateBuffer(zd, zeros);
    }
    context.SetVertexBuffer(rhi::kZeroVertexStream, impl_->zeroStream.get(), 0, 0);
    if (extras.hasStencilRef)
        context.SetStencilRef(extras.stencilRef);
    if (extras.hasBlendFactor)
        context.SetBlendFactor(extras.blendFactor);
    impl_->UploadStage(context, rhi::ShaderStage::Vertex, data.stages[0]);
    impl_->UploadStage(context, rhi::ShaderStage::Pixel, data.stages[1]);
    for (int k = 2; k < rhi::kShaderStageCount; ++k)
        impl_->UploadStage(context, static_cast<rhi::ShaderStage>(k), data.stages[k]);
    return true;
}

} // namespace mikudancestudio::effect

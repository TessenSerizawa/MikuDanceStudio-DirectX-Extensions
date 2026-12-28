// Effect state translation (see fx_states.hpp).
#include "mikudancestudio/effect/fx_states.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace mikudancestudio::effect {
namespace {

using namespace rhi;

std::string Normalize(std::string text) {
    std::string out;
    for (char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c)))
            out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string StripPrefix(const std::string& value, const char* prefix) {
    const std::size_t n = std::strlen(prefix);
    return value.compare(0, n, prefix) == 0 ? value.substr(n) : value;
}

bool ParseNumber(const std::string& value, double* out) {
    if (value.empty())
        return false;
    char* end = nullptr;
    const char* text = value.c_str();
    double v;
    if (value.size() > 2 && value[0] == '0' && (value[1] == 'X'))
        v = static_cast<double>(std::strtoul(text, &end, 16));
    else
        v = std::strtod(text, &end);
    while (end != nullptr && (*end == 'F' || *end == 'H' || *end == 'U' || *end == 'L'))
        ++end;
    if (end == nullptr || *end != '\0')
        return false;
    *out = v;
    return true;
}

bool ParseBool(const std::string& raw, bool* out) {
    const std::string v = Normalize(raw);
    if (v == "TRUE" || v == "1") {
        *out = true;
        return true;
    }
    if (v == "FALSE" || v == "0") {
        *out = false;
        return true;
    }
    return false;
}

template <typename Enum> struct NamedValue {
    const char* name;
    Enum value;
};

template <typename Enum, std::size_t N>
bool ParseEnum(const std::string& raw, const NamedValue<Enum> (&table)[N], const char* prefix,
               Enum* out) {
    std::string v = StripPrefix(StripPrefix(Normalize(raw), prefix), "_");
    for (const auto& entry : table) {
        if (v == entry.name) {
            *out = entry.value;
            return true;
        }
    }
    double number;
    if (ParseNumber(v, &number)) { // D3D9 numeric enum values
        *out = static_cast<Enum>(static_cast<int>(number));
        return true;
    }
    return false;
}

const NamedValue<Blend> kBlend[] = {
    {"ZERO", Blend::Zero},           {"ONE", Blend::One},
    {"SRCCOLOR", Blend::SrcColor},   {"INVSRCCOLOR", Blend::InvSrcColor},
    {"SRCALPHA", Blend::SrcAlpha},   {"INVSRCALPHA", Blend::InvSrcAlpha},
    {"DESTALPHA", Blend::DestAlpha}, {"INVDESTALPHA", Blend::InvDestAlpha},
    {"DESTCOLOR", Blend::DestColor}, {"INVDESTCOLOR", Blend::InvDestColor},
    {"SRCALPHASAT", Blend::SrcAlphaSat}, {"BLENDFACTOR", Blend::BlendFactor},
    {"INVBLENDFACTOR", Blend::InvBlendFactor},
    // D3D10/11 spellings
    {"SRC_COLOR", Blend::SrcColor},  {"INV_SRC_COLOR", Blend::InvSrcColor},
    {"SRC_ALPHA", Blend::SrcAlpha},  {"INV_SRC_ALPHA", Blend::InvSrcAlpha},
    {"DEST_ALPHA", Blend::DestAlpha}, {"INV_DEST_ALPHA", Blend::InvDestAlpha},
    {"DEST_COLOR", Blend::DestColor}, {"INV_DEST_COLOR", Blend::InvDestColor},
    {"SRC_ALPHA_SAT", Blend::SrcAlphaSat}, {"BLEND_FACTOR", Blend::BlendFactor},
    {"INV_BLEND_FACTOR", Blend::InvBlendFactor},
};
const NamedValue<BlendOp> kBlendOp[] = {
    {"ADD", BlendOp::Add}, {"SUBTRACT", BlendOp::Subtract},
    {"REVSUBTRACT", BlendOp::RevSubtract}, {"REV_SUBTRACT", BlendOp::RevSubtract},
    {"MIN", BlendOp::Min}, {"MAX", BlendOp::Max},
};
const NamedValue<Compare> kCompare[] = {
    {"NEVER", Compare::Never},       {"LESS", Compare::Less},
    {"EQUAL", Compare::Equal},       {"LESSEQUAL", Compare::LessEqual},
    {"LESS_EQUAL", Compare::LessEqual}, {"GREATER", Compare::Greater},
    {"NOTEQUAL", Compare::NotEqual}, {"NOT_EQUAL", Compare::NotEqual},
    {"GREATEREQUAL", Compare::GreaterEqual}, {"GREATER_EQUAL", Compare::GreaterEqual},
    {"ALWAYS", Compare::Always},
};
const NamedValue<StencilOp> kStencilOp[] = {
    {"KEEP", StencilOp::Keep},       {"ZERO", StencilOp::Zero},
    {"REPLACE", StencilOp::Replace}, {"INCRSAT", StencilOp::IncrSat},
    {"INCR_SAT", StencilOp::IncrSat}, {"DECRSAT", StencilOp::DecrSat},
    {"DECR_SAT", StencilOp::DecrSat}, {"INVERT", StencilOp::Invert},
    {"INCR", StencilOp::Incr},       {"DECR", StencilOp::Decr},
};
const NamedValue<Cull> kCull[] = {
    {"NONE", Cull::None}, {"CW", Cull::Clockwise}, {"CCW", Cull::CounterClockwise},
    {"FRONT", Cull::Clockwise}, {"BACK", Cull::CounterClockwise}, // D3D11 names
};
const NamedValue<Fill> kFill[] = {
    {"POINT", Fill::Point}, {"WIREFRAME", Fill::Wireframe}, {"SOLID", Fill::Solid},
};
const NamedValue<Address> kAddress[] = {
    {"WRAP", Address::Wrap},     {"MIRROR", Address::Mirror},
    {"CLAMP", Address::Clamp},   {"BORDER", Address::Border},
    {"MIRRORONCE", Address::MirrorOnce}, {"MIRROR_ONCE", Address::MirrorOnce},
};

// D3DTEXF_* (NONE / POINT / LINEAR / ANISOTROPIC / PYRAMIDALQUAD / GAUSSIANQUAD)
bool ParseTexFilter(const std::string& raw, Filter* filter, bool* none) {
    const std::string v = StripPrefix(Normalize(raw), "D3DTEXF_");
    *none = false;
    if (v == "NONE" || v == "0") {
        *none = true;
        *filter = Filter::Point;
        return true;
    }
    if (v == "POINT" || v == "1") {
        *filter = Filter::Point;
        return true;
    }
    if (v == "LINEAR" || v == "2" || v == "PYRAMIDALQUAD" || v == "GAUSSIANQUAD" ||
        v == "CONVOLUTIONMONO") {
        *filter = Filter::Linear;
        return true;
    }
    if (v == "ANISOTROPIC" || v == "3") {
        *filter = Filter::Anisotropic;
        return true;
    }
    return false;
}

// D3D11_FILTER spelling: MIN_MAG_MIP_LINEAR, MIN_LINEAR_MAG_MIP_POINT,
// ANISOTROPIC, COMPARISON_MIN_MAG_LINEAR_MIP_POINT, ...
bool ParseD3D11Filter(const std::string& raw, SamplerDesc* desc) {
    std::string v = StripPrefix(Normalize(raw), "D3D11_FILTER_");
    v = StripPrefix(v, "D3D12_FILTER_");
    if (v.compare(0, 11, "COMPARISON_") == 0) {
        desc->comparisonEnable = true;
        v = v.substr(11);
    }
    if (v.compare(0, 8, "MINIMUM_") == 0 || v.compare(0, 8, "MAXIMUM_") == 0)
        v = v.substr(8); // min/max reduction: treated as plain filtering
    if (v == "ANISOTROPIC") {
        desc->minFilter = desc->magFilter = desc->mipFilter = Filter::Anisotropic;
        desc->mipmaps = true;
        return true;
    }
    std::vector<Filter*> pending;
    std::size_t start = 0;
    bool any = false;
    while (start <= v.size()) {
        const std::size_t end = (std::min)(v.find('_', start), v.size());
        const std::string part = v.substr(start, end - start);
        if (part == "MIN")
            pending.push_back(&desc->minFilter);
        else if (part == "MAG")
            pending.push_back(&desc->magFilter);
        else if (part == "MIP")
            pending.push_back(&desc->mipFilter);
        else if (part == "POINT" || part == "LINEAR") {
            for (Filter* f : pending)
                *f = part == "POINT" ? Filter::Point : Filter::Linear;
            any = any || !pending.empty();
            pending.clear();
        } else {
            return false;
        }
        start = end + 1;
    }
    desc->mipmaps = true;
    return any;
}

bool ParseFloats(const std::string& raw, float* out, int count) {
    // "float4(1, 0, 0, 1)" / "{1,0,0,1}" / "0xFF000000" (D3DCOLOR ARGB)
    double number;
    if (ParseNumber(Normalize(raw), &number)) {
        const auto argb = static_cast<std::uint32_t>(number);
        if (count == 4) {
            out[0] = ((argb >> 16) & 0xFF) / 255.0f;
            out[1] = ((argb >> 8) & 0xFF) / 255.0f;
            out[2] = (argb & 0xFF) / 255.0f;
            out[3] = ((argb >> 24) & 0xFF) / 255.0f;
        } else {
            out[0] = static_cast<float>(number);
        }
        return true;
    }
    int found = 0;
    const char* p = raw.c_str();
    while (*p != '\0' && found < count) {
        if (std::isdigit(static_cast<unsigned char>(*p)) || *p == '.' ||
            ((*p == '-' || *p == '+') && (std::isdigit(static_cast<unsigned char>(p[1])) || p[1] == '.'))) {
            // Skip digits that are part of a type name like "float4".
            if (p != raw.c_str() && std::isalpha(static_cast<unsigned char>(p[-1]))) {
                ++p;
                continue;
            }
            char* end = nullptr;
            out[found++] = std::strtof(p, &end);
            p = end;
            continue;
        }
        ++p;
    }
    return found == count;
}

std::uint8_t ParseWriteMask(const std::string& raw) {
    double number;
    const std::string v = Normalize(raw);
    if (ParseNumber(v, &number))
        return static_cast<std::uint8_t>(static_cast<int>(number) & 0x0F);
    std::uint8_t mask = 0;
    std::size_t start = 0;
    while (start <= v.size()) {
        const std::size_t end = (std::min)(v.find('|', start), v.size());
        std::string part = StripPrefix(v.substr(start, end - start), "D3DCOLORWRITEENABLE_");
        if (part == "RED")
            mask |= 1;
        else if (part == "GREEN")
            mask |= 2;
        else if (part == "BLUE")
            mask |= 4;
        else if (part == "ALPHA")
            mask |= 8;
        else if (part == "ALL")
            mask |= 0x0F;
        start = end + 1;
    }
    return mask;
}

void Warn(std::vector<std::string>* warnings, const FxStateAssignment& state, const char* why) {
    if (warnings != nullptr)
        warnings->push_back(state.name + " = " + state.value + ": " + why);
}

} // namespace

void ApplyPassStates(const std::vector<FxStateAssignment>& states, PipelineDesc* desc,
                     FxPassExtras* extras, std::vector<std::string>* warnings) {
    for (const auto& st : states) {
        const std::string name = StripPrefix(Normalize(st.name), "D3DRS_");
        bool b = false;
        double number = 0;
        const bool isBool = ParseBool(st.value, &b);
        const bool isNumber = ParseNumber(Normalize(st.value), &number);
        bool ok = true;
        auto& blend = desc->blend;
        auto& ds = desc->depthStencil;
        if (name == "ALPHABLENDENABLE") {
            ok = isBool;
            blend.enable = b;
        } else if (name == "SRCBLEND") {
            ok = ParseEnum(st.value, kBlend, "D3DBLEND", &blend.src);
        } else if (name == "DESTBLEND") {
            ok = ParseEnum(st.value, kBlend, "D3DBLEND", &blend.dst);
        } else if (name == "BLENDOP") {
            ok = ParseEnum(st.value, kBlendOp, "D3DBLENDOP", &blend.op);
        } else if (name == "SEPARATEALPHABLENDENABLE") {
            ok = isBool;
            blend.separateAlpha = b;
        } else if (name == "SRCBLENDALPHA") {
            ok = ParseEnum(st.value, kBlend, "D3DBLEND", &blend.srcAlpha);
        } else if (name == "DESTBLENDALPHA") {
            ok = ParseEnum(st.value, kBlend, "D3DBLEND", &blend.dstAlpha);
        } else if (name == "BLENDOPALPHA") {
            ok = ParseEnum(st.value, kBlendOp, "D3DBLENDOP", &blend.opAlpha);
        } else if (name == "COLORWRITEENABLE") {
            if (!st.index.empty() && st.index != "0")
                Warn(warnings, st, "only render target 0 write mask is used");
            else
                blend.writeMask = ParseWriteMask(st.value);
        } else if (name == "BLENDFACTOR") {
            ok = ParseFloats(st.value, extras->blendFactor, 4);
            extras->hasBlendFactor = ok;
        } else if (name == "ZENABLE") {
            ok = isBool || isNumber;
            ds.depthEnable = isBool ? b : number != 0;
        } else if (name == "ZWRITEENABLE") {
            ok = isBool;
            ds.depthWrite = b;
        } else if (name == "ZFUNC") {
            ok = ParseEnum(st.value, kCompare, "D3DCMP", &ds.depthFunc);
        } else if (name == "STENCILENABLE") {
            ok = isBool;
            ds.stencilEnable = b;
        } else if (name == "STENCILFUNC") {
            ok = ParseEnum(st.value, kCompare, "D3DCMP", &ds.stencilFunc);
        } else if (name == "STENCILPASS") {
            ok = ParseEnum(st.value, kStencilOp, "D3DSTENCILOP", &ds.stencilPass);
        } else if (name == "STENCILFAIL") {
            ok = ParseEnum(st.value, kStencilOp, "D3DSTENCILOP", &ds.stencilFail);
        } else if (name == "STENCILZFAIL") {
            ok = ParseEnum(st.value, kStencilOp, "D3DSTENCILOP", &ds.stencilDepthFail);
        } else if (name == "STENCILMASK") {
            ok = isNumber;
            ds.stencilReadMask = static_cast<std::uint8_t>(static_cast<std::uint32_t>(number));
        } else if (name == "STENCILWRITEMASK") {
            ok = isNumber;
            ds.stencilWriteMask = static_cast<std::uint8_t>(static_cast<std::uint32_t>(number));
        } else if (name == "STENCILREF") {
            ok = isNumber;
            extras->hasStencilRef = ok;
            extras->stencilRef = static_cast<std::uint32_t>(number);
        } else if (name == "CULLMODE") {
            ok = ParseEnum(st.value, kCull, "D3DCULL", &desc->raster.cull);
        } else if (name == "FILLMODE") {
            ok = ParseEnum(st.value, kFill, "D3DFILL", &desc->raster.fill);
        } else if (name == "DEPTHBIAS") {
            // D3D9 depth bias is a float in depth units; D24 has 2^24 steps.
            ok = isNumber;
            desc->raster.depthBias = static_cast<std::int32_t>(number * 16777215.0);
        } else if (name == "SLOPESCALEDEPTHBIAS") {
            ok = isNumber;
            desc->raster.slopeScaledDepthBias = static_cast<float>(number);
        } else if (name == "SCISSORTESTENABLE") {
            ok = isBool;
            desc->raster.scissor = b;
        } else if (name == "MULTISAMPLEANTIALIAS") {
            ok = isBool;
            desc->raster.multisample = b;
        } else if (name == "ALPHATESTENABLE") {
            ok = isBool;
            extras->alphaTestEnable = b;
        } else if (name == "ALPHAFUNC") {
            ok = ParseEnum(st.value, kCompare, "D3DCMP", &extras->alphaFunc);
        } else if (name == "ALPHAREF") {
            ok = isNumber;
            extras->alphaRef = static_cast<float>(number) / 255.0f;
        } else if (name == "LIGHTING" || name == "FOGENABLE" || name == "SPECULARENABLE" ||
                   name == "SHADEMODE" || name == "DITHERENABLE" || name == "POINTSPRITEENABLE" ||
                   name == "NORMALIZENORMALS" || name == "SRGBWRITEENABLE") {
            // Fixed-function state without meaning for programmable passes.
            continue;
        } else {
            Warn(warnings, st, "unsupported state ignored");
            continue;
        }
        if (!ok)
            Warn(warnings, st, "unrecognised value ignored");
    }
}

void BuildSamplerDesc(const std::vector<FxStateAssignment>& states, SamplerDesc* desc,
                      std::string* textureName, std::vector<std::string>* warnings) {
    textureName->clear();
    for (const auto& st : states) {
        const std::string name = StripPrefix(Normalize(st.name), "D3DSAMP_");
        bool ok = true;
        double number = 0;
        const bool isNumber = ParseNumber(Normalize(st.value), &number);
        if (name == "TEXTURE") {
            std::string v = st.value;
            v.erase(std::remove_if(v.begin(), v.end(),
                                   [](char c) {
                                       return c == '<' || c == '>' || c == '(' || c == ')' ||
                                              std::isspace(static_cast<unsigned char>(c));
                                   }),
                    v.end());
            *textureName = v;
        } else if (name == "MINFILTER" || name == "MAGFILTER" || name == "MIPFILTER") {
            Filter filter;
            bool none = false;
            ok = ParseTexFilter(st.value, &filter, &none);
            if (ok && name == "MINFILTER")
                desc->minFilter = filter;
            else if (ok && name == "MAGFILTER")
                desc->magFilter = filter;
            else if (ok) {
                desc->mipFilter = filter;
                desc->mipmaps = !none;
            }
        } else if (name == "FILTER") {
            ok = ParseD3D11Filter(st.value, desc);
        } else if (name == "ADDRESSU") {
            ok = ParseEnum(st.value, kAddress, "D3DTADDRESS", &desc->addressU);
        } else if (name == "ADDRESSV") {
            ok = ParseEnum(st.value, kAddress, "D3DTADDRESS", &desc->addressV);
        } else if (name == "ADDRESSW") {
            ok = ParseEnum(st.value, kAddress, "D3DTADDRESS", &desc->addressW);
        } else if (name == "MAXANISOTROPY") {
            ok = isNumber;
            desc->maxAnisotropy = static_cast<std::uint32_t>(number);
        } else if (name == "MIPMAPLODBIAS" || name == "MIPLODBIAS") {
            ok = isNumber;
            desc->mipLodBias = static_cast<float>(number);
        } else if (name == "BORDERCOLOR") {
            ok = ParseFloats(st.value, desc->borderColor, 4);
        } else if (name == "COMPARISONFUNC") {
            ok = ParseEnum(st.value, kCompare, "D3D11_COMPARISON", &desc->comparison);
            desc->comparisonEnable = ok;
        } else if (name == "MAXMIPLEVEL" || name == "MINLOD" || name == "MAXLOD" ||
                   name == "SRGBTEXTURE") {
            continue; // accepted, not modelled
        } else {
            Warn(warnings, st, "unsupported sampler state ignored");
            continue;
        }
        if (!ok)
            Warn(warnings, st, "unrecognised value ignored");
    }
}

} // namespace mikudancestudio::effect

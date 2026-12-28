// ===========================================================================
// MikuDanceStudio D3D9 emulation - D3D9 shader bytecode -> HLSL (see header)
// ===========================================================================
// Token layout follows the "Direct3D 9 shader codes" reference:
//   instruction: opcode [15:0], controls [23:16], length [27:24] (SM2+),
//                predicated [28]
//   parameter:   register number [10:0], type [30:28] | [12:11] << 3,
//                relative addressing [13], write mask [19:16] / swizzle
//                [23:16], result modifier [23:20] / source modifier [27:24]
// ===========================================================================
#include "sm3_translator.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

namespace mikudancestudio::d3d9rhi {
namespace {

enum Opcode : std::uint32_t {
    OpNop = 0, OpMov, OpAdd, OpSub, OpMad, OpMul, OpRcp, OpRsq, OpDp3, OpDp4, OpMin, OpMax,
    OpSlt, OpSge, OpExp, OpLog, OpLit, OpDst, OpLrp, OpFrc, OpM4x4, OpM4x3, OpM3x4, OpM3x3,
    OpM3x2, OpCall, OpCallNz, OpLoop, OpRet, OpEndLoop, OpLabel, OpDcl, OpPow, OpCrs, OpSgn,
    OpAbs, OpNrm, OpSinCos, OpRep, OpEndRep, OpIf, OpIfc, OpElse, OpEndIf, OpBreak, OpBreakc,
    OpMova, OpDefB, OpDefI,
    OpTexCoord = 64, OpTexKill = 65, OpTex = 66, OpExpp = 78, OpLogp = 79, OpCnd = 80,
    OpDef = 81, OpCmp = 88, OpBem = 89, OpDp2Add = 90, OpDsx = 91, OpDsy = 92, OpTexLdd = 93,
    OpSetp = 94, OpTexLdl = 95, OpBreakp = 96,
    OpPhase = 0xFFFD, OpComment = 0xFFFE, OpEnd = 0xFFFF,
};

enum RegType : std::uint32_t {
    RegTemp = 0, RegInput = 1, RegConst = 2, RegAddr = 3, RegRastOut = 4, RegAttrOut = 5,
    RegOutput = 6, RegConstInt = 7, RegColorOut = 8, RegDepthOut = 9, RegSampler = 10,
    RegConst2 = 11, RegConst3 = 12, RegConst4 = 13, RegConstBool = 14, RegLoop = 15,
    RegTempFloat16 = 16, RegMisc = 17, RegLabel = 18, RegPredicate = 19,
};

struct Param {
    std::uint32_t token = 0;
    std::uint32_t relative = 0;
    bool hasRelative = false;

    std::uint32_t Type() const { return ((token >> 28) & 7u) | ((token >> 8) & 0x18u); }
    std::uint32_t Number() const { return token & 0x7FFu; }
    std::uint32_t WriteMask() const { return (token >> 16) & 0xFu; }
    std::uint32_t ResultModifier() const { return (token >> 20) & 0xFu; }
    std::uint32_t Swizzle() const { return (token >> 16) & 0xFFu; }
    std::uint32_t SourceModifier() const { return (token >> 24) & 0xFu; }
    bool Relative() const { return (token & (1u << 13)) != 0; }
};

const char kComponents[] = "xyzw";

std::string MaskString(std::uint32_t mask) {
    std::string s;
    for (int i = 0; i < 4; ++i) {
        if (mask & (1u << i))
            s += kComponents[i];
    }
    return s;
}

std::string SwizzleString(std::uint32_t swizzle) {
    std::string s;
    for (int i = 0; i < 4; ++i)
        s += kComponents[(swizzle >> (i * 2)) & 3u];
    return s;
}

const char* CompareOp(std::uint32_t control) {
    switch (control & 7u) {
    case 1:
        return ">";
    case 2:
        return "==";
    case 3:
        return ">=";
    case 4:
        return "<";
    case 5:
        return "!=";
    case 6:
        return "<=";
    default:
        return "!=";
    }
}

class Translator {
public:
    Translator(const std::uint32_t* tokens, std::size_t count, TranslatedShader* out)
        : t_(tokens), n_(count), out_(out) {}

    bool Run(std::string* error) {
        if (n_ < 2)
            return Fail("shader too short", error);
        const std::uint32_t version = t_[0];
        const std::uint32_t kind = version >> 16;
        if (kind == 0xFFFE)
            out_->kind = ShaderKind::Vertex;
        else if (kind == 0xFFFF)
            out_->kind = ShaderKind::Pixel;
        else
            return Fail("not a D3D9 shader (bad version token)", error);
        out_->major = static_cast<int>((version >> 8) & 0xFF);
        out_->minor = static_cast<int>(version & 0xFF);
        vs_ = out_->kind == ShaderKind::Vertex;
        major_ = out_->major;
        minor_ = out_->minor;
        ps1_ = !vs_ && major_ < 2;
        if (ps1_)
            temps_.insert(0); // r0 is the ps_1_x colour output
        if (major_ > 3)
            return Fail("unexpected shader model " + std::to_string(major_), error);

        cur_ = &main_;
        pos_ = 1;
        while (pos_ < n_) {
            const std::uint32_t instr = t_[pos_];
            const std::uint32_t op = instr & 0xFFFFu;
            if (op == OpEnd)
                break;
            if (op == OpComment) {
                pos_ += 1 + ((instr >> 16) & 0x7FFFu);
                continue;
            }
            if (!Instruction(error))
                return false;
        }
        if (indent_ != 1 && cur_ == &main_)
            out_->warnings.push_back("unbalanced control flow in shader");
        Assemble();
        return true;
    }

private:
    bool Fail(const std::string& message, std::string* error) {
        if (error != nullptr)
            *error = message;
        return false;
    }

    void Emit(const std::string& line) {
        cur_->append(static_cast<std::size_t>(indent_) * 4, ' ');
        *cur_ += line;
        *cur_ += '\n';
    }

    // ---- token reading -------------------------------------------------------
    Param ReadParam(bool source) {
        Param p;
        p.token = pos_ < end_ ? t_[pos_++] : 0;
        // SM2+ relative addressing carries an extra token; vs_1_1 implies a0.x.
        if (p.Relative() && major_ >= 2 && (source || p.Type() == RegOutput)) {
            p.hasRelative = true;
            p.relative = pos_ < end_ ? t_[pos_++] : 0;
        }
        return p;
    }

    static int SourceCount(std::uint32_t op, int major) {
        switch (op) {
        case OpNop: case OpRet: case OpEndLoop: case OpEndRep: case OpElse: case OpEndIf:
        case OpBreak: case OpPhase:
            return 0;
        case OpMov: case OpRcp: case OpRsq: case OpExp: case OpLog: case OpLit: case OpFrc:
        case OpAbs: case OpNrm: case OpMova: case OpExpp: case OpLogp: case OpDsx: case OpDsy:
        case OpCall: case OpLabel: case OpRep: case OpIf: case OpBreakp:
            return 1;
        case OpSinCos:
            return major >= 3 ? 1 : 3;
        case OpLrp: case OpMad: case OpCnd: case OpCmp: case OpDp2Add: case OpSgn:
            return 3;
        case OpTexLdd:
            return 4;
        default:
            return 2;
        }
    }
    // ps_1_x carries no instruction length: parameter count of texture ops.
    std::size_t Ps1Length(std::uint32_t op) const {
        switch (op) {
        case OpTex:
        case OpTexCoord:
            return minor_ >= 4 ? 2 : 1; // ps_1_4 texld / texcrd take a source
        case OpTexKill:
        case 87: // texdepth
            return 1;
        case 76: // texm3x3spec
        case OpBem:
            return 3;
        case 67: case 68: case 69: case 70: case 71: case 72: case 73: case 74: case 75:
        case 77: case 82: case 83: case 84: case 85: case 86:
            return 2;
        default:
            return 0;
        }
    }

    // ---- ps_1_x texture addressing ---------------------------------------------
    // ps_1_1..1_3 texture registers t# are `tx#` (sampled colour or loaded
    // coordinates); g_in.t# are the interpolated coordinates.
    std::string Ps1Sample(std::uint32_t sampler, const std::string& coord, bool cube = false) {
        if (sampler >= 16)
            return "float4(0, 0, 0, 0)";
        usedSamplers_.insert(sampler);
        if (out_->samplers[sampler] == SamplerType::None)
            out_->samplers[sampler] = cube ? SamplerType::Cube : SamplerType::Tex2D;
        const bool three = out_->samplers[sampler] != SamplerType::Tex2D;
        return "t" + std::to_string(sampler) + ".Sample(s" + std::to_string(sampler) + ", (" + coord +
               ")." + (three ? "xyz" : "xy") + ")";
    }

    std::string Coord(std::uint32_t n) { return "g_in.t" + std::to_string(n); }

    std::string BumpMatrix(std::uint32_t stage) {
        return "c[" + std::to_string(kConstBumpEnv + static_cast<int>(stage & 3u)) + "]";
    }

    bool Ps1TextureOp(std::uint32_t op) {
        switch (op) {
        case OpTex: {
            Param d = ReadParam(false);
            if (minor_ >= 4) { // texld rN, tM / rM
                Param s = ReadParam(true);
                Assign(d, Ps1Sample(d.Number(), Source(s)), nullptr);
            } else { // tex tN
                Assign(d, Ps1Sample(d.Number(), Coord(d.Number())), nullptr);
            }
            return true;
        }
        case OpTexCoord: {
            Param d = ReadParam(false);
            if (minor_ >= 4) { // texcrd rN, tM
                Param s = ReadParam(true);
                Assign(d, "float4((" + Source(s) + ").xyz, 1)", nullptr);
            } else {
                Assign(d, "saturate(float4(" + Coord(d.Number()) + ".xyz, 1))", nullptr);
            }
            return true;
        }
        case OpTexKill: {
            Param d = ReadParam(false);
            const std::string reg =
                d.Type() == RegAddr ? Coord(d.Number()) : TempName(d.Number());
            Emit("if (any((" + reg + ").xyz < 0)) discard;");
            return true;
        }
        case 87: { // texdepth r5: depth = r5.r / r5.g
            Param d = ReadParam(false);
            const std::string r = TempName(d.Number());
            out_->writesDepth = true;
            Emit("oDepth = ((" + r + ").y == 0 ? 1.0 : saturate((" + r + ").x / (" + r +
                 ").y)).xxxx;");
            return true;
        }
        case OpBem: { // bem rd.xy, src0, src1 (ps_1_4)
            Param d = ReadParam(false);
            Param a = ReadParam(true), b = ReadParam(true);
            const std::string m = BumpMatrix(d.Number());
            Assign(d, "float4((" + Source(a) + ").x + " + m + ".x * (" + Source(b) + ").x + " + m +
                          ".z * (" + Source(b) + ").y, (" + Source(a) + ").y + " + m + ".y * (" +
                          Source(b) + ").x + " + m + ".w * (" + Source(b) + ").y, 0, 0)",
                   nullptr);
            return true;
        }
        default:
            break;
        }
        if (Ps1Length(op) == 0)
            return false;
        // Two/three-operand addressing ops: dest tM, source tN.
        Param d = ReadParam(false);
        Param s = ReadParam(true);
        const std::uint32_t m = d.Number();
        const std::string src = "(" + Source(s) + ")";
        const std::string row = "dot(" + Coord(m) + ".xyz, " + src + ".xyz)";
        switch (op) {
        case 67: // texbem
        case 68: { // texbeml
            const std::string bm = BumpMatrix(m);
            std::string coord = "float2(" + Coord(m) + ".x + " + bm + ".x * " + src + ".x + " + bm +
                                ".z * " + src + ".y, " + Coord(m) + ".y + " + bm + ".y * " + src +
                                ".x + " + bm + ".w * " + src + ".y)";
            std::string value = Ps1Sample(m, "float4(" + coord + ", 0, 0)");
            if (op == 68) {
                const std::string k = std::string(".") + kComponents[m & 3u];
                value = "(" + value + " * saturate(" + src + ".z * c[" +
                        std::to_string(kConstBumpLScale) + "]" + k + " + c[" +
                        std::to_string(kConstBumpLOffset) + "]" + k + "))";
            }
            Assign(d, value, nullptr);
            return true;
        }
        case 69: // texreg2ar
            Assign(d, Ps1Sample(m, "float4(" + src + ".w, " + src + ".x, 0, 0)"), nullptr);
            return true;
        case 70: // texreg2gb
            Assign(d, Ps1Sample(m, "float4(" + src + ".y, " + src + ".z, 0, 0)"), nullptr);
            return true;
        case 82: // texreg2rgb
            Assign(d, Ps1Sample(m, "float4(" + src + ".xyz, 0)"), nullptr);
            return true;
        case 85: // texdp3
            Assign(d, "(" + row + ").xxxx", nullptr);
            return true;
        case 83: // texdp3tex
            Assign(d, Ps1Sample(m, "float4(" + row + ", 0, 0, 0)"), nullptr);
            return true;
        case 71: // texm3x2pad
        case 73: // texm3x3pad
        case 75: { // texm3x3diff (pad-like)
            const std::string name = "mds_pad" + std::to_string(padId_++);
            Emit("float " + name + " = " + row + ";");
            pads_.push_back({name, m});
            return true;
        }
        case 72: // texm3x2tex
        case 84: { // texm3x2depth
            const std::string u = pads_.empty() ? "0" : pads_.back().first;
            pads_.clear();
            if (op == 72) {
                Assign(d, Ps1Sample(m, "float4(" + u + ", " + row + ", 0, 0)"), nullptr);
            } else {
                out_->writesDepth = true;
                Emit("{ float w = " + row + "; oDepth = (w == 0 ? 1.0 : saturate(" + u +
                     " / w)).xxxx; }");
            }
            return true;
        }
        case 74:   // texm3x3tex
        case 76:   // texm3x3spec (eye vector in a constant)
        case 77:   // texm3x3vspec (eye vector in the coordinates' w)
        case 86: { // texm3x3
            std::string u = "0", v = "0";
            std::uint32_t first = m >= 2 ? m - 2 : 0;
            if (pads_.size() >= 2) {
                u = pads_[pads_.size() - 2].first;
                v = pads_.back().first;
                first = pads_[pads_.size() - 2].second;
            }
            pads_.clear();
            const std::string n = "float3(" + u + ", " + v + ", " + row + ")";
            if (op == 86) {
                Assign(d, "float4(" + n + ", 1)", nullptr);
            } else if (op == 74) {
                Assign(d, Ps1Sample(m, "float4(" + n + ", 0)", true), nullptr);
            } else {
                std::string eye;
                if (op == 76) {
                    Param e = ReadParam(true);
                    eye = "(" + Source(e) + ").xyz";
                } else {
                    eye = "float3(" + Coord(first) + ".w, " + Coord(first + 1) + ".w, " +
                          Coord(m) + ".w)";
                }
                Emit("{ float3 N = " + n + "; float3 E = " + eye +
                     "; float nn = dot(N, N); mds_refl = float4(nn == 0 ? -E : 2.0 * N * dot(N, E) / nn - E, 0); }");
                usesRefl_ = true;
                Assign(d, Ps1Sample(m, "mds_refl", true), nullptr);
            }
            return true;
        }
        default:
            return false;
        }
    }

    static bool HasDest(std::uint32_t op) {
        switch (op) {
        case OpNop: case OpCall: case OpCallNz: case OpLoop: case OpRet: case OpEndLoop:
        case OpLabel: case OpRep: case OpEndRep: case OpIf: case OpIfc: case OpElse: case OpEndIf:
        case OpBreak: case OpBreakc: case OpBreakp: case OpPhase:
            return false;
        default:
            return true;
        }
    }

    // ---- register naming -----------------------------------------------------
    std::string RelativeIndex(const Param& p) {
        if (!p.hasRelative)
            return "a0.x"; // vs_1_1
        const std::uint32_t type = ((p.relative >> 28) & 7u) | ((p.relative >> 8) & 0x18u);
        const char comp = kComponents[(p.relative >> 16) & 3u];
        if (type == RegLoop)
            return LoopCounter();
        usesA0_ = true;
        return std::string("a0.") + comp;
    }

    std::string LoopCounter() {
        const int depth = loopDepth_ > 0 ? loopDepth_ - 1 : 0;
        return "aL" + std::to_string(depth);
    }

    std::string TempName(std::uint32_t n) {
        temps_.insert(n);
        return "r" + std::to_string(n);
    }

    std::string SourceRegister(const Param& p, int offset = 0) {
        const std::uint32_t n = p.Number() + static_cast<std::uint32_t>(offset);
        switch (p.Type()) {
        case RegTemp:
        case RegTempFloat16:
            return TempName(n);
        case RegInput:
            if (vs_) {
                vsInputs_.insert(n);
                return "v" + std::to_string(n);
            }
            if (major_ >= 3) {
                if (p.hasRelative) {
                    out_->warnings.push_back("relative input addressing is not supported");
                }
                auto it = psInputs_.find(n);
                return it != psInputs_.end() && !it->second.empty() ? "g_in." + it->second
                                                                    : "float4(0, 0, 0, 0)";
            }
            return n == 0 ? "g_in.d0" : "g_in.d1";
        case RegConst:
            if (ps1_) // ps_1_x constants are clamped to [-1, 1]
                return "clamp(c[" + std::to_string(n) + "], -1, 1)";
            if (p.Relative())
                return "c[" + std::to_string(n) + " + " + RelativeIndex(p) + "]";
            return "c[" + std::to_string(n) + "]";
        case RegConst2:
        case RegConst3:
        case RegConst4:
            out_->warnings.push_back("constants above c2047 are not supported");
            return "float4(0, 0, 0, 0)";
        case RegAddr:
            if (vs_) {
                usesA0_ = true;
                return "float4(a0)";
            }
            if (ps1_ && minor_ < 4) {
                ps1TexRegs_ = true;
                return "tx" + std::to_string(n); // ps_1_1..1_3 texture register
            }
            return "g_in.t" + std::to_string(n); // ps_1_4 / ps_2_x t# texture coordinates
        case RegConstInt:
            return "float4(asint(c[" + std::to_string(kConstIntBase + static_cast<int>(n)) + "]))";
        case RegConstBool:
            return "(" + BoolConstant(n) + " ? 1.0 : 0.0).xxxx";
        case RegLoop:
            return "float4(" + LoopCounter() + ".xxxx)";
        case RegPredicate:
            usesP0_ = true;
            return "float4(p0)";
        case RegMisc:
            if (n == 0)
                return "float4(g_in.pos.xy - 0.5, 0, 0)"; // vPos: D3D9 pixel corner
            return "(g_front ? 1.0 : -1.0).xxxx";         // vFace
        default:
            out_->warnings.push_back("unsupported source register type " +
                                     std::to_string(p.Type()));
            return "float4(0, 0, 0, 0)";
        }
    }

    static std::string BoolConstant(std::uint32_t n) {
        const int reg = kConstBoolBase + static_cast<int>(n / 4);
        return "(asuint(c[" + std::to_string(reg) + "]." + kComponents[n % 4] + ") != 0)";
    }

    std::string Source(const Param& p, int offset = 0) {
        std::string reg = SourceRegister(p, offset);
        const std::string swizzle = SwizzleString(p.Swizzle());
        if (swizzle != "xyzw")
            reg = "(" + reg + ")." + swizzle;
        switch (p.SourceModifier()) {
        case 0:
            return reg;
        case 1:
            return "(-" + reg + ")";
        case 2:
            return "(" + reg + " - 0.5)";
        case 3:
            return "(-(" + reg + " - 0.5))";
        case 4:
            return "(2.0 * " + reg + " - 1.0)";
        case 5:
            return "(-(2.0 * " + reg + " - 1.0))";
        case 6:
            return "(1.0 - " + reg + ")";
        case 7:
            return "(2.0 * " + reg + ")";
        case 8:
            return "(-2.0 * " + reg + ")";
        case 9:
            return "(" + reg + " / (" + reg + ").zzzz)";
        case 10:
            return "(" + reg + " / (" + reg + ").wwww)";
        case 11:
            return "abs(" + reg + ")";
        case 12:
            return "(-abs(" + reg + "))";
        case 13:
            return "(!(" + reg + "))";
        default:
            return reg;
        }
    }

    std::string Scalar(const Param& p) { return "(" + Source(p) + ").x"; }

    std::string BoolSource(const Param& p) {
        std::string expr;
        if (p.Type() == RegConstBool) {
            expr = BoolConstant(p.Number());
        } else if (p.Type() == RegPredicate) {
            usesP0_ = true;
            expr = std::string("p0.") + kComponents[p.Swizzle() & 3u];
        } else {
            expr = "(" + Scalar(p) + " != 0)";
        }
        return p.SourceModifier() == 13 ? "(!" + expr + ")" : expr;
    }

    std::string DestRegister(const Param& p) {
        const std::uint32_t n = p.Number();
        switch (p.Type()) {
        case RegTemp:
        case RegTempFloat16:
            return TempName(n);
        case RegAddr:
            if (ps1_) {
                ps1TexRegs_ = true;
                return "tx" + std::to_string(n);
            }
            usesA0_ = true;
            return "a0";
        case RegRastOut:
            if (n == 0)
                return "oPos";
            return n == 1 ? "oFog" : "oPts";
        case RegAttrOut:
            return "oD" + std::to_string(n);
        case RegOutput:
            if (major_ >= 3) {
                if (p.hasRelative)
                    out_->warnings.push_back("relative output addressing is not supported");
                vs3Outputs_.insert(n);
                return "o" + std::to_string(n);
            }
            return "oT" + std::to_string(n);
        case RegColorOut:
            out_->colorOutputs = (std::max)(out_->colorOutputs, static_cast<int>(n) + 1);
            return "oC" + std::to_string(n);
        case RegDepthOut:
            out_->writesDepth = true;
            return "oDepth";
        case RegPredicate:
            usesP0_ = true;
            return "p0";
        default:
            out_->warnings.push_back("unsupported destination register type " +
                                     std::to_string(p.Type()));
            return "r_unused";
        }
    }

    // Writes the float4 expression `value` to `dst` honouring mask, saturate
    // and predication.
    void Assign(const Param& dst, const std::string& value, const Param* predicate,
                bool integer = false) {
        const std::string name = DestRegister(dst);
        std::uint32_t mask = dst.WriteMask();
        if (mask == 0)
            mask = 0xF;
        std::string expr = value;
        if (ps1_ && !integer) {
            // ps_1_x instruction modifiers _x2 _x4 _x8 _d2 _d4 _d8.
            static const char* const kShift[16] = {nullptr, "2.0", "4.0", "8.0", nullptr, nullptr,
                                                   nullptr, nullptr, nullptr, nullptr, nullptr,
                                                   nullptr, nullptr, "0.125", "0.25", "0.5"};
            const char* scale = kShift[(dst.token >> 24) & 0xFu];
            if (scale != nullptr)
                expr = "(" + expr + ") * " + scale;
        }
        if ((dst.ResultModifier() & 1u) != 0 && !integer)
            expr = "saturate(" + expr + ")";
        if (dst.Type() == RegPredicate)
            expr = "((" + expr + ") != 0)";
        const std::string m = MaskString(mask);
        if (predicate == nullptr) {
            Emit(name + "." + m + " = (" + expr + ")." + m + ";");
            return;
        }
        Emit("{ float4 pt = " + (dst.Type() == RegPredicate ? "float4(" + expr + ")" : expr) +
             ";");
        const std::string pswz = SwizzleString(predicate->Swizzle());
        const bool negate = predicate->SourceModifier() == 13;
        for (int i = 0; i < 4; ++i) {
            if ((mask & (1u << i)) == 0)
                continue;
            const std::string cond = std::string(negate ? "!" : "") + "p0." + pswz[i];
            Emit("  if (" + cond + ") " + name + "." + kComponents[i] + " = pt." + kComponents[i] +
                 ";");
        }
        Emit("}");
    }

    // ---- instructions --------------------------------------------------------
    bool Instruction(std::string* error) {
        const std::uint32_t instr = t_[pos_];
        const std::uint32_t op = instr & 0xFFFFu;
        const std::uint32_t control = (instr >> 16) & 0xFFu;
        std::size_t length = 0;
        if (major_ >= 2) {
            length = (instr >> 24) & 0xFu;
        } else {
            switch (op) {
            case OpDcl:
                length = 2;
                break;
            case OpDef:
                length = 5;
                break;
            default:
                length = ps1_ ? Ps1Length(op) : 0;
                if (length == 0)
                    length = (HasDest(op) ? 1 : 0) + SourceCount(op, major_);
                break;
            }
        }
        ++pos_;
        end_ = (std::min)(n_, pos_ + length);
        if (major_ < 2) {
            // vs_1_1: relative source tokens do not exist, length is exact.
        }
        const std::size_t next = end_;
        const bool predicated = (instr & (1u << 28)) != 0;
        if (ps1_ && Ps1TextureOp(op)) {
            pos_ = next;
            return true;
        }

        switch (op) {
        case OpDcl:
            Declaration();
            break;
        case OpDef: {
            Param d = ReadParam(false);
            FloatDef def{d.Number(), {}};
            for (int i = 0; i < 4; ++i)
                std::memcpy(&def.value[i], &t_[(std::min)(pos_ + i, n_ - 1)], 4);
            out_->floatDefs.push_back(def);
            break;
        }
        case OpDefI: {
            Param d = ReadParam(false);
            IntDef def{d.Number(), {}};
            for (int i = 0; i < 4; ++i)
                def.value[i] = static_cast<std::int32_t>(t_[(std::min)(pos_ + i, n_ - 1)]);
            out_->intDefs.push_back(def);
            break;
        }
        case OpDefB: {
            Param d = ReadParam(false);
            out_->boolDefs.push_back({d.Number(), t_[(std::min)(pos_, n_ - 1)] != 0});
            break;
        }
        case OpNop:
        case OpPhase:
            break;
        case OpLabel: {
            Param l = ReadParam(true);
            labels_[l.Number()] = std::string();
            cur_ = &labels_[l.Number()];
            indent_ = 1;
            break;
        }
        case OpRet:
            if (indent_ <= 1)
                Emit("return;");
            else
                Emit("return;");
            break;
        case OpCall: {
            Param l = ReadParam(true);
            calls_.insert(l.Number());
            Emit("L" + std::to_string(l.Number()) + "();");
            break;
        }
        case OpCallNz: {
            Param l = ReadParam(true);
            Param b = ReadParam(true);
            calls_.insert(l.Number());
            Emit("if (" + BoolSource(b) + ") L" + std::to_string(l.Number()) + "();");
            break;
        }
        case OpIf: {
            Param b = ReadParam(true);
            Emit("if (" + BoolSource(b) + ") {");
            ++indent_;
            break;
        }
        case OpIfc: {
            Param a = ReadParam(true);
            Param b = ReadParam(true);
            Emit("if (" + Scalar(a) + " " + CompareOp(control) + " " + Scalar(b) + ") {");
            ++indent_;
            break;
        }
        case OpElse:
            --indent_;
            Emit("} else {");
            ++indent_;
            break;
        case OpEndIf:
            --indent_;
            Emit("}");
            break;
        case OpLoop: {
            ReadParam(true); // aL
            Param i = ReadParam(true);
            const int depth = loopDepth_++;
            maxLoopDepth_ = (std::max)(maxLoopDepth_, loopDepth_);
            const std::string id = std::to_string(loopId_++);
            const std::string li = "li" + id;
            Emit("{ int4 " + li + " = asint(c[" +
                 std::to_string(kConstIntBase + static_cast<int>(i.Number())) + "]);");
            Emit("  aL" + std::to_string(depth) + " = " + li + ".y;");
            Emit("  [loop] for (int lc" + id + " = 0; lc" + id + " < " + li + ".x; ++lc" + id +
                 ") {");
            loopStack_.push_back({true, li, depth});
            indent_ += 1;
            break;
        }
        case OpEndLoop: {
            if (!loopStack_.empty()) {
                const auto loop = loopStack_.back();
                loopStack_.pop_back();
                Emit("aL" + std::to_string(loop.depth) + " += " + loop.counter + ".z;");
                --loopDepth_;
            }
            --indent_;
            Emit("} }");
            break;
        }
        case OpRep: {
            Param i = ReadParam(true);
            const std::string id = std::to_string(loopId_++);
            std::string count;
            if (i.Type() == RegConstInt)
                count = "asint(c[" + std::to_string(kConstIntBase + static_cast<int>(i.Number())) +
                        "]).x";
            else
                count = "(int)" + Scalar(i);
            Emit("[loop] for (int rc" + id + " = 0; rc" + id + " < " + count + "; ++rc" + id +
                 ") {");
            loopStack_.push_back({false, std::string(), -1});
            ++indent_;
            break;
        }
        case OpEndRep:
            if (!loopStack_.empty())
                loopStack_.pop_back();
            --indent_;
            Emit("}");
            break;
        case OpBreak:
            Emit("break;");
            break;
        case OpBreakc: {
            Param a = ReadParam(true);
            Param b = ReadParam(true);
            Emit("if (" + Scalar(a) + " " + CompareOp(control) + " " + Scalar(b) + ") break;");
            break;
        }
        case OpBreakp: {
            Param p = ReadParam(true);
            Emit("if (" + BoolSource(p) + ") break;");
            break;
        }
        case OpTexKill: {
            Param d = ReadParam(false);
            std::uint32_t mask = major_ >= 3 ? d.WriteMask() : 0x7u;
            if (mask == 0)
                mask = 0x7;
            std::string reg = d.Type() == RegAddr ? "g_in.t" + std::to_string(d.Number())
                                                  : TempName(d.Number());
            Emit("if (any((" + reg + ")." + MaskString(mask) + " < 0)) discard;");
            break;
        }
        default:
            if (!Arithmetic(op, control, predicated, error))
                return false;
            break;
        }
        pos_ = next;
        return true;
    }

    void Declaration() {
        const std::uint32_t usageToken = pos_ < end_ ? t_[pos_++] : 0;
        Param d = ReadParam(false);
        const std::uint8_t usage = static_cast<std::uint8_t>(usageToken & 0x1Fu);
        const std::uint8_t index = static_cast<std::uint8_t>((usageToken >> 16) & 0xFu);
        switch (d.Type()) {
        case RegSampler: {
            const std::uint32_t type = (usageToken >> 27) & 0xFu;
            if (d.Number() < 16)
                out_->samplers[d.Number()] = static_cast<SamplerType>(type == 0 ? 2 : type);
            break;
        }
        case RegInput:
            if (vs_) {
                out_->inputs.push_back({usage, index, d.Number()});
                vsInputs_.insert(d.Number());
            } else if (major_ >= 3) {
                psInputs_[d.Number()] = VaryingField(usage, index);
                if (psInputs_[d.Number()].empty())
                    out_->warnings.push_back("pixel input usage " + std::to_string(usage) +
                                             " has no interpolant slot");
            }
            break;
        case RegOutput:
            if (vs_ && major_ >= 3) {
                std::string field = usage == UsagePosition && index == 0
                                        ? std::string("pos")
                                        : VaryingField(usage, index);
                if (field.empty() && usage != UsagePSize)
                    out_->warnings.push_back("vertex output usage " + std::to_string(usage) +
                                             " has no interpolant slot");
                vs3OutputFields_[d.Number()] = field;
                vs3Outputs_.insert(d.Number());
            }
            break;
        default:
            break; // ps_2_x t#/v#, vPos/vFace need no declaration
        }
    }

    bool Arithmetic(std::uint32_t op, std::uint32_t control, bool predicated, std::string* error) {
        Param dst = ReadParam(false);
        Param pred;
        if (predicated)
            pred = ReadParam(true);
        const int count = SourceCount(op, major_);
        Param src[4];
        for (int i = 0; i < count && i < 4; ++i)
            src[i] = ReadParam(true);
        const Param* p = predicated ? &pred : nullptr;
        const auto S = [&](int i) { return Source(src[i]); };
        const auto B = [](const std::string& scalar) { return "(" + scalar + ").xxxx"; };
        // Destination value before this instruction (for partial results).
        switch (op) {
        case OpMov:
            if (dst.Type() == RegAddr) {
                // vs_1_1 "mov a0.x": floor; SM2+ uses mova (round to nearest).
                Assign(dst, "int4(floor(" + S(0) + "))", p, true);
            } else {
                Assign(dst, S(0), p);
            }
            break;
        case OpMova:
            Assign(dst, "int4(round(" + S(0) + "))", p, true);
            break;
        case OpAdd:
            Assign(dst, S(0) + " + " + S(1), p);
            break;
        case OpSub:
            Assign(dst, S(0) + " - " + S(1), p);
            break;
        case OpMul:
            Assign(dst, S(0) + " * " + S(1), p);
            break;
        case OpMad:
            Assign(dst, S(0) + " * " + S(1) + " + " + S(2), p);
            break;
        case OpRcp:
            Assign(dst, B("mds_rcp(" + Scalar(src[0]) + ")"), p);
            break;
        case OpRsq:
            Assign(dst, B("mds_rsq(" + Scalar(src[0]) + ")"), p);
            break;
        case OpExp:
        case OpExpp:
            Assign(dst, B("exp2(" + Scalar(src[0]) + ")"), p);
            break;
        case OpLog:
        case OpLogp:
            Assign(dst, B("mds_log(" + Scalar(src[0]) + ")"), p);
            break;
        case OpPow:
            Assign(dst, B("pow(abs(" + Scalar(src[0]) + "), " + Scalar(src[1]) + ")"), p);
            break;
        case OpDp3:
            Assign(dst, B("dot((" + S(0) + ").xyz, (" + S(1) + ").xyz)"), p);
            break;
        case OpDp4:
            Assign(dst, B("dot(" + S(0) + ", " + S(1) + ")"), p);
            break;
        case OpDp2Add:
            Assign(dst, B("dot((" + S(0) + ").xy, (" + S(1) + ").xy) + " + Scalar(src[2])), p);
            break;
        case OpMin:
            Assign(dst, "min(" + S(0) + ", " + S(1) + ")", p);
            break;
        case OpMax:
            Assign(dst, "max(" + S(0) + ", " + S(1) + ")", p);
            break;
        case OpSlt:
            Assign(dst, "float4(" + S(0) + " < " + S(1) + ")", p);
            break;
        case OpSge:
            Assign(dst, "float4(" + S(0) + " >= " + S(1) + ")", p);
            break;
        case OpFrc:
            Assign(dst, "frac(" + S(0) + ")", p);
            break;
        case OpAbs:
            Assign(dst, "abs(" + S(0) + ")", p);
            break;
        case OpSgn:
            Assign(dst, "sign(" + S(0) + ")", p);
            break;
        case OpNrm:
            Assign(dst, "mds_nrm(" + S(0) + ")", p);
            break;
        case OpLrp:
            Assign(dst, "lerp(" + S(2) + ", " + S(1) + ", " + S(0) + ")", p);
            break;
        case OpCmp:
            Assign(dst, "mds_select(" + S(0) + " >= 0, " + S(1) + ", " + S(2) + ")", p);
            break;
        case OpCnd:
            Assign(dst, "mds_select(" + S(0) + " > 0.5, " + S(1) + ", " + S(2) + ")", p);
            break;
        case OpCrs:
            Assign(dst, "float4(cross((" + S(0) + ").xyz, (" + S(1) + ").xyz), 0)", p);
            break;
        case OpDst:
            Assign(dst, "float4(1, (" + S(0) + ").y * (" + S(1) + ").y, (" + S(0) + ").z, (" +
                            S(1) + ").w)",
                   p);
            break;
        case OpLit:
            Assign(dst, "mds_lit(" + S(0) + ")", p);
            break;
        case OpSinCos:
            Assign(dst, "float4(cos(" + Scalar(src[0]) + "), sin(" + Scalar(src[0]) + "), 0, 0)", p);
            break;
        case OpM4x4:
        case OpM4x3:
        case OpM3x4:
        case OpM3x3:
        case OpM3x2: {
            const int rows = op == OpM4x4 || op == OpM3x4 ? 4 : op == OpM3x2 ? 2 : 3;
            const bool dp4 = op == OpM4x4 || op == OpM4x3;
            std::string expr = "float4(";
            for (int r = 0; r < 4; ++r) {
                if (r > 0)
                    expr += ", ";
                if (r >= rows) {
                    expr += "0";
                    continue;
                }
                expr += dp4 ? "dot(" + S(0) + ", " + Source(src[1], r) + ")"
                            : "dot((" + S(0) + ").xyz, (" + Source(src[1], r) + ").xyz)";
            }
            Assign(dst, expr + ")", p);
            break;
        }
        case OpDsx:
            Assign(dst, "ddx(" + S(0) + ")", p);
            break;
        case OpDsy:
            Assign(dst, "ddy(" + S(0) + ")", p);
            break;
        case OpSetp:
            Assign(dst, "float4(" + S(0) + " " + CompareOp(control) + " " + S(1) + ")", p);
            break;
        case OpTex:
        case OpTexLdl:
        case OpTexLdd: {
            if (vs_ && op != OpTexLdl) {
                return FailInstr("texld in a vertex shader", error);
            }
            const std::uint32_t s = src[1].Number();
            const std::string tex = std::string(vs_ ? "vt" : "t") + std::to_string(s);
            const std::string smp = std::string(vs_ ? "vs" : "s") + std::to_string(s);
            usedSamplers_.insert(s);
            const std::string coord = S(0);
            std::string sample;
            // Cube and volume samplers take a 3-component coordinate.
            const SamplerType stype = out_->samplers[s];
            const std::string comps =
                (stype == SamplerType::Cube || stype == SamplerType::Volume) ? "xyz" : "xy";
            std::string uv = "(" + coord + ")." + comps;
            if (op == OpTexLdl) {
                sample = tex + ".SampleLevel(" + smp + ", " + uv + ", (" + coord + ").w)";
            } else if (op == OpTexLdd) {
                sample = tex + ".SampleGrad(" + smp + ", " + uv + ", (" + S(2) + ")." + comps +
                         ", (" + S(3) + ")." + comps + ")";
            } else if ((control & 1u) != 0) { // texldp
                sample = tex + ".Sample(" + smp + ", (" + coord + ")." + comps + " / (" + coord +
                         ").w)";
            } else if ((control & 2u) != 0) { // texldb
                sample = tex + ".SampleBias(" + smp + ", " + uv + ", (" + coord + ").w)";
            } else {
                sample = tex + ".Sample(" + smp + ", " + uv + ")";
            }
            // Swizzle on the sampler operand selects result components.
            const std::string swz = SwizzleString(src[1].Swizzle());
            if (swz != "xyzw")
                sample = "(" + sample + ")." + swz;
            Assign(dst, sample, p);
            break;
        }
        case OpTexCoord:
        case OpBem:
        default:
            return FailInstr("unsupported instruction opcode " + std::to_string(op), error);
        }
        return true;
    }

    bool FailInstr(const std::string& message, std::string* error) {
        if (error != nullptr)
            *error = message;
        return false;
    }

    // ---- final assembly --------------------------------------------------------
    void Assemble() {
        std::ostringstream o;
        // Samplers
        for (std::uint32_t s : usedSamplers_) {
            const SamplerType type = out_->samplers[s];
            const char* texType = type == SamplerType::Cube     ? "TextureCube"
                                  : type == SamplerType::Volume ? "Texture3D"
                                                                : "Texture2D";
            if (vs_)
                o << texType << " vt" << s << " : register(t" << s << ");\nSamplerState vs" << s
                  << " : register(s" << s << ");\n";
            else
                o << texType << " t" << s << " : register(t" << s << ");\nSamplerState s" << s
                  << " : register(s" << s << ");\n";
        }
        // Register file (static so label functions share it, like D3D9).
        for (std::uint32_t r : temps_)
            o << "static float4 r" << r << " = 0;\n";
        o << "static float4 r_unused = 0;\n";
        if (usesA0_ || vs_)
            o << "static int4 a0 = 0;\n";
        for (int i = 0; i < (std::max)(1, maxLoopDepth_); ++i)
            o << "static int aL" << i << " = 0;\n";
        o << "static bool4 p0 = false;\n";
        if (ps1TexRegs_)
            o << "static float4 tx0 = 0, tx1 = 0, tx2 = 0, tx3 = 0, tx4 = 0, tx5 = 0;\n";
        if (usesRefl_)
            o << "static float4 mds_refl = 0;\n";
        if (vs_) {
            for (std::uint32_t v : vsInputs_)
                o << "static float4 v" << v << " = 0;\n";
            if (major_ >= 3) {
                for (std::uint32_t r : vs3Outputs_)
                    o << "static float4 o" << r << " = 0;\n";
            } else {
                o << "static float4 oPos = 0, oFog = 0, oPts = 0, oD0 = 0, oD1 = 0;\n";
                for (int i = 0; i < 8; ++i)
                    o << "static float4 oT" << i << " = 0;\n";
            }
            o << "static float4 oPos_unused = 0;\n";
        } else {
            o << "static MDS_VARYING g_in;\nstatic bool g_front = true;\n";
            for (int i = 0; i < 4; ++i)
                o << "static float4 oC" << i << " = 0;\n";
            o << "static float4 oDepth = 0;\n";
        }
        o << "static float4 oFog_ = 0;\n";
        // Labels: prototypes first (HLSL allows forward declarations).
        for (const auto& l : labels_)
            o << "void L" << l.first << "();\n";
        for (const auto& l : labels_)
            o << "void L" << l.first << "() {\n" << l.second << "}\n";
        for (std::uint32_t c : calls_) {
            if (labels_.count(c) == 0)
                o << "void L" << c << "() {}\n";
        }
        o << "void shader_main() {\n" << main_ << "}\n";

        if (vs_) {
            o << "MDS_VARYING main(MDS_VSIN vin) {\n";
            for (const auto& in : out_->inputs)
                o << "#ifdef MDS_MISSING_V" << in.reg << "\n    v" << in.reg
                  << " = float4(0, 0, 0, 1);\n#else\n    v" << in.reg << " = vin.v" << in.reg
                  << ";\n#endif\n";
            o << "    shader_main();\n    MDS_VARYING o = (MDS_VARYING)0;\n";
            if (major_ >= 3) {
                bool hasPos = false;
                for (const auto& f : vs3OutputFields_) {
                    if (f.second.empty())
                        continue;
                    hasPos = hasPos || f.second == "pos";
                    o << "    o." << f.second << " = o" << f.first << ";\n";
                }
                if (!hasPos)
                    out_->warnings.push_back("vs_3_0 shader writes no position");
            } else {
                o << "    o.pos = oPos;\n    o.d0 = oD0;\n    o.d1 = oD1;\n    o.fog = oFog.xxxx;\n";
                for (int i = 0; i < 8; ++i)
                    o << "    o.t" << i << " = oT" << i << ";\n";
            }
            o << "    mds_clip(o);\n";
            o << "    o.pos.xy += c[" << kConstHalfPixel << "].xy * o.pos.w;\n";
            o << "    return o;\n}\n";
        } else {
            o << "struct MDS_PSOUT {\n";
            for (int i = 0; i < out_->colorOutputs; ++i)
                o << "    float4 c" << i << " : SV_Target" << i << ";\n";
            if (out_->writesDepth)
                o << "    float depth : SV_Depth;\n";
            o << "};\n";
            o << "MDS_PSOUT main(MDS_VARYING input, bool front : SV_IsFrontFace) {\n"
                 "    g_in = input;\n    g_front = front;\n    shader_main();\n";
            if (ps1_)
                o << "    oC0 = r0;\n"; // ps_1_x: the colour is what r0 holds
            // D3D9 applies fog after ps_1_x / ps_2_x shaders (not ps_3_0).
            if (major_ < 3)
                o << "    oC0.rgb = mds_fog(oC0.rgb, input.pos, input.fog.x);\n";
            o << "    mds_alpha_test(oC0.a);\n    MDS_PSOUT o;\n";
            for (int i = 0; i < out_->colorOutputs; ++i)
                o << "    o.c" << i << " = oC" << i << ";\n";
            if (out_->writesDepth)
                o << "    o.depth = oDepth.x;\n";
            o << "    return o;\n}\n";
        }
        out_->body = o.str();
    }

    struct LoopInfo {
        bool isLoop;
        std::string counter;
        int depth;
    };

    const std::uint32_t* t_;
    std::size_t n_;
    std::size_t pos_ = 0;
    std::size_t end_ = 0;
    TranslatedShader* out_;
    bool vs_ = true;
    int major_ = 0;
    int minor_ = 0;
    bool ps1_ = false;        // ps_1_1 .. ps_1_4
    bool ps1TexRegs_ = false; // ps_1_1..1_3 texture registers used
    bool usesRefl_ = false;
    int padId_ = 0;
    std::vector<std::pair<std::string, std::uint32_t>> pads_; // texm3x? pad rows
    std::string main_;
    std::map<std::uint32_t, std::string> labels_;
    std::set<std::uint32_t> calls_;
    std::string* cur_ = nullptr;
    int indent_ = 1;
    std::set<std::uint32_t> temps_;
    std::set<std::uint32_t> vsInputs_;
    std::set<std::uint32_t> vs3Outputs_;
    std::map<std::uint32_t, std::string> vs3OutputFields_;
    std::map<std::uint32_t, std::string> psInputs_;
    std::set<std::uint32_t> usedSamplers_;
    bool usesA0_ = false;
    bool usesP0_ = false;
    int loopDepth_ = 0;
    int maxLoopDepth_ = 0;
    int loopId_ = 0;
    std::vector<LoopInfo> loopStack_;
};

const char kCommonHlsl[] = R"HLSL(
cbuffer MdsConstants : register(b0) { float4 c[304]; };
float mds_rcp(float x) { return x == 0 ? 3.402823466e+38 : 1.0 / x; }
float mds_rsq(float x) { x = abs(x); return x == 0 ? 3.402823466e+38 : rsqrt(x); }
float mds_log(float x) { x = abs(x); return x == 0 ? -3.402823466e+38 : log2(x); }
float4 mds_nrm(float4 v) { float d = dot(v.xyz, v.xyz); return d > 0 ? v * rsqrt(d) : float4(0, 0, 0, 0); }
float4 mds_select(bool4 c, float4 a, float4 b) {
    return float4(c.x ? a.x : b.x, c.y ? a.y : b.y, c.z ? a.z : b.z, c.w ? a.w : b.w);
}
float4 mds_lit(float4 s) {
    float4 r = float4(1, 0, 0, 1);
    r.y = max(s.x, 0);
    r.z = s.x > 0 ? pow(max(s.y, 0), clamp(s.w, -127.9961, 127.9961)) : 0;
    return r;
}
void mds_alpha_test(float a) {
    float4 t = c[277]; // enable, D3DCMP func, ref (0..1)
    if (t.x == 0) return;
    int f = (int)t.y;
    bool mdsPass = f == 8 || (f == 2 && a < t.z) || (f == 3 && a == t.z) || (f == 4 && a <= t.z) ||
                (f == 5 && a > t.z) || (f == 6 && a != t.z) || (f == 7 && a >= t.z);
    if (!mdsPass) discard;
}
)HLSL";

const char kFixedFunctionHelpersHlsl[] = R"HLSL(
float3 mds_fog(float3 col, float4 svPos, float vertexFog) {
    float4 m = c[290]; // enable, table mode, use w, vertex mode
    if (m.x == 0) return col;
    float f = vertexFog;
    if (m.y != 0) { // pixel (table) fog from depth
        float4 p = c[289];
        float d = m.z != 0 ? svPos.w : svPos.z;
        f = m.y == 3 ? (p.y - d) * p.w : m.y == 1 ? exp(-d * p.z) : exp(-(d * p.z) * (d * p.z));
    }
    return lerp(c[288].rgb, col, saturate(f));
}
void mds_clip(inout MDS_VARYING o) {
    o.clip0 = float4(dot(o.pos, c[292]), dot(o.pos, c[293]), dot(o.pos, c[294]), dot(o.pos, c[295]));
    o.clip1 = float2(dot(o.pos, c[296]), dot(o.pos, c[297]));
}
)HLSL";

} // namespace

const char* FixedFunctionHelpersHlsl() {
    return kFixedFunctionHelpersHlsl;
}

const char* VaryingStructHlsl() {
    return R"HLSL(
struct MDS_VARYING {
    float4 pos : SV_Position;
    float4 t0 : TEXCOORD0; float4 t1 : TEXCOORD1; float4 t2 : TEXCOORD2; float4 t3 : TEXCOORD3;
    float4 t4 : TEXCOORD4; float4 t5 : TEXCOORD5; float4 t6 : TEXCOORD6; float4 t7 : TEXCOORD7;
    float4 t8 : TEXCOORD8; float4 t9 : TEXCOORD9; float4 t10 : TEXCOORD10; float4 t11 : TEXCOORD11;
    float4 t12 : TEXCOORD12; float4 t13 : TEXCOORD13; float4 t14 : TEXCOORD14; float4 t15 : TEXCOORD15;
    float4 d0 : COLOR0; float4 d1 : COLOR1;
    float4 fog : FOG;
    float4 n0 : NORMAL0; float4 tg0 : TANGENT0; float4 bn0 : BINORMAL0;
    float4 bw0 : BLENDWEIGHT0; float4 bi0 : BLENDINDICES0; float4 p1 : MDS_POSITION1;
    float4 clip0 : SV_ClipDistance0; float2 clip1 : SV_ClipDistance1; // D3D9 user clip planes
};
)HLSL";
}

std::string VaryingField(std::uint8_t usage, std::uint8_t index) {
    switch (usage) {
    case UsageTexCoord:
        return index < 16 ? "t" + std::to_string(index) : std::string();
    case UsageColor:
        return index < 2 ? "d" + std::to_string(index) : std::string();
    case UsageFog:
        return "fog";
    case UsageNormal:
        return index == 0 ? "n0" : std::string();
    case UsageTangent:
        return index == 0 ? "tg0" : std::string();
    case UsageBinormal:
        return index == 0 ? "bn0" : std::string();
    case UsageBlendWeight:
        return index == 0 ? "bw0" : std::string();
    case UsageBlendIndices:
        return index == 0 ? "bi0" : std::string();
    case UsagePosition:
        return index == 1 ? "p1" : std::string();
    default:
        return std::string();
    }
}

std::string InputSemantic(std::uint8_t usage, std::uint8_t index) {
    static const char* const kNames[] = {"POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL",
                                         "PSIZE", "TEXCOORD", "TANGENT", "BINORMAL",
                                         "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH",
                                         "SAMPLE"};
    const char* name = usage < 14 ? kNames[usage] : "TEXCOORD";
    return std::string(name) + std::to_string(index);
}

bool TranslateD3D9Shader(const std::uint32_t* tokens, std::size_t tokenCount,
                         TranslatedShader* out, std::string* error) {
    *out = TranslatedShader{};
    Translator translator(tokens, tokenCount, out);
    return translator.Run(error);
}

std::string BuildHlsl(const TranslatedShader& shader, const std::vector<InputKind>& inputKinds) {
    std::string s = VaryingStructHlsl();
    s += kCommonHlsl;
    s += kFixedFunctionHelpersHlsl;
    if (shader.kind == ShaderKind::Vertex) {
        s += "struct MDS_VSIN {\n";
        std::string missing;
        for (const auto& in : shader.inputs) {
            const InputKind kind =
                in.reg < inputKinds.size() ? inputKinds[in.reg] : InputKind::Float;
            if (kind == InputKind::Missing) {
                missing += "#define MDS_MISSING_V" + std::to_string(in.reg) + "\n";
                continue;
            }
            const char* type = kind == InputKind::SInt ? "int4" : kind == InputKind::UInt ? "uint4"
                                                                                          : "float4";
            s += "    " + std::string(type) + " v" + std::to_string(in.reg) + " : " +
                 InputSemantic(in.usage, in.usageIndex) + ";\n";
        }
        s += "    uint mds_vertex_id : SV_VertexID;\n";
        s += "};\n";
        s += missing;
    }
    s += shader.body;
    return s;
}

} // namespace mikudancestudio::d3d9rhi

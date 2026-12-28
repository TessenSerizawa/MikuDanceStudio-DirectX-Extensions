// Fixed-function pipeline HLSL generation (see ffp.hpp).
#include "ffp.hpp"

#include <sstream>

#include "sm3_translator.hpp"

namespace mikudancestudio::d3d9rhi {
namespace {

std::string Reg(int r) {
    return "c[" + std::to_string(r) + "]";
}

std::string Matrix(int base) {
    return "float4x4(" + Reg(base) + ", " + Reg(base + 1) + ", " + Reg(base + 2) + ", " +
           Reg(base + 3) + ")";
}

// D3DMCS source -> expression
std::string MaterialColor(int source, int materialRegister, const FfpVertexKey& key) {
    if (key.colorVertex && source == 1 && key.hasColor0)
        return "vin.d0";
    if (key.colorVertex && source == 2 && key.hasColor1)
        return "vin.d1";
    return Reg(materialRegister);
}

// D3DTA_* argument for the pixel stage cascade.
std::string Argument(std::uint8_t arg, int stage, bool alpha) {
    std::string v;
    switch (arg & 0x0F) {
    case 0:
        v = "diffuse";
        break;
    case 1:
        v = "current";
        break;
    case 2:
        v = "tex" + std::to_string(stage);
        break;
    case 3:
        v = Reg(kFfpTextureFactor);
        break;
    case 4:
        v = "specular";
        break;
    case 5:
        v = "temp";
        break;
    case 6:
        v = Reg(kFfpStageConstant + stage);
        break;
    default:
        v = "current";
        break;
    }
    if (arg & 0x20) // D3DTA_ALPHAREPLICATE
        v = "(" + v + ").aaaa";
    if (arg & 0x10) // D3DTA_COMPLEMENT
        v = "(1.0 - " + v + ")";
    (void)alpha;
    return v;
}

// One texture operation on `comp` (".rgb" or ".a").
std::string Operation(std::uint8_t op, const std::string& a0, const std::string& a1,
                      const std::string& a2, int stage, const std::string& comp) {
    const auto c = [&](const std::string& x) { return "(" + x + ")" + comp; };
    const std::string t = "tex" + std::to_string(stage);
    switch (op) {
    case 2: // SELECTARG1
        return c(a1);
    case 3: // SELECTARG2
        return c(a2);
    case 4: // MODULATE
        return c(a1) + " * " + c(a2);
    case 5:
        return "2.0 * " + c(a1) + " * " + c(a2);
    case 6:
        return "4.0 * " + c(a1) + " * " + c(a2);
    case 7: // ADD
        return c(a1) + " + " + c(a2);
    case 8: // ADDSIGNED
        return c(a1) + " + " + c(a2) + " - 0.5";
    case 9:
        return "2.0 * (" + c(a1) + " + " + c(a2) + " - 0.5)";
    case 10: // SUBTRACT
        return c(a1) + " - " + c(a2);
    case 11: // ADDSMOOTH
        return c(a1) + " + " + c(a2) + " * (1.0 - " + c(a1) + ")";
    case 12: // BLENDDIFFUSEALPHA
        return "lerp(" + c(a2) + ", " + c(a1) + ", diffuse.a)";
    case 13: // BLENDTEXTUREALPHA
        return "lerp(" + c(a2) + ", " + c(a1) + ", " + t + ".a)";
    case 14: // BLENDFACTORALPHA
        return "lerp(" + c(a2) + ", " + c(a1) + ", " + Reg(kFfpTextureFactor) + ".a)";
    case 15: // BLENDTEXTUREALPHAPM
        return c(a1) + " + " + c(a2) + " * (1.0 - " + t + ".a)";
    case 16: // BLENDCURRENTALPHA
        return "lerp(" + c(a2) + ", " + c(a1) + ", current.a)";
    case 18: // MODULATEALPHA_ADDCOLOR
        return c(a1) + " + (" + a1 + ").a * " + c(a2);
    case 19: // MODULATECOLOR_ADDALPHA
        return c(a1) + " * " + c(a2) + " + (" + a1 + ").a";
    case 20: // MODULATEINVALPHA_ADDCOLOR
        return "(1.0 - (" + a1 + ").a) * " + c(a2) + " + " + c(a1);
    case 21: // MODULATEINVCOLOR_ADDALPHA
        return "(1.0 - " + c(a1) + ") * " + c(a2) + " + (" + a1 + ").a";
    case 24: // DOTPRODUCT3
        return "saturate(4.0 * dot((" + a1 + ").rgb - 0.5, (" + a2 + ").rgb - 0.5))" +
               std::string(comp == ".rgb" ? ".xxx" : "");
    case 25: // MULTIPLYADD
        return c(a0) + " + " + c(a1) + " * " + c(a2);
    case 26: // LERP
        return "lerp(" + c(a2) + ", " + c(a1) + ", " + c(a0) + ")";
    default: // PREMODULATE / BUMPENVMAP*: treated as SELECTARG1
        return c(a1);
    }
}

} // namespace

std::string FfpVertexKey::Serialize() const {
    std::ostringstream o;
    o << positionT << hasNormal << hasColor0 << hasColor1 << lighting << normalizeNormals
      << localViewer << specularEnable << colorVertex << int(diffuseSource) << int(ambientSource)
      << int(specularSource) << int(emissiveSource) << ':' << stageCount;
    for (int i = 0; i < 8; ++i)
        o << ':' << int(texCoordSize[i]) << ',' << int(lightType[i]) << ',' << texCoordIndex[i]
          << ',' << int(textureTransform[i]);
    return o.str();
}

std::string FfpPixelKey::Serialize() const {
    std::ostringstream o;
    o << specularEnable;
    for (const auto& s : stages) {
        o << ':' << int(s.colorOp);
        if (s.colorOp == 1)
            break;
        o << ',' << int(s.colorArg0) << ',' << int(s.colorArg1) << ',' << int(s.colorArg2) << ','
          << int(s.alphaOp) << ',' << int(s.alphaArg0) << ',' << int(s.alphaArg1) << ','
          << int(s.alphaArg2) << ',' << int(s.resultArg) << ',' << s.textured << ','
          << int(s.projected);
    }
    return o.str();
}

std::string BuildFfpVertexHlsl(const FfpVertexKey& key) {
    std::ostringstream o;
    o << VaryingStructHlsl();
    o << "cbuffer MdsConstants : register(b0) { float4 c[304]; };\n";
    o << FixedFunctionHelpersHlsl();
    o << "struct MDS_VSIN {\n";
    o << (key.positionT ? "    float4 pos : POSITIONT0;\n" : "    float4 pos : POSITION0;\n");
    if (key.hasNormal)
        o << "    float3 normal : NORMAL0;\n";
    if (key.hasColor0)
        o << "    float4 d0 : COLOR0;\n";
    if (key.hasColor1)
        o << "    float4 d1 : COLOR1;\n";
    for (int i = 0; i < 8; ++i) {
        if (key.texCoordSize[i] != 0)
            o << "    float4 tc" << i << " : TEXCOORD" << i << ";\n";
    }
    o << "};\n";
    o << "MDS_VARYING main(MDS_VSIN vin) {\n    MDS_VARYING o = (MDS_VARYING)0;\n";

    if (key.positionT) {
        // Pre-transformed: D3D9 screen coordinates (pixel centres on integers).
        o << "    float4 vp = " << Reg(kFfpViewport) << ";\n"
          << "    float w = vin.pos.w != 0 ? 1.0 / vin.pos.w : 1.0;\n"
          << "    float2 ndc = float2(((vin.pos.x + 0.5 - vp.x) / vp.z) * 2.0 - 1.0,\n"
          << "                        1.0 - ((vin.pos.y + 0.5 - vp.y) / vp.w) * 2.0);\n"
          << "    o.pos = float4(ndc * w, vin.pos.z * w, w);\n"
          << "    mds_clip(o);\n"
          << "    float3 P = vin.pos.xyz;\n    float3 N = float3(0, 0, 1);\n";
    } else {
        o << "    float4 pos = float4(vin.pos.xyz, 1.0);\n"
          << "    o.pos = mul(pos, " << Matrix(kFfpWorldViewProj) << ");\n"
          << "    mds_clip(o);\n"
          << "    o.pos.xy += c[" << kConstHalfPixel << "].xy * o.pos.w;\n"
          << "    float3 P = mul(pos, " << Matrix(kFfpWorldView) << ").xyz;\n";
        if (key.hasNormal) {
            o << "    float3 N = mul(vin.normal, float3x3(" << Reg(kFfpNormalMatrix) << ".xyz, "
              << Reg(kFfpNormalMatrix + 1) << ".xyz, " << Reg(kFfpNormalMatrix + 2) << ".xyz));\n";
            if (key.normalizeNormals || key.lighting)
                o << "    N = normalize(N);\n";
        } else {
            o << "    float3 N = float3(0, 0, 0);\n";
        }
    }

    // Colours
    const std::string vertexDiffuse = key.hasColor0 ? "vin.d0" : "float4(1, 1, 1, 1)";
    const std::string vertexSpecular = key.hasColor1 ? "vin.d1" : "float4(0, 0, 0, 0)";
    if (key.lighting && !key.positionT) {
        o << "    float4 Md = " << MaterialColor(key.diffuseSource, kFfpMaterial, key) << ";\n"
          << "    float4 Ma = " << MaterialColor(key.ambientSource, kFfpMaterial + 1, key) << ";\n"
          << "    float4 Ms = " << MaterialColor(key.specularSource, kFfpMaterial + 2, key) << ";\n"
          << "    float4 Me = " << MaterialColor(key.emissiveSource, kFfpMaterial + 3, key) << ";\n"
          << "    float power = " << Reg(kFfpMaterial + 4) << ".x;\n"
          << "    float3 V = " << (key.localViewer ? "normalize(-P)" : "float3(0, 0, -1)") << ";\n"
          << "    float3 accDiffuse = 0, accAmbient = 0, accSpecular = 0;\n";
        for (int i = 0; i < 8; ++i) {
            const int type = key.lightType[i];
            if (type == 0)
                continue;
            const int b = kFfpLights + i * kFfpLightStride;
            o << "    {\n";
            if (type == 3) { // directional
                o << "        float3 L = -normalize(" << Reg(b + 4) << ".xyz);\n"
                  << "        float att = 1.0;\n";
            } else {
                o << "        float3 D = " << Reg(b + 3) << ".xyz - P;\n"
                  << "        float d = length(D);\n"
                  << "        float3 L = D / max(d, 1e-8);\n"
                  << "        float4 k = " << Reg(b + 5) << ";\n"
                  << "        float att = d > " << Reg(b + 3)
                  << ".w ? 0.0 : 1.0 / max(k.x + k.y * d + k.z * d * d, 1e-8);\n";
                if (type == 2) { // spot
                    o << "        float4 sp = " << Reg(b + 6) << ";\n"
                      << "        float rho = dot(-L, normalize(" << Reg(b + 4) << ".xyz));\n"
                      << "        att *= rho > sp.x ? 1.0 : (rho <= sp.y ? 0.0 :\n"
                      << "               pow(saturate((rho - sp.y) / max(sp.x - sp.y, 1e-8)), sp.z));\n";
                }
            }
            o << "        float ndl = max(dot(N, L), 0.0);\n"
              << "        accAmbient += att * " << Reg(b + 2) << ".rgb;\n"
              << "        accDiffuse += att * ndl * " << Reg(b) << ".rgb;\n";
            if (key.specularEnable)
                o << "        float3 H = normalize(L + V);\n"
                  << "        if (ndl > 0) accSpecular += att * pow(max(dot(N, H), 0.0), power) * "
                  << Reg(b + 1) << ".rgb;\n";
            o << "    }\n";
        }
        o << "    o.d0 = float4(saturate(Me.rgb + Ma.rgb * (" << Reg(kFfpGlobalAmbient)
          << ".rgb + accAmbient) + Md.rgb * accDiffuse), Md.a);\n"
          << "    o.d1 = float4(saturate(Ms.rgb * accSpecular), 0);\n";
    } else {
        o << "    o.d0 = " << vertexDiffuse << ";\n    o.d1 = " << vertexSpecular << ";\n";
    }

    // Texture coordinates per stage
    for (int s = 0; s < key.stageCount && s < 8; ++s) {
        const std::uint32_t tci = key.texCoordIndex[s];
        const std::uint32_t index = tci & 0xFFFFu;
        const std::uint32_t gen = tci & 0xFFFF0000u;
        std::string tc;
        int components = 4;
        switch (gen) {
        case 0x10000u: // CAMERASPACENORMAL
            tc = "float4(N, 1)";
            break;
        case 0x20000u: // CAMERASPACEPOSITION
            tc = "float4(P, 1)";
            break;
        case 0x30000u: // CAMERASPACEREFLECTIONVECTOR
            tc = "float4(reflect(normalize(P), N), 1)";
            break;
        case 0x40000u: // SPHEREMAP
            tc = "mds_spheremap(P, N)";
            break;
        default:
            if (index < 8 && key.texCoordSize[index] != 0) {
                tc = "vin.tc" + std::to_string(index);
                components = key.texCoordSize[index];
            } else {
                tc = "float4(0, 0, 0, 1)";
            }
            break;
        }
        if ((key.textureTransform[s] & 0x7) != 0) {
            // D3D9 feeds 2D coordinates as (u, v, 1, 0) so row 3 translates.
            std::string in = tc;
            if (gen == 0 && components == 1)
                in = "float4((" + tc + ").x, 1, 0, 0)";
            else if (gen == 0 && components == 2)
                in = "float4((" + tc + ").xy, 1, 0)";
            else if (gen == 0 && components == 3)
                in = "float4((" + tc + ").xyz, 1)";
            tc = "mul(" + in + ", " + Matrix(kFfpTextureMatrix + s * 4) + ")";
        }
        o << "    o.t" << s << " = " << tc << ";\n";
    }
    // Vertex fog factor (D3DRS_FOGVERTEXMODE) from the eye-space distance;
    // without a vertex mode D3D9 takes it from the specular alpha.
    o << "    {\n        float4 fm = " << Reg(kConstFogMode) << ";\n"
      << "        float4 fp = " << Reg(kConstFogParams) << ";\n"
      << "        float fd = " << Reg(kConstFogRange) << ".x != 0 ? length(P) : abs(P.z);\n"
      << "        o.fog = (fm.w == 3 ? (fp.y - fd) * fp.w : fm.w == 1 ? exp(-fd * fp.z)\n"
      << "                 : fm.w == 2 ? exp(-(fd * fp.z) * (fd * fp.z)) : o.d1.a).xxxx;\n"
      << "    }\n";
    o << "    return o;\n}\n";

    std::string source = o.str();
    if (source.find("mds_spheremap") != std::string::npos) {
        const std::string helper =
            "float4 mds_spheremap(float3 P, float3 N) {\n"
            "    float3 r = reflect(normalize(P), N);\n"
            "    float m = 2.0 * sqrt(r.x * r.x + r.y * r.y + (r.z - 1) * (r.z - 1));\n"
            "    return float4(r.x / m + 0.5, -r.y / m + 0.5, 0, 1);\n}\n";
        source.insert(source.find("MDS_VARYING main"), helper);
    }
    return source;
}

std::string BuildFfpPixelHlsl(const FfpPixelKey& key) {
    std::ostringstream o;
    o << VaryingStructHlsl();
    o << "cbuffer MdsConstants : register(b0) { float4 c[304]; };\n";
    o << FixedFunctionHelpersHlsl();
    for (int s = 0; s < 8; ++s) {
        if (key.stages[s].colorOp == 1)
            break;
        if (key.stages[s].textured)
            o << "Texture2D t" << s << " : register(t" << s << ");\nSamplerState s" << s
              << " : register(s" << s << ");\n";
    }
    o << "float4 main(MDS_VARYING input) : SV_Target0 {\n"
         "    float4 diffuse = input.d0;\n    float4 specular = input.d1;\n"
         "    float4 current = diffuse;\n    float4 temp = 0;\n";
    for (int s = 0; s < 8; ++s) {
        const FfpStage& st = key.stages[s];
        if (st.colorOp == 1) // D3DTOP_DISABLE ends the cascade
            break;
        const std::string tex = "tex" + std::to_string(s);
        if (st.textured) {
            std::string uv = "input.t" + std::to_string(s) + ".xy";
            if (st.projected >= 2) {
                const char comp = "xyzw"[st.projected - 1];
                uv = "(input.t" + std::to_string(s) + ".xy / input.t" + std::to_string(s) + "." +
                     comp + ")";
            }
            o << "    float4 " << tex << " = t" << s << ".Sample(s" << s << ", " << uv << ");\n";
        } else {
            o << "    float4 " << tex << " = float4(1, 1, 1, 1);\n"; // D3D9: NULL texture = white
        }
        const std::string dst = (st.resultArg & 0x0F) == 5 ? "temp" : "current";
        const std::string c0 = Argument(st.colorArg0, s, false);
        const std::string c1 = Argument(st.colorArg1, s, false);
        const std::string c2 = Argument(st.colorArg2, s, false);
        const std::string a0 = Argument(st.alphaArg0, s, true);
        const std::string a1 = Argument(st.alphaArg1, s, true);
        const std::string a2 = Argument(st.alphaArg2, s, true);
        o << "    {\n        float3 rgb = " << Operation(st.colorOp, c0, c1, c2, s, ".rgb") << ";\n";
        if (st.alphaOp == 1)
            o << "        float a = current.a;\n";
        else
            o << "        float a = " << Operation(st.alphaOp, a0, a1, a2, s, ".a") << ";\n";
        o << "        " << dst << " = saturate(float4(rgb, a));\n    }\n";
    }
    if (key.specularEnable)
        o << "    current.rgb = saturate(current.rgb + specular.rgb);\n";
    o << "    current.rgb = mds_fog(current.rgb, input.pos, input.fog.x);\n";
    o << "    float4 at = c[" << kConstAlphaTest << "];\n"
         "    if (at.x != 0) {\n"
         "        int f = (int)at.y; float a = current.a;\n"
         "        bool mdsPass = f == 8 || (f == 2 && a < at.z) || (f == 3 && a == at.z) ||\n"
         "                    (f == 4 && a <= at.z) || (f == 5 && a > at.z) ||\n"
         "                    (f == 6 && a != at.z) || (f == 7 && a >= at.z);\n"
         "        if (!mdsPass) discard;\n    }\n"
         "    return current;\n}\n";
    return o.str();
}

} // namespace mikudancestudio::d3d9rhi

// D3D9 bytecode -> HLSL translation on hand-assembled token streams.
// Pure C++ (no GPU); the Windows GPU test also compiles real FXC output.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../src/d3d9rhi/sm3_translator.hpp"

using namespace mikudancestudio::d3d9rhi;

namespace {
int g_failures = 0;
void Check(bool condition, const std::string& what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what.c_str());
        ++g_failures;
    }
}
bool Has(const std::string& s, const char* needle) {
    return s.find(needle) != std::string::npos;
}

// Parameter token helpers.
std::uint32_t Reg(std::uint32_t type, std::uint32_t num) {
    return 0x80000000u | ((type & 7u) << 28) | ((type & 0x18u) << 8) | num;
}
std::uint32_t Dst(std::uint32_t type, std::uint32_t num, std::uint32_t mask = 0xF,
                  bool sat = false) {
    return Reg(type, num) | (mask << 16) | (sat ? (1u << 20) : 0u);
}
std::uint32_t Src(std::uint32_t type, std::uint32_t num, std::uint32_t swizzle = 0xE4,
                  std::uint32_t mod = 0) {
    return Reg(type, num) | (swizzle << 16) | (mod << 24);
}
std::uint32_t Ins(std::uint32_t op, std::uint32_t length, std::uint32_t control = 0) {
    return op | (control << 16) | (length << 24);
}
std::uint32_t F(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

void TestVs3() {
    // vs_3_0: dcl_position v0; dcl_texcoord v1; dcl_position o0; dcl_texcoord2 o1;
    // def c10, 1,2,3,4; m4x4 o0, v0, c0; mov_sat o1, -v1.yxzw; rsq r0.x, c10.y
    const std::vector<std::uint32_t> t = {
        0xFFFE0300,
        Ins(31, 2), 0x80000000u | 0, Dst(1, 0),           // dcl_position v0
        Ins(31, 2), 0x80000000u | 5, Dst(1, 1),           // dcl_texcoord v1
        Ins(31, 2), 0x80000000u | 0, Dst(6, 0),           // dcl_position o0
        Ins(31, 2), 0x80000000u | 5 | (2u << 16), Dst(6, 1), // dcl_texcoord2 o1
        Ins(81, 5), Dst(2, 10), F(1), F(2), F(3), F(4),   // def c10
        Ins(20, 3), Dst(6, 0), Src(1, 0), Src(2, 0),      // m4x4 o0, v0, c0
        Ins(1, 2), Dst(6, 1, 0xF, true), Src(1, 1, 0xE1, 1), // mov_sat o1, -v1.yxzw
        Ins(7, 2), Dst(0, 0, 0x1), Src(2, 10, 0x55),      // rsq r0.x, c10.y
        0x0000FFFF};
    TranslatedShader out;
    std::string error;
    Check(TranslateD3D9Shader(t.data(), t.size(), &out, &error), "vs3: " + error);
    Check(out.kind == ShaderKind::Vertex && out.major == 3, "vs3 version");
    Check(out.inputs.size() == 2 && out.inputs[1].usage == UsageTexCoord, "vs3 inputs");
    Check(out.floatDefs.size() == 1 && out.floatDefs[0].reg == 10 && out.floatDefs[0].value[3] == 4,
          "vs3 def");
    const std::string hlsl = BuildHlsl(out, {InputKind::Float, InputKind::SInt});
    Check(Has(hlsl, "float4 v0 : POSITION0;") && Has(hlsl, "int4 v1 : TEXCOORD0;"),
          "input struct with kinds");
    Check(Has(hlsl, "dot(v0, c[0])") && Has(hlsl, "dot(v0, c[3])"), "m4x4 rows");
    Check(Has(hlsl, "saturate((-(v1).yxzw))"), "saturate + negate + swizzle");
    Check(Has(hlsl, "mds_rsq(((c[10]).yyyy).x)"), "scalar rsq");
    Check(Has(hlsl, "o.pos = o0;") && Has(hlsl, "o.t2 = o1;"), "output mapping");
    Check(Has(hlsl, "o.pos.xy += c[276].xy * o.pos.w;"), "half-pixel offset");
    if (g_failures)
        std::printf("%s\n", hlsl.c_str());
}

void TestPs2() {
    // ps_2_0: dcl t0.xy; dcl_2d s0; texld r0, t0, s0; mul r0, r0, v0; texkill r0; mov oC0, r0
    const std::vector<std::uint32_t> t = {
        0xFFFF0200,
        Ins(31, 2), 0x80000000u, Dst(3, 0, 0x3),                 // dcl t0.xy
        Ins(31, 2), 0x80000000u | (2u << 27), Dst(10, 0),        // dcl_2d s0
        Ins(66, 3), Dst(0, 0), Src(3, 0), Src(10, 0),            // texld r0, t0, s0
        Ins(5, 3), Dst(0, 0), Src(0, 0), Src(1, 0),              // mul r0, r0, v0
        Ins(65, 1), Dst(0, 0),                                   // texkill r0
        Ins(1, 2), Dst(8, 0), Src(0, 0),                         // mov oC0, r0
        0x0000FFFF};
    TranslatedShader out;
    std::string error;
    Check(TranslateD3D9Shader(t.data(), t.size(), &out, &error), "ps2: " + error);
    const std::string hlsl = BuildHlsl(out);
    Check(out.samplers[0] == SamplerType::Tex2D, "sampler type");
    Check(Has(hlsl, "Texture2D t0 : register(t0);") && Has(hlsl, "t0.Sample(s0, (g_in.t0).xy)"),
          "texld");
    Check(Has(hlsl, "r0 * g_in.d0"), "color input v0");
    Check(Has(hlsl, "if (any((r0).xyz < 0)) discard;"), "texkill");
    Check(Has(hlsl, "oC0.xyzw = (r0).xyzw;") && Has(hlsl, "mds_alpha_test(oC0.a);"),
          "output + alpha test");
    if (g_failures)
        std::printf("%s\n", hlsl.c_str());
}

void TestPs3ControlFlow() {
    // ps_3_0: dcl_texcoord1 v0; defi i0, 3,0,1,0; loop aL, i0; add r0, r0, c[aL]; endloop;
    // if b2; mov oC0, r0; else; mov oC0, v0; endif; vFace via cmp.
    const std::uint32_t aLtoken = Reg(15, 0) | (0xE4u << 16);
    const std::uint32_t cRel = Src(2, 0) | (1u << 13);
    const std::vector<std::uint32_t> t = {
        0xFFFF0300,
        Ins(31, 2), 0x80000000u | 5 | (1u << 16), Dst(1, 0),   // dcl_texcoord1 v0
        Ins(48, 5), Dst(7, 0), 3, 0, 1, 0,                      // defi i0
        Ins(27, 2), aLtoken, Src(7, 0),                         // loop aL, i0
        Ins(2, 4), Dst(0, 0), Src(0, 0), cRel, aLtoken,         // add r0, r0, c0[aL]
        Ins(29, 0),                                             // endloop
        Ins(40, 1), Src(14, 2),                                 // if b2
        Ins(1, 2), Dst(8, 0), Src(0, 0),
        Ins(42, 0),                                             // else
        Ins(1, 2), Dst(8, 0), Src(1, 0),
        Ins(43, 0),                                             // endif
        0x0000FFFF};
    TranslatedShader out;
    std::string error;
    Check(TranslateD3D9Shader(t.data(), t.size(), &out, &error), "ps3: " + error);
    const std::string hlsl = BuildHlsl(out);
    Check(out.intDefs.size() == 1 && out.intDefs[0].value[0] == 3, "defi");
    Check(Has(hlsl, "asint(c[256])") && Has(hlsl, "aL0 = li0.y;") && Has(hlsl, "aL0 += li0.z;"),
          "loop");
    Check(Has(hlsl, "c[0 + aL0]"), "aL relative constant");
    Check(Has(hlsl, "if ((asuint(c[272].z) != 0)) {") && Has(hlsl, "} else {"), "if b2 / else");
    Check(Has(hlsl, "g_in.t1"), "ps3 input mapping");
    if (g_failures)
        std::printf("%s\n", hlsl.c_str());
}

void TestPs1() {
    // ps_1_1: tex t0; texcoord t1; mul r0, t0, v0; add_x2 r0, r0, t1
    const std::uint32_t ps11[] = {0xFFFF0101, 0x42, 0xB00F0000, 0x40, 0xB00F0001,
                                  0x05, 0x800F0000, 0xB0E40000, 0x90E40000,
                                  0x02, 0x810F0000, 0x80E40000, 0xB0E40001, 0x0000FFFF};
    TranslatedShader out;
    std::string error;
    Check(TranslateD3D9Shader(ps11, sizeof(ps11) / 4, &out, &error), "ps_1_1 translated");
    const std::string hlsl = BuildHlsl(out);
    Check(Has(hlsl, "tx0.xyzw = (t0.Sample(s0, (g_in.t0).xy)).xyzw;"), "ps_1_1 tex");
    Check(Has(hlsl, "saturate(float4(g_in.t1.xyz, 1))"), "ps_1_1 texcoord");
    Check(Has(hlsl, "((r0 + tx1) * 2.0)"), "ps_1_x _x2 modifier");
    Check(Has(hlsl, "oC0 = r0;"), "ps_1_x colour output");
    Check(Has(hlsl, "mds_fog(oC0.rgb"), "fog after ps_1_x");
}

void TestRejects() {
    TranslatedShader out;
    std::string error;
    const std::uint32_t bad[] = {0x12345678, 0};
    Check(!TranslateD3D9Shader(bad, 2, &out, &error), "garbage rejected");
}
} // namespace

int main() {
    TestVs3();
    TestPs2();
    TestPs3ControlFlow();
    TestPs1();
    TestRejects();
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}

// Smoothed outline normals, and compute-shader skinning against the CPU workers:
// every value of the vertex, outline and smooth-normal streams is drawn into a
// float target and compared.
#include <Windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../src/model/outline_normals.hpp"
#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/skinning_options.hpp"

using namespace mikudancestudio;

namespace {
int g_failures = 0;
void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAILED: %s\n", what.c_str());
        ++g_failures;
    }
}
bool Is(const float* v, float x, float y, float z) {
    return std::fabs(v[0] - x) < 1e-4f && std::fabs(v[1] - y) < 1e-4f && std::fabs(v[2] - z) < 1e-4f;
}

// A cube whose faces have vertices of their own, as models are split.
void Cube(std::vector<float>* pose, std::vector<std::int32_t>* indices) {
    for (int axis = 0; axis < 3; ++axis)
        for (int side = -1; side <= 1; side += 2) {
            const std::int32_t first = static_cast<std::int32_t>(pose->size() / 6);
            for (int k = 0; k < 4; ++k) {
                float v[6] = {};
                v[axis] = static_cast<float>(side);
                v[(axis + 1) % 3] = k & 1 ? 1.0f : -1.0f;
                v[(axis + 2) % 3] = k & 2 ? 1.0f : -1.0f;
                v[3 + axis] = static_cast<float>(side);
                pose->insert(pose->end(), v, v + 6);
            }
            for (const int k : {0, 1, 2, 2, 1, 3})
                indices->push_back(first + k);
        }
}

void TestNormals() {
    std::vector<float> pose;
    std::vector<std::int32_t> indices;
    Cube(&pose, &indices);
    std::vector<float> n = SmoothOutlineNormals(pose.data(), pose.size() / 6, indices.data(), indices.size());
    const float d = 1 / std::sqrt(3.0f);
    bool diagonal = true;
    for (std::size_t v = 0; v < pose.size() / 6; ++v)
        diagonal = diagonal && Is(&n[v * 3], pose[v * 6] * d, pose[v * 6 + 1] * d, pose[v * 6 + 2] * d);
    Check(diagonal, "cube: one diagonal normal per corner, whatever the triangulation");

    // Both sides of a sheet on the same points.
    const float sheet[] = {0, 0, 0, 0, 0, -1, 1, 0, 0, 0, 0, -1, 0, 1, 0, 0, 0, -1,
                           0, 0, 0, 0, 0, 1,  1, 0, 0, 0, 0, 1,  0, 1, 0, 0, 0, 1};
    const std::int32_t both[] = {0, 1, 2, 3, 5, 4};
    n = SmoothOutlineNormals(sheet, 6, both, 6);
    Check(Is(&n[0], 0, 0, -1) && Is(&n[9], 0, 0, 1), "the two sides of a sheet stay apart");

    // A UV seam: equal normals, not of unit length; and a vertex without copies.
    const float seam[] = {0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 2, 0, 5, 0, 0, 0.6f, 0.8f, 0, 6, 0, 0, 0, 0, 0};
    const std::int32_t broken[] = {0, 1, 99, 0, -1, 2};
    n = SmoothOutlineNormals(seam, 4, broken, 6);
    Check(Is(&n[0], 0, 1, 0) && Is(&n[3], 0, 1, 0), "a seam keeps its normal");
    Check(Is(&n[6], 0.6f, 0.8f, 0), "a vertex without copies keeps its own normal");
    Check(Is(&n[9], 0, 0, 0), "no normal at all");
}

// ---- a model with every weight type --------------------------------------------
constexpr int kBones = 5;
struct Model {
    std::unique_ptr<mdl::ModelRecord> record = std::make_unique<mdl::ModelRecord>();
    std::vector<mdl::BoneRecord> bones{kBones};
    std::vector<mdl::PmxVertex> pmx;
    std::vector<mdl::PmdVertex> pmd;
    std::vector<mdl::ModelMaterialRecord> materials{2};
    std::vector<std::int32_t> indices;
    std::vector<mdl::MorphRecord> morphs{2};
    mdl::PmdVertexMorphEntry base{}, offset{};

    Model(bool isPmx, int copies, unsigned uvs) {
        std::vector<float> pose;
        for (int i = 0; i < copies; ++i)
            Cube(&pose, &indices);
        const std::size_t count = pose.size() / 6;
        pmx.resize(count);
        pmd.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            const int cube = static_cast<int>(i / 24);
            float* p = isPmx ? pmx[i].position : pmd[i].position;
            float* n = isPmx ? pmx[i].normal : pmd[i].normal;
            for (int c = 0; c < 3; ++c) {
                p[c] = pose[i * 6 + c] + (c == 0 ? cube * 0.05f : 3.0f);
                n[c] = pose[i * 6 + 3 + c];
            }
            (isPmx ? pmx[i].uv : pmd[i].uv)[0] = static_cast<float>(i);
            if (!isPmx) {
                pmd[i].bone[0] = static_cast<std::int16_t>(cube % kBones);
                pmd[i].bone[1] = static_cast<std::int16_t>((cube + 1) % kBones);
                pmd[i].weightPercent = static_cast<std::int8_t>(cube * 7 % 101);
                pmd[i].edgeDisabled = cube % 5 == 4;
                continue;
            }
            mdl::PmxVertex& v = pmx[i];
            v.weightType = static_cast<mdl::PmxWeightType>(cube % 4);
            for (int k = 0; k < 4; ++k) {
                v.bone[k] = (cube / 4 + k) % kBones;
                v.weight[k] = 0.1f * static_cast<float>(k + 1);
            }
            if (cube % 7 == 6)
                v.bone[1] = -1; // no such bone
            for (int c = 0; c < 3; ++c) {
                v.sdef.center[c] = 0.5f + 0.1f * static_cast<float>(c);
                v.sdef.r0Offset[c] = 0.2f;
                v.sdef.r1Offset[c] = -0.3f;
            }
            v.edgeScale = 1.0f + 0.1f * static_cast<float>(cube % 3);
            v.hasPmxEdgeData = cube % 5 != 4;
            v.materialIndex = cube % 2;
            for (int c = 0; c < 4; ++c)
                for (int u = 0; u < 4; ++u)
                    v.additionalUvByComponent[c][u] = static_cast<float>(i) + 10.0f * static_cast<float>(u) + static_cast<float>(c);
        }
        for (auto& m : materials) {
            m.edgeSize = &m == materials.data() ? 1.0f : 2.0f;
            m.edgeColor[0] = 0.25f;
            m.edgeColor[2] = 0.5f;
            m.edgeColor[3] = 0.75f;
        }
        mdl::ModelRecord& r = *record;
        r.loadComplete = 1;
        r.physicsMode = isPmx ? 2 : 0;
        r.vertexCount = static_cast<std::uint32_t>(count);
        if (isPmx)
            r.pmxVertices = pmx.data();
        else
            r.rawVertices = pmd.data();
        r.pmxAdditionalUvCount = static_cast<decltype(r.pmxAdditionalUvCount)>(uvs);
        r.indices = indices.data();
        r.indexCount = static_cast<std::uint32_t>(indices.size());
        r.materials = materials.data();
        r.materialCount = 2;
        r.boneTable = bones.data();
        r.boneCount = kBones;
        r.edgeScale = 1;
        r.morphs = morphs.data();
        r.morphCount = 2;
        // Morph 1 moves the first vertex; morph 0 is the base of all of them.
        const float* first = isPmx ? pmx[0].position : pmd[0].position;
        std::memcpy(base.offset, first, 12);
        offset.offset[1] = 4;
        r.morph0Table = &base;
        r.morph0Count = 1;
        morphs[1].type = mdl::PmxMorphType::vertex;
        morphs[1].vertexEntries = &offset;
        morphs[1].offsetCount = 1;
        Pose(0);
    }
    ~Model() {
        for (auto* buffer : {record->vertexBuffer, record->vertexBuffer2})
            if (buffer != nullptr)
                buffer->Release();
    }
    void Pose(float t) {
        for (int b = 0; b < kBones; ++b) {
            const float angle = 0.4f * static_cast<float>(b) + t, s = std::sin(angle), c = std::cos(angle);
            float* m = bones[b].matInit;
            const int a = b % 3, d = (b + 1) % 3, e = (b + 2) % 3;
            std::memset(m, 0, 64);
            m[a * 5] = c;
            m[d * 5] = c;
            m[a * 4 + d] = s;
            m[d * 4 + a] = -s;
            m[e * 5] = 1;
            m[12] = static_cast<float>(b);
            m[13] = t;
            m[15] = 1;
        }
    }
};

// ---- reading a vertex stream back through a draw ---------------------------------
const char kShader[] = R"(
float4 which : register(c0);
struct Out { float4 pos : POSITION; float4 value : TEXCOORD0; };
#ifdef EDGE
Out VS(float3 p : POSITION, float4 color : COLOR0, float index : PSIZE15) {
    float4 value = which.x < 0.5 ? float4(p, 1) : color;
#else
Out VS(float3 p : POSITION, float3 n : NORMAL, float2 uv : TEXCOORD0, float4 a : TEXCOORD1, float4 b : TEXCOORD2,
       float3 smooth_ : NORMAL1, float index : PSIZE15) {
    float4 value = float4(p, 1);
    if (which.x > 0.5) value = float4(n, 1);
    if (which.x > 1.5) value = float4(uv, 0, 1);
    if (which.x > 2.5) value = a;
    if (which.x > 3.5) value = b;
    if (which.x > 4.5) value = float4(smooth_, 1);
#endif
    Out o;
    const float y = floor(index / 64);
    o.pos = float4((index - y * 64) / 32 - 1, 1 - y / 32, 0, 1);
    o.value = value;
    return o;
}
float4 PS(float4 value : TEXCOORD0) : COLOR0 { return value; }
)";

struct Reader {
    IDirect3DDevice9* device;
    IDirect3DVertexShader9* vs[2] = {};
    IDirect3DPixelShader9* ps = nullptr;
    IDirect3DVertexDeclaration9* layouts[3] = {}; // main without and with two more UVs, edge
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;

    explicit Reader(IDirect3DDevice9* d) : device(d) {
        for (int i = 0; i < 3; ++i) {
            rhi::ShaderCompileRequest request;
            const std::string source = (i == 1 ? "#define EDGE\n" : "") + std::string(kShader);
            request.source = source.c_str();
            request.length = source.size();
            request.entryPoint = i == 2 ? "PS" : "VS";
            request.target = i == 2 ? "ps_3_0" : "vs_3_0";
            rhi::ShaderCompileResult result;
            Check(rhi::CompileShaderEx(request, &result), "compile: " + result.messages);
            const auto* code = reinterpret_cast<const DWORD*>(result.bytecode.data());
            if (i == 2)
                device->CreatePixelShader(code, &ps);
            else
                device->CreateVertexShader(code, &vs[i]);
        }
        const D3DVERTEXELEMENT9 position{0, 0, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_POSITION, 0};
        const D3DVERTEXELEMENT9 normal{0, 12, D3DDECLTYPE_FLOAT3, 0, D3DDECLUSAGE_NORMAL, 0};
        const D3DVERTEXELEMENT9 uv{0, 24, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, 0};
        const D3DVERTEXELEMENT9 end = D3DDECL_END();
        const D3DVERTEXELEMENT9 plain[] = {position, normal, uv, end};
        const D3DVERTEXELEMENT9 more[] = {position,
                                          normal,
                                          uv,
                                          {0, 32, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 1},
                                          {0, 48, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_TEXCOORD, 2},
                                          end};
        const D3DVERTEXELEMENT9 edge[] = {position, {0, 12, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}, end};
        device->CreateVertexDeclaration(plain, &layouts[0]);
        device->CreateVertexDeclaration(more, &layouts[1]);
        device->CreateVertexDeclaration(edge, &layouts[2]);
        device->CreateRenderTarget(64, 64, D3DFMT_A32B32G32R32F, D3DMULTISAMPLE_NONE, 0, FALSE, &target, nullptr);
        device->CreateOffscreenPlainSurface(64, 64, D3DFMT_A32B32G32R32F, D3DPOOL_SYSTEMMEM, &copy, nullptr);
        Check(vs[0] && vs[1] && ps && layouts[0] && layouts[1] && layouts[2] && target && copy, "test resources");
    }
    ~Reader() {
        for (IUnknown* object : {static_cast<IUnknown*>(vs[0]), static_cast<IUnknown*>(vs[1]), static_cast<IUnknown*>(ps),
                                 static_cast<IUnknown*>(layouts[0]), static_cast<IUnknown*>(layouts[1]),
                                 static_cast<IUnknown*>(layouts[2]), static_cast<IUnknown*>(target),
                                 static_cast<IUnknown*>(copy)})
            if (object != nullptr)
                object->Release();
    }
    // 4 floats per vertex.
    std::vector<float> Read(const mdl::ModelRecord& model, bool edge, int which) {
        std::vector<float> values;
        const UINT stride = edge ? 16 : 32 + 16 * model.pmxAdditionalUvCount;
        IDirect3DSurface9 *before = nullptr, *depth = nullptr;
        device->GetRenderTarget(0, &before);
        device->GetDepthStencilSurface(&depth);
        device->SetDepthStencilSurface(nullptr);
        device->SetRenderTarget(0, target);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetVertexShader(vs[edge ? 1 : 0]);
        device->SetPixelShader(ps);
        device->SetVertexDeclaration(layouts[edge ? 2 : model.pmxAdditionalUvCount != 0 ? 1 : 0]);
        const float constant[4] = {static_cast<float>(which), 0, 0, 0};
        device->SetVertexShaderConstantF(0, constant, 1);
        device->SetStreamSource(0, edge ? model.vertexBuffer2 : model.vertexBuffer, 0, stride);
        device->BeginScene();
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0);
        device->DrawPrimitive(D3DPT_POINTLIST, 0, model.vertexCount);
        device->EndScene();
        D3DLOCKED_RECT locked{};
        if (SUCCEEDED(device->GetRenderTargetData(target, copy)) &&
            SUCCEEDED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
            for (UINT i = 0; i < model.vertexCount; ++i) {
                const auto* row = reinterpret_cast<const float*>(static_cast<const char*>(locked.pBits) + i / 64 * locked.Pitch);
                values.insert(values.end(), row + i % 64 * 4, row + i % 64 * 4 + 4);
            }
            copy->UnlockRect();
        }
        device->SetRenderTarget(0, before);
        device->SetDepthStencilSurface(depth);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        if (before != nullptr)
            before->Release();
        if (depth != nullptr)
            depth->Release();
        Check(values.size() == std::size_t(model.vertexCount) * 4, "read back");
        return values;
    }
};

void Compare(const std::vector<float>& a, const std::vector<float>& b, const std::string& what,
             float tolerance = 2e-5f) {
    float worst = 0;
    std::size_t at = 0;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        const float difference = std::fabs(a[i] - b[i]) / (std::max)(1.0f, std::fabs(a[i]));
        if (!(difference <= worst)) {
            worst = difference;
            at = i;
        }
    }
    const bool same = a.size() == b.size() && !a.empty() && worst < tolerance;
    Check(same, what + (same ? "" : ": vertex " + std::to_string(at / 4) + " differs by " + std::to_string(worst)));
}

bool (*g_real)(mdl::ModelRecord*, float, bool) = nullptr;
int g_onGpu = 0;
bool Counted(mdl::ModelRecord* model, float distance, bool opaque) {
    const bool done = g_real(model, distance, opaque);
    g_onGpu += done;
    return done;
}

std::vector<unsigned char> Copy(IDirect3DVertexBuffer9* buffer) {
    D3DVERTEXBUFFER_DESC desc{};
    buffer->GetDesc(&desc);
    void* data = nullptr;
    std::vector<unsigned char> bytes;
    if (SUCCEEDED(buffer->Lock(0, 0, &data, D3DLOCK_READONLY)))
        bytes.assign(static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + desc.Size);
    buffer->Unlock();
    return bytes;
}

void TestModel(MMDApp* app, IDirect3DDevice9* device, Reader& reader, bool pmx, unsigned uvs, const std::string& name) {
    Model model(pmx, 40, uvs);
    mdl::ModelRecord& r = *model.record;
    const UINT stride = 32 + 16 * uvs;
    device->CreateVertexBuffer(stride * r.vertexCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &r.vertexBuffer, nullptr);
    device->CreateVertexBuffer(16 * r.vertexCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &r.vertexBuffer2, nullptr);
    void* data = nullptr;
    r.vertexBuffer2->Lock(0, 0, &data, 0);
    for (UINT i = 0; i < r.vertexCount; ++i) // SetModelColor
        static_cast<mdl::EdgeVertex*>(data)[i].diffuse = 0xFF204060u;
    r.vertexBuffer2->Unlock();
    app->ModelSlot(0) = &r;
    AttachVertexFrames(&r);
    app->CameraFov() = 0.5f;
    app->CameraDistance() = -4000;
    const float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

    struct Values {
        std::vector<std::vector<float>> streams;
    };
    const auto skin = [&](bool gpu, bool smooth) {
        SetSkinningOptions(smooth, gpu);
        g_real = g_skinning.gpu;
        g_onGpu = 0;
        if (gpu)
            g_skinning.gpu = &Counted;
        UpdateModelVertexBuffers(app, &r, world);
        Check(g_onGpu == (gpu ? 1 : 0), name + (gpu ? ": skinned on the GPU" : ": skinned on the CPU"));
    };
    const auto read = [&] {
        Values v;
        for (int which = 0; which < (uvs != 0 ? 5 : 3); ++which)
            v.streams.push_back(reader.Read(r, false, which));
        v.streams.push_back(reader.Read(r, true, 0));
        v.streams.push_back(reader.Read(r, true, 1));
        return v;
    };
    for (int step = 0; step < 4; ++step) {
        const std::string at = name + " step " + std::to_string(step);
        model.Pose(0.3f * static_cast<float>(step));
        model.morphs[1].value = step == 2 ? 0.5f : 0.0f; // moves, then back
        const bool smooth = step != 1;
        skin(false, smooth);
        const Values cpu = read();
        const std::vector<unsigned char> cpuMain = Copy(r.vertexBuffer), cpuEdge = Copy(r.vertexBuffer2);
        skin(true, smooth);
        const Values gpu = read();
        for (std::size_t s = 0; s < cpu.streams.size(); ++s)
            Compare(cpu.streams[s], gpu.streams[s], at + " stream " + std::to_string(s));
        if (step == 0) {
            // NORMAL1 from the GPU: unit normals, equal for the corners of a cube.
            const std::vector<float> n = reader.Read(r, false, 5);
            std::vector<float> expected(n.size());
            const std::vector<float> rest = *OutlineNormals(r);
            std::vector<float> in(n.size()), out(n.size());
            for (UINT i = 0; i < r.vertexCount; ++i)
                std::memcpy(&in[i * 4], &rest[i * 3], 12);
            RotateModelVectors(r, in.data(), nullptr, r.vertexCount, out.data());
            for (UINT i = 0; i < r.vertexCount; ++i) {
                const float l = std::sqrt(out[i * 4] * out[i * 4] + out[i * 4 + 1] * out[i * 4 + 1] + out[i * 4 + 2] * out[i * 4 + 2]);
                for (int c = 0; c < 3; ++c)
                    expected[i * 4 + c] = l > 1e-6f ? out[i * 4 + c] / l : 0;
                expected[i * 4 + 3] = 1;
            }
            Compare(expected, n, at + " smoothed normals", 1e-4f); // short blended ones lose digits
        }
        if (step == 3) {
            // Reading the buffer gives what the CPU would have written, then the
            // next frames are left to the CPU.
            Check(Copy(r.vertexBuffer) == cpuMain && Copy(r.vertexBuffer2) == cpuEdge, at + ": CPU copies on demand");
            g_onGpu = 0;
            UpdateModelVertexBuffers(app, &r, world);
            Check(g_onGpu == 0, at + ": back to the CPU while something reads the vertices");
            const Values again = read();
            for (std::size_t s = 0; s < cpu.streams.size(); ++s)
                Compare(cpu.streams[s], again.streams[s], at + " again " + std::to_string(s));
        }
    }

    // With the smoothed normals the copies of a corner stay together.
    skin(false, true);
    const std::vector<unsigned char> bytes = Copy(r.vertexBuffer2);
    const auto* edge = reinterpret_cast<const mdl::EdgeVertex*>(bytes.data());
    bool closed = true;
    for (UINT a = 0; a < 24; ++a)
        for (UINT b = 0; b < 24; ++b) {
            const float* p = pmx ? r.pmxVertices[a].position : r.rawVertices[a].position;
            const float* q = pmx ? r.pmxVertices[b].position : r.rawVertices[b].position;
            if (std::memcmp(p, q, 12) == 0)
                closed = closed && Is(edge[a].position, edge[b].position[0], edge[b].position[1], edge[b].position[2]);
        }
    Check(closed, name + ": the outline has no gaps");
    app->ModelSlot(0) = nullptr;
    SetSkinningOptions(false, false);
}

// A driver whose results are not those of the CPU: the model is left to the CPU.
void TestCheck(IDirect3DDevice9* device, const std::string& name) {
    constexpr UINT kCount = 100;
    for (const bool wrong : {false, true}) {
        IDirect3DVertexBuffer9 *main = nullptr, *edge = nullptr;
        device->CreateVertexBuffer(32 * kCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &main,
                                   nullptr);
        device->CreateVertexBuffer(16 * kCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &edge,
                                   nullptr);
        std::vector<d3d9rhi::SkinVertex> vertices(kCount);
        std::vector<float> moving(kCount * 5);
        for (UINT i = 0; i < kCount; ++i) {
            vertices[i].kind = 1 | 0x100;
            vertices[i].normal[2] = vertices[i].weight[0] = vertices[i].edgeScale = 1;
            moving[i * 5] = static_cast<float>(i);
        }
        const float bones[32] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 7, 0, 1}; // up by 7
        const std::uint32_t materials[2] = {0x3F800000u, 0};
        d3d9rhi::SkinningInput input;
        input.vertexCount = kCount;
        input.boneCount = input.materialCount = 1;
        input.vertices = vertices.data();
        input.vertexRevision = input.movingRevision = 1;
        input.moving = moving.data();
        input.bones = bones;
        input.materials = materials;
        input.edgeDistance = 0.5f;
        input.cpu = [&](void* mainOut, void* edgeOut) {
            for (UINT i = 0; i < kCount; ++i) {
                const float up = wrong && i == 40 ? 8.0f : 7.0f, x = static_cast<float>(i);
                const float vertex[8] = {x, up, 0, 0, 0, 1, 0, 0}, line[3] = {x, up, 0.5f};
                std::memcpy(static_cast<char*>(mainOut) + i * 32, vertex, 32);
                std::memcpy(static_cast<char*>(edgeOut) + i * 16, line, 12);
            }
            return true;
        };
        const bool first = d3d9rhi::SkinVertices(device, main, edge, input);
        const bool second = d3d9rhi::SkinVertices(device, main, edge, input);
        Check(first == !wrong && second == !wrong,
              name + (wrong ? ": wrong results are given up" : ": right results are kept"));
        main->Release();
        edge->Release();
    }
}

// Models that come and go while the GPU still draws the last ones.
void TestChurn(MMDApp* app, IDirect3DDevice9* device, Reader& reader, int rounds,
               const std::string& name) {
    const float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (int round = 0; round < rounds; ++round) {
        Model model(round % 3 != 2, 5 + round * 7 % 40, 0);
        mdl::ModelRecord& r = *model.record;
        device->CreateVertexBuffer(32 * r.vertexCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED,
                                   &r.vertexBuffer, nullptr);
        device->CreateVertexBuffer(16 * r.vertexCount, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED,
                                   &r.vertexBuffer2, nullptr);
        app->ModelSlot(0) = &r;
        AttachVertexFrames(&r);
        for (int frame = 0; frame < 4; ++frame) {
            SetSkinningOptions(frame % 2 == 0, frame != 2); // also back to the CPU and on again
            model.Pose(0.1f * static_cast<float>(frame + round));
            UpdateModelVertexBuffers(app, &r, world);
            if (frame == 3 && round % 4 == 0)
                Check(reader.Read(r, false, 0).size() == std::size_t(r.vertexCount) * 4,
                      name + ": churn");
            device->Present(nullptr, nullptr, nullptr, nullptr);
        }
        app->ModelSlot(0) = nullptr;
    }
    SetSkinningOptions(false, false);
}

int g_rounds = 24;

bool Run(MMDApp* app, rhi::Backend backend, const std::string& name) {
    std::string error;
    IDirect3D9* d3d = d3d9rhi::CreateDirect3D9OnRhi(backend, {}, &error);
    if (d3d == nullptr) {
        std::printf("%s unavailable: %s\n", name.c_str(), error.c_str());
        return false;
    }
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
    D3DPRESENT_PARAMETERS pp{};
    pp.BackBufferWidth = pp.BackBufferHeight = 64;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = window;
    pp.Windowed = TRUE;
    IDirect3DDevice9* device = nullptr;
    d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    Check(device != nullptr, name + ": device");
    if (device != nullptr) {
        {
            Reader reader(device);
            TestModel(app, device, reader, true, 0, name + " PMX");
            TestModel(app, device, reader, true, 2, name + " PMX with UVs");
            TestModel(app, device, reader, false, 0, name + " PMD");
            TestCheck(device, name);
            TestChurn(app, device, reader, g_rounds, name);
        }
        device->Release();
    }
    d3d->Release();
    DestroyWindow(window);
    return true;
}
} // namespace

// gpu_skinning_test [rounds of models that come and go]
int main(int argc, char** argv) {
    if (argc > 1)
        g_rounds = std::atoi(argv[1]);
    TestNormals();
    auto app = std::make_unique<MMDApp>();
    std::memset(static_cast<void*>(&app->state), 0, sizeof(app->state));
    g_Block = app.get();
    const bool ran11 = Run(app.get(), rhi::Backend::D3D11, "D3D11");
    const bool ran12 = Run(app.get(), rhi::Backend::D3D12, "D3D12");
    g_Block = nullptr;
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    if (!ran11 && !ran12)
        return 77;
    std::printf("PASS\n");
    return 0;
}

#include "skinning.hpp"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::d3d9rhi {
namespace {

// The arithmetic of the CPU workers (src/model/model_skinning.cpp), one vertex per
// thread.
constexpr char kShader[] = R"(
cbuffer Constants : register(b0) {
    uint4 counts;   // vertices, bones, dwords per moving vertex, dwords per output vertex
    uint4 options;  // outline along the smoothed normal, edge colour, use it, 0
    float4 edge;    // outline distance
};
ByteAddressBuffer Vertices : register(t0);  // SkinVertex
ByteAddressBuffer Moving : register(t1);    // position, uv, additional uvs
ByteAddressBuffer Bones : register(t2);     // rows of the matrix (xyz) and a quaternion (w)
ByteAddressBuffer Materials : register(t3); // edge size, packed colour
RWByteAddressBuffer Main : register(u0);
RWByteAddressBuffer Edge : register(u1);
RWByteAddressBuffer Smooth : register(u2);

static const uint VERTEX = 27 * 4;

struct Bone {
    float3 x, y, z, t;
    float4 q;
};
Bone LoadBone(int index) {
    // Bones the model does not have move everything to the origin.
    const uint at = (index >= 0 && uint(index) < counts.y ? uint(index) : counts.y) * 64;
    const float4 a = asfloat(Bones.Load4(at)), b = asfloat(Bones.Load4(at + 16));
    const float4 c = asfloat(Bones.Load4(at + 32)), d = asfloat(Bones.Load4(at + 48));
    Bone bone;
    bone.x = a.xyz;
    bone.y = b.xyz;
    bone.z = c.xyz;
    bone.t = d.xyz;
    bone.q = float4(a.w, b.w, c.w, d.w);
    return bone;
}
float3 Turn(Bone b, float3 v) { return v.x * b.x + v.y * b.y + v.z * b.z; }
float3 Move(Bone b, float3 v) { return Turn(b, v) + b.t; }
float3 Rotate(float4 q, float3 v) { return v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    const uint i = id.x + id.y * 64 * 32768;
    if (i >= counts.x)
        return;
    const uint at = i * VERTEX, from = i * counts.z * 4, to = i * counts.w * 4;
    const float3 normal = asfloat(Vertices.Load3(at));
    const float3 smooth_ = asfloat(Vertices.Load3(at + 12));
    const int4 bones = asint(Vertices.Load4(at + 24));
    const float4 weights = asfloat(Vertices.Load4(at + 40));
    const uint kind = Vertices.Load(at + 104);
    const float3 position = asfloat(Moving.Load3(from));

    float3 P = position, N = normal, S = smooth_;
    const uint type = kind & 0xFF;
    const Bone b0 = LoadBone(bones.x);
    if (type == 1) {
        P = Move(b0, position);
        N = Turn(b0, normal);
        S = Turn(b0, smooth_);
    } else if (type == 2) {
        const Bone b1 = LoadBone(bones.y);
        const float w = weights.x, v = 1 - w;
        P = Move(b1, position) * v + Move(b0, position) * w;
        N = Turn(b1, normal) * v + Turn(b0, normal) * w;
        S = Turn(b1, smooth_) * v + Turn(b0, smooth_) * w;
    } else if (type == 3) {
        const Bone b1 = LoadBone(bones.y), b2 = LoadBone(bones.z), b3 = LoadBone(bones.w);
        P = Move(b1, position) * weights.y + Move(b0, position) * weights.x + Move(b2, position) * weights.z +
            Move(b3, position) * weights.w;
        N = Turn(b0, normal) * weights.x + Turn(b1, normal) * weights.y + Turn(b2, normal) * weights.z +
            Turn(b3, normal) * weights.w;
        S = Turn(b0, smooth_) * weights.x + Turn(b1, smooth_) * weights.y + Turn(b2, smooth_) * weights.z +
            Turn(b3, smooth_) * weights.w;
    } else if (type == 4) {
        const Bone b1 = LoadBone(bones.y);
        const float3 center = asfloat(Vertices.Load3(at + 56));
        const float3 r0 = asfloat(Vertices.Load3(at + 68)), r1 = asfloat(Vertices.Load3(at + 80));
        const float w = weights.x, v = 1 - w;
        const float3 middle = Move(b0, center) * w + Move(b1, center) * v;
        const float3 arms = Turn(b0, r0) * w + Turn(b1, r1) * v;
        // Nlerp along the shorter way.
        const float side = dot(b0.q, b1.q) >= 0 ? 1.0f : -1.0f;
        float4 q = b0.q + (b1.q * side - b0.q) * v;
        const float l = length(q);
        q = l > 0 ? q / l : float4(0, 0, 0, 1);
        P = Rotate(q, position - center) + ((arms + middle) + middle) * 0.5f;
        N = Rotate(q, normal);
        S = Rotate(q, smooth_);
    }

    Main.Store3(to, asuint(P));
    Main.Store3(to + 12, asuint(N));
    [loop] for (uint d = 3; d < counts.z; ++d)
        Main.Store(to + (d + 3) * 4, Moving.Load(from + d * 4));

    const uint2 material = Materials.Load2(Vertices.Load(at + 100) * 8);
    const bool drawn = (kind & 0x100) != 0;
    // Vertices without an outline shrink into the model.
    const float amount = drawn ? edge.x * asfloat(Vertices.Load(at + 96)) * asfloat(material.x) : -0.005f;
    const float3 along = drawn && options.x != 0 ? S : N;
    Edge.Store4(i * 16, uint4(asuint(P + along * amount), options.z != 0 ? options.y : material.y));

    const float l2 = dot(S, S);
    Smooth.Store3(i * 12, asuint(l2 > 1e-12f ? S * rsqrt(l2) : S));
}
)";
static_assert(sizeof(SkinVertex) == 27 * 4, "layout of the shader's Vertices");

bool Upload(rhi::Device& device, rhi::Context& context, SkinState::Source& source, const void* data,
            std::size_t bytes, std::uint64_t revision, std::uint64_t* uploaded) {
    if (source.buffer && source.bytes == bytes && revision != 0 && source.revision == revision)
        return true;
    if (!source.buffer || source.bytes != bytes) {
        source.buffer = device.CreateBuffer({bytes, rhi::BindShaderResource, rhi::Usage::Default}, nullptr);
        source.bytes = bytes;
        if (!source.buffer)
            return false;
    }
    context.UpdateBuffer(source.buffer.get(), data, bytes);
    *uploaded += bytes;
    source.revision = revision;
    return true;
}

bool Allocate(rhi::Device& device, SkinState::Output& output, std::size_t bytes) {
    if (!output.buffer || output.bytes != bytes) {
        output.buffer =
            device.CreateBuffer({bytes, rhi::BindVertex | rhi::BindUnorderedAccess, rhi::Usage::Default}, nullptr);
        output.bytes = bytes;
    }
    return output.buffer != nullptr;
}

} // namespace

void SkinState::FillCopies(bool reader) {
    if (!stale)
        return;
    stale = false;
    if (reader)
        cpuTurns = 120;
    std::vector<std::uint8_t> spare[2]; // for a buffer that is gone
    void* memory[2];
    for (int i = 0; i < 2; ++i) {
        memory[i] = copies[i];
        if (memory[i] == nullptr) {
            spare[i].resize(copyBytes[i]);
            memory[i] = spare[i].data();
        }
    }
    if (cpu)
        cpu(memory[0], memory[1]);
}

bool Skinner::Run(rhi::Device& device, rhi::Context& context, SkinState& state, const SkinningInput& input,
                  std::uint32_t mainStride, std::uint32_t edgeColor, std::uint64_t* uploaded) {
    if (!shader_) {
        if (failed_)
            return false;
        rhi::ShaderCompileRequest request;
        request.source = kShader;
        request.length = sizeof(kShader) - 1;
        request.sourceName = "d3d9rhi_skinning";
        request.entryPoint = "main";
        request.target = "cs_5_0";
        rhi::ShaderCompileResult result;
        if (rhi::CompileShaderEx(request, &result))
            shader_ = device.CreateShader(rhi::ShaderStage::Compute, result.bytecode.data(), result.bytecode.size());
        if (!shader_) {
            failed_ = true;
            rhi::DebugLog("d3d9rhi: skinning shader failed: " + result.messages);
            return false;
        }
    }
    const std::size_t count = input.vertexCount;
    if (!Upload(device, context, state.vertices, input.vertices, count * sizeof(SkinVertex), input.vertexRevision,
                uploaded) ||
        !Upload(device, context, state.moving, input.moving, count * input.movingFloats * 4, input.movingRevision,
                uploaded) ||
        !Upload(device, context, state.bones, input.bones, (std::size_t(input.boneCount) + 1) * 64, 0, uploaded) ||
        !Upload(device, context, state.materials, input.materials, std::size_t(input.materialCount) * 8, 0,
                uploaded) ||
        !Allocate(device, state.main, count * mainStride) || !Allocate(device, state.edge, count * 16) ||
        !Allocate(device, state.smooth, count * 12))
        return false;

    const std::uint32_t values[2][4] = {
        {input.vertexCount, input.boneCount, input.movingFloats, mainStride / 4},
        {input.smoothOutline ? 1u : 0u, edgeColor, input.keepEdgeColor ? 1u : 0u, 0}};
    rhi::Float4 constants[3] = {};
    std::memcpy(constants, values, sizeof(values));
    constants[2].x = input.edgeDistance;
    rhi::ComputeDispatch dispatch;
    dispatch.shader = shader_.get();
    dispatch.constants = constants;
    dispatch.constantCount = 3;
    dispatch.buffers[0] = state.vertices.buffer.get();
    dispatch.buffers[1] = state.moving.buffer.get();
    dispatch.buffers[2] = state.bones.buffer.get();
    dispatch.buffers[3] = state.materials.buffer.get();
    dispatch.uavBuffers[0] = state.main.buffer.get();
    dispatch.uavBuffers[1] = state.edge.buffer.get();
    dispatch.uavBuffers[2] = state.smooth.buffer.get();
    // At most 65535 groups in one dimension.
    const std::uint32_t groups = (input.vertexCount + 63) / 64;
    dispatch.groups[0] = groups < 32768 ? groups : 32768;
    dispatch.groups[1] = (groups + 32767) / 32768;
    return context.Dispatch(dispatch);
}

bool Skinner::Agrees(rhi::Device& device, const SkinState& state, const SkinningInput& input,
                     std::uint32_t mainStride) {
    const std::size_t count = input.vertexCount;
    std::vector<std::uint8_t> main, edge;
    if (!device.ReadBuffer(state.main.buffer.get(), &main) ||
        !device.ReadBuffer(state.edge.buffer.get(), &edge) || main.size() < count * mainStride ||
        edge.size() < count * 16)
        return false;
    std::vector<std::uint8_t> expectedMain(count * mainStride), expectedEdge(count * 16);
    if (!input.cpu(expectedMain.data(), expectedEdge.data()))
        return true; // nothing to compare with
    const auto differs = [](const std::uint8_t* a, const std::uint8_t* b, int floats) {
        for (int i = 0; i < floats; ++i) {
            float x, y;
            std::memcpy(&x, a + i * 4, 4);
            std::memcpy(&y, b + i * 4, 4);
            // Far more than rounding; an infinite value of the CPU is not judged.
            if (std::isfinite(y) && !(std::fabs(x - y) <= 0.01f + 0.001f * std::fabs(y)))
                return true;
        }
        return false;
    };
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < count; ++i)
        wrong += differs(&main[i * mainStride], &expectedMain[i * mainStride], 8) ||
                 differs(&edge[i * 16], &expectedEdge[i * 16], 3);
    if (wrong == 0)
        return true;
    rhi::DebugLog("d3d9rhi: GPU skinning is off for a model: " + std::to_string(wrong) + " of " +
                  std::to_string(count) + " vertices differ from the CPU");
    return false;
}

} // namespace mikudancestudio::d3d9rhi

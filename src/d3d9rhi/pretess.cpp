#include "pretess.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <utility>

namespace mikudancestudio::d3d9rhi {
namespace {

// One thread per source triangle writes its (N + 1)(N + 2) / 2 vertices.
constexpr char kShader[] = R"(
cbuffer Constants : register(b0) {
    uint4 batch;    // first triangle, triangles, factor, first vertex
    uint4 layout;   // stride, position offset, control stride, normal stride
    uint4 options;  // normal offset, renormalize offset, copy mask, 0
};
ByteAddressBuffer Source : register(t0);
ByteAddressBuffer Indices : register(t1);
ByteAddressBuffer Curved : register(t2);
ByteAddressBuffer Control : register(t3);
ByteAddressBuffer Normals : register(t4);
RWByteAddressBuffer Output : register(u0);

static const uint NONE = 0xFFFFFFFF;

float3 EdgePoint(float3 a, float3 b, float3 n, bool curved) {
    precise float3 p = 2 * a + b;
    if (curved)
        p -= dot(b - a, n) * n;
    return p / 3;
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= batch.y)
        return;
    const uint triangle_ = batch.x + id.x;
    const uint factor = batch.z;
    const uint perTriangle = (factor + 1) * (factor + 2) / 2;
    const uint stride = layout.x;
    const uint3 v = Indices.Load3(triangle_ * 12);
    const uint flags = Curved.Load(triangle_ * 4);
    const bool pn = layout.y != NONE && flags != 0;

    float3 P[3], N[3];
    [unroll] for (uint k = 0; k < 3; ++k) {
        P[k] = 0;
        N[k] = 0;
    }
    float3 b210 = 0, b120 = 0, b021 = 0, b012 = 0, b102 = 0, b201 = 0, b111 = 0;
    if (pn) {
        [unroll] for (uint k = 0; k < 3; ++k) {
            P[k] = asfloat(Control.Load3((v[k] * layout.z + layout.y) * 4));
            const float3 n = asfloat(Normals.Load3((v[k] * layout.w + options.x) * 4));
            const float l = dot(n, n);
            N[k] = l > 1e-12 ? n * rsqrt(l) : float3(0, 0, 0);
        }
        b210 = EdgePoint(P[0], P[1], N[0], (flags & 1) != 0);
        b120 = EdgePoint(P[1], P[0], N[1], (flags & 1) != 0);
        b021 = EdgePoint(P[1], P[2], N[1], (flags & 2) != 0);
        b012 = EdgePoint(P[2], P[1], N[2], (flags & 2) != 0);
        b102 = EdgePoint(P[2], P[0], N[2], (flags & 4) != 0);
        b201 = EdgePoint(P[0], P[2], N[0], (flags & 4) != 0);
        const float3 e = (b210 + b120 + b021 + b012 + b102 + b201) / 6;
        b111 = e + (e - (P[0] + P[1] + P[2]) / 3) / 2;
    }

    uint vertex = batch.w + id.x * perTriangle;
    [loop] for (uint i = 0; i <= factor; ++i) {
        [loop] for (uint j = 0; j <= factor - i; ++j, ++vertex) {
            const uint3 step_ = uint3(factor - i - j, i, j);
            const float3 w = float3(step_) / factor;
            const uint nearest = step_.x >= step_.y && step_.x >= step_.z ? 0
                                 : step_.y >= step_.z                     ? 1
                                                                          : 2;
            const bool corner = step_.x == factor || step_.y == factor || step_.z == factor;
            const uint target = vertex * stride * 4;
            [loop] for (uint d = 0; d < stride; ++d) {
                uint value;
                if (corner || (options.z & (1u << d)) != 0) {
                    value = Source.Load((v[nearest] * stride + d) * 4);
                } else {
                    value = asuint(w.x * asfloat(Source.Load((v.x * stride + d) * 4)) +
                                   w.y * asfloat(Source.Load((v.y * stride + d) * 4)) +
                                   w.z * asfloat(Source.Load((v.z * stride + d) * 4)));
                }
                Output.Store(target + d * 4, value);
            }
            if (corner)
                continue;
            if (options.y != NONE) {
                const float3 n = asfloat(Output.Load3(target + options.y * 4));
                const float l = dot(n, n);
                if (l > 1e-12)
                    Output.Store3(target + options.y * 4, asuint(n * rsqrt(l)));
            }
            if (pn) {
                const float a = w.x, b = w.y, c = w.z;
                precise float3 surface =
                    P[0] * (a * a * a) + P[1] * (b * b * b) + P[2] * (c * c * c) +
                    3 * (b210 * (a * a * b) + b120 * (a * b * b) + b201 * (a * a * c) +
                         b021 * (b * b * c) + b102 * (a * c * c) + b012 * (b * c * c)) +
                    6 * b111 * (a * b * c);
                const float3 flat_ = a * P[0] + b * P[1] + c * P[2];
                const float3 position = asfloat(Output.Load3(target + layout.y * 4));
                // layout.y is also the position's offset in the control stream
                Output.Store3(target + layout.y * 4, asuint(position + (surface - flat_)));
            }
        }
    }
}
)";

} // namespace

bool PreTessMesh::Build(const std::vector<std::uint32_t>& source,
                        const std::vector<std::uint8_t>& factors, const std::uint8_t* vertices,
                        std::uint32_t stride, std::uint32_t sourceVertices) {
    const std::uint32_t triangles = static_cast<std::uint32_t>(source.size() / 3);
    std::uint64_t vertexTotal = 0, triangleTotal = 0;
    batches.clear();
    firstTriangle.resize(triangles + 1);
    for (std::uint32_t t = 0; t < triangles; ++t) {
        const std::uint32_t n = factors[t];
        if (batches.empty() || batches.back().factor != n)
            batches.push_back({t, 0, n, static_cast<std::uint32_t>(vertexTotal)});
        ++batches.back().triangles;
        firstTriangle[t] = static_cast<std::uint32_t>(triangleTotal);
        vertexTotal += (n + 1) * (n + 2) / 2;
        triangleTotal += n * n;
        if (vertexTotal > kMaxPreTessellatedVertices)
            return false;
    }
    firstTriangle[triangles] = static_cast<std::uint32_t>(triangleTotal);
    vertexCount = static_cast<std::uint32_t>(vertexTotal);

    indices.clear();
    indices.reserve(static_cast<std::size_t>(triangleTotal) * 3);
    for (const Batch& batch : batches) {
        const std::uint32_t n = batch.factor;
        const auto at = [n](std::uint32_t i, std::uint32_t j) { return i * (n + 1) - i * (i - 1) / 2 + j; };
        std::uint32_t base = batch.firstVertex;
        for (std::uint32_t t = 0; t < batch.triangles; ++t, base += (n + 1) * (n + 2) / 2)
            for (std::uint32_t i = 0; i < n; ++i)
                for (std::uint32_t j = 0; j < n - i; ++j) {
                    indices.insert(indices.end(),
                                   {base + at(i, j), base + at(i + 1, j), base + at(i, j + 1)});
                    if (j + 1 < n - i)
                        indices.insert(indices.end(), {base + at(i + 1, j), base + at(i + 1, j + 1),
                                                       base + at(i, j + 1)});
                }
    }

    // An edge bends only when both of its triangles subdivide it alike and agree
    // on the normals at its ends; otherwise it stays straight, so that hard
    // edges, borders and factor changes do not open cracks.
    std::map<std::array<std::uint32_t, 3>, std::uint32_t> points;
    corners.resize(static_cast<std::size_t>(triangles) * 3);
    for (std::size_t c = 0; c < corners.size(); ++c) {
        std::array<std::uint32_t, 3> position{};
        std::memcpy(position.data(), vertices + static_cast<std::size_t>(source[c]) * stride, 12);
        corners[c] = points.emplace(position, static_cast<std::uint32_t>(points.size())).first->second;
    }
    (void)sourceVertices;
    struct Use {
        std::uint32_t triangle, edge, low, high; // source vertices at the two ends
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<Use>> edges;
    for (std::uint32_t t = 0; t < triangles; ++t)
        for (std::uint32_t e = 0; e < 3; ++e) {
            std::size_t a = t * 3 + e, b = t * 3 + (e + 1) % 3;
            if (corners[a] > corners[b])
                std::swap(a, b);
            edges[{corners[a], corners[b]}].push_back({t, e, source[a], source[b]});
        }
    const auto same = [&](std::uint32_t a, std::uint32_t b) {
        float x[3], y[3];
        std::memcpy(x, vertices + static_cast<std::size_t>(a) * stride + 12, 12);
        std::memcpy(y, vertices + static_cast<std::size_t>(b) * stride + 12, 12);
        const float xx = x[0] * x[0] + x[1] * x[1] + x[2] * x[2];
        const float yy = y[0] * y[0] + y[1] * y[1] + y[2] * y[2];
        const float xy = x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
        return xy > 0 && xy * xy >= 0.998f * xx * yy;
    };
    curved.assign(triangles, 0);
    for (const auto& edge : edges) {
        const auto& uses = edge.second;
        if (uses.size() != 2 || factors[uses[0].triangle] != factors[uses[1].triangle] ||
            !same(uses[0].low, uses[1].low) || !same(uses[0].high, uses[1].high))
            continue;
        for (const Use& use : uses)
            curved[use.triangle] |= 1u << use.edge;
    }
    weldRecords_.clear();
    return true;
}

const std::vector<std::uint32_t>& PreTessMesh::WeldRecords() {
    if (!weldRecords_.empty() || vertexCount == 0)
        return weldRecords_;
    weldRecords_.assign(static_cast<std::size_t>(vertexCount) * 3, 0);
    // The point's weights over welded corners, as reduced fractions.
    std::map<std::array<std::uint32_t, 7>, std::uint32_t> points;
    std::size_t vertex = 0;
    for (const Batch& batch : batches) {
        const std::uint32_t n = batch.factor;
        for (std::uint32_t t = batch.firstTriangle; t < batch.firstTriangle + batch.triangles; ++t)
            for (std::uint32_t i = 0; i <= n; ++i)
                for (std::uint32_t j = 0; j <= n - i; ++j, ++vertex) {
                    std::array<std::pair<std::uint32_t, std::uint32_t>, 3> parts{
                        {{corners[t * 3], n - i - j}, {corners[t * 3 + 1], i}, {corners[t * 3 + 2], j}}};
                    for (auto& p : parts)
                        if (p.second == 0)
                            p.first = 0xFFFFFFFFu;
                    std::sort(parts.begin(), parts.end());
                    std::uint32_t divisor = n;
                    for (const auto& p : parts)
                        for (std::uint32_t a = p.second; a != 0;) {
                            const std::uint32_t r = divisor % a;
                            divisor = a;
                            a = r;
                        }
                    const std::array<std::uint32_t, 7> key{
                        parts[0].first, parts[0].second / divisor, parts[1].first,
                        parts[1].second / divisor, parts[2].first, parts[2].second / divisor, 0};
                    weldRecords_[vertex * 3] =
                        points.emplace(key, static_cast<std::uint32_t>(points.size())).first->second;
                }
    }
    return weldRecords_;
}

bool PreTessellator::Run(rhi::Device& device, rhi::Context& context, const PreTessMesh& mesh,
                         rhi::Buffer* indices, rhi::Buffer* curved, const PreTessStream& stream,
                         rhi::Buffer* output) {
    if (!shader_) {
        if (failed_)
            return false;
        rhi::ShaderCompileRequest request;
        request.source = kShader;
        request.length = sizeof(kShader) - 1;
        request.sourceName = "d3d9rhi_pretessellation";
        request.entryPoint = "main";
        request.target = "cs_5_0";
        rhi::ShaderCompileResult result;
        if (rhi::CompileShaderEx(request, &result))
            shader_ = device.CreateShader(rhi::ShaderStage::Compute, result.bytecode.data(),
                                          result.bytecode.size());
        if (!shader_) {
            failed_ = true;
            rhi::DebugLog("d3d9rhi: pre-tessellation shader failed: " + result.messages);
            return false;
        }
    }
    for (const auto& batch : mesh.batches) {
        const std::uint32_t values[3][4] = {
            {batch.firstTriangle, batch.triangles, batch.factor, batch.firstVertex},
            {stream.stride, stream.positionOffset, stream.controlStride, stream.normalStride},
            {stream.normalOffset, stream.renormalizeOffset, stream.copyMask, 0}};
        rhi::Float4 constants[3];
        static_assert(sizeof(constants) == sizeof(values));
        std::memcpy(constants, values, sizeof(values));
        rhi::ComputeDispatch dispatch;
        dispatch.shader = shader_.get();
        dispatch.constants = constants;
        dispatch.constantCount = 3;
        dispatch.buffers[0] = stream.source;
        dispatch.buffers[1] = indices;
        dispatch.buffers[2] = curved;
        dispatch.buffers[3] = stream.control != nullptr ? stream.control : stream.source;
        dispatch.buffers[4] = stream.normals != nullptr ? stream.normals : stream.source;
        dispatch.uavBuffers[0] = output;
        dispatch.groups[0] = (batch.triangles + 63) / 64;
        // D3D limits one dimension to 65535 groups: 4.1 million triangles,
        // beyond kMaxPreTessellatedVertices.
        if (!context.Dispatch(dispatch))
            return false;
    }
    return true;
}

} // namespace mikudancestudio::d3d9rhi

// Compute-shader pre-tessellation: a model's triangles are subdivided once per
// change of its vertices, and every draw of the frame (model, edge, shadow and
// all MME passes) reads the result instead of the original buffers.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "mikudancestudio/rhi/rhi.hpp"

namespace mikudancestudio::d3d9rhi {

constexpr unsigned kMaxPreTessellationFactor = 8;
// Keeps every output buffer within the raw-view limits of D3D11 (96-byte
// vertices).
constexpr std::uint32_t kMaxPreTessellatedVertices = 5000000;

// The connectivity of one tessellated mesh.  Built on the CPU when the factors
// change; the vertices themselves are generated on the GPU.
struct PreTessMesh {
    struct Batch { // consecutive source triangles with one factor
        std::uint32_t firstTriangle = 0, triangles = 0, factor = 1, firstVertex = 0;
    };
    std::vector<Batch> batches;
    std::vector<std::uint32_t> firstTriangle; // source triangle -> output triangle (+ end)
    std::vector<std::uint32_t> indices;       // output triangle list
    std::vector<std::uint32_t> curved;        // per source triangle: bit e = edge e bends
    std::vector<std::uint32_t> corners;       // per source triangle: welded position ids x3
    std::uint32_t vertexCount = 0;

    // `positions` / `normals`: the model's vertex data at `stride` bytes.
    // `factors`: one per source triangle.  False when the result is too large.
    bool Build(const std::vector<std::uint32_t>& source, const std::vector<std::uint8_t>& factors,
               const std::uint8_t* vertices, std::uint32_t stride, std::uint32_t sourceVertices);
    // One 12-byte record per output vertex; equal records = the same point
    // (adjacency welding, where the GPU positions are unknown on the CPU).
    const std::vector<std::uint32_t>& WeldRecords();

private:
    std::vector<std::uint32_t> weldRecords_;
};

// One attribute stream to subdivide.  All strides and offsets in dwords.
struct PreTessStream {
    rhi::Buffer* source = nullptr;  // the attributes (raw view)
    std::uint32_t stride = 0;
    // PN triangles: surface from `control` positions and `normals`; the source's
    // own position moves by the same displacement as that surface.
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    std::uint32_t positionOffset = kNone; // kNone: plain interpolation
    rhi::Buffer* control = nullptr;
    std::uint32_t controlStride = 0;
    rhi::Buffer* normals = nullptr;
    std::uint32_t normalStride = 0, normalOffset = 0;
    std::uint32_t renormalizeOffset = kNone; // a unit vector among the attributes
    std::uint32_t copyMask = 0;              // dwords taken from the nearest corner
};

class PreTessellator {
public:
    // Fills `output` (stride * mesh.vertexCount dwords).  `indices` / `curved`
    // hold the source indices and PreTessMesh::curved.
    bool Run(rhi::Device& device, rhi::Context& context, const PreTessMesh& mesh,
             rhi::Buffer* indices, rhi::Buffer* curved, const PreTessStream& stream,
             rhi::Buffer* output);

private:
    std::unique_ptr<rhi::Shader> shader_;
    bool failed_ = false;
};

} // namespace mikudancestudio::d3d9rhi

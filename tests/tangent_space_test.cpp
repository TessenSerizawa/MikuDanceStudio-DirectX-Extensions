// Per-vertex tangents (src/d3d9rhi/tangent_space.hpp): direction, handedness,
// orthogonality, base vertex, degenerate UVs, out-of-range indices.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../src/d3d9rhi/tangent_space.hpp"

using namespace mikudancestudio::d3d9rhi;

namespace {

int g_failures = 0;

struct Vertex {
    float position[3], normal[3], uv[2];
};

std::vector<float> Run(const Vertex* v, std::size_t count, const std::uint16_t* indices,
                       std::size_t indexCount, std::int64_t baseVertex = 0) {
    TangentSource s;
    s.vertices = reinterpret_cast<const std::uint8_t*>(v);
    s.vertexCount = count;
    s.stride = sizeof(Vertex);
    s.normalOffset = 12;
    s.texcoordOffset = 24;
    s.indices = reinterpret_cast<const std::uint8_t*>(indices);
    s.indexCount = indexCount;
    s.baseVertex = baseVertex;
    TangentMesh mesh;
    mesh.Build(s);
    std::vector<float> out;
    mesh.Compute(s, &out);
    return out;
}

void Expect(const std::vector<float>& t, std::size_t vertex, float x, float y, float z, float w,
            const char* what) {
    const float* g = &t[vertex * 4];
    if (std::fabs(g[0] - x) > 1e-4f || std::fabs(g[1] - y) > 1e-4f || std::fabs(g[2] - z) > 1e-4f ||
        g[3] != w) {
        std::printf("FAIL %s vertex %zu: %g %g %g %g\n", what, vertex, g[0], g[1], g[2], g[3]);
        ++g_failures;
    }
}

} // namespace

int main() {
    // Quad facing -Z (MMD's front), u to the right, v downwards.
    Vertex quad[4] = {{{-1, 1, 0}, {0, 0, -1}, {0, 0}},
                      {{1, 1, 0}, {0, 0, -1}, {1, 0}},
                      {{-1, -1, 0}, {0, 0, -1}, {0, 1}},
                      {{1, -1, 0}, {0, 0, -1}, {1, 1}}};
    const std::uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    auto t = Run(quad, 4, indices, 6);
    for (std::size_t i = 0; i < 4; ++i)
        Expect(t, i, 1, 0, 0, 1, "plain");

    for (auto& v : quad)
        v.uv[0] = 1 - v.uv[0]; // mirrored UVs flip the tangent and the handedness
    t = Run(quad, 4, indices, 6);
    for (std::size_t i = 0; i < 4; ++i)
        Expect(t, i, -1, 0, 0, -1, "mirrored");

    // Tilted normal: the tangent stays orthogonal to it.
    for (auto& v : quad) {
        v.uv[0] = 1 - v.uv[0];
        v.normal[0] = 0.6f;
        v.normal[2] = -0.8f;
    }
    t = Run(quad, 4, indices, 6);
    Expect(t, 0, 0.8f, 0, 0.6f, 1, "orthogonalized");

    // Base vertex: the first vertex is not part of the mesh.
    Vertex shifted[5] = {{{0, 0, 0}, {0, 1, 0}, {0, 0}}};
    for (int i = 0; i < 4; ++i) {
        shifted[i + 1] = quad[i];
        shifted[i + 1].normal[0] = 0;
        shifted[i + 1].normal[2] = -1;
    }
    t = Run(shifted, 5, indices, 6, 1);
    Expect(t, 4, 1, 0, 0, 1, "base vertex");

    // Degenerate UVs and indices past the buffer: unit perpendicular, w = +1.
    for (auto& v : quad) {
        v.uv[0] = v.uv[1] = 0;
        v.normal[0] = 0;
        v.normal[2] = -1;
    }
    const std::uint16_t bad[6] = {0, 1, 2, 9, 1, 3};
    t = Run(quad, 4, bad, 6);
    for (std::size_t i = 0; i < 4; ++i) {
        const float* g = &t[i * 4];
        const float length = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (std::fabs(length - 1) > 1e-4f || std::fabs(g[2]) > 1e-4f || g[3] != 1) {
            std::printf("FAIL degenerate vertex %zu\n", i);
            ++g_failures;
        }
    }

    // A centre line shared by two quads whose UVs mirror each other: its two
    // vertices are copied, so each side keeps its own frame.
    const Vertex halves[6] = {{{-1, 1, 0}, {0, 0, -1}, {0, 0}},  {{0, 1, 0}, {0, 0, -1}, {1, 0}},
                              {{1, 1, 0}, {0, 0, -1}, {0, 0}},   {{-1, -1, 0}, {0, 0, -1}, {0, 1}},
                              {{0, -1, 0}, {0, 0, -1}, {1, 1}},  {{1, -1, 0}, {0, 0, -1}, {0, 1}}};
    const std::uint16_t both[12] = {0, 1, 3, 3, 1, 4, 1, 2, 4, 4, 2, 5};
    TangentSource m;
    m.vertices = reinterpret_cast<const std::uint8_t*>(halves);
    m.vertexCount = 6;
    m.stride = sizeof(Vertex);
    m.normalOffset = 12;
    m.texcoordOffset = 24;
    m.indices = reinterpret_cast<const std::uint8_t*>(both);
    m.indexCount = 12;
    TangentMesh mesh;
    mesh.Build(m);
    std::vector<float> split;
    mesh.Compute(m, &split);
    if (!mesh.Splits() || mesh.VertexCount() != 8 || mesh.indices.size() != 12) {
        std::printf("FAIL mirrored seam: %zu vertices\n", static_cast<std::size_t>(mesh.VertexCount()));
        ++g_failures;
    } else {
        for (std::size_t c = 0; c < 12; ++c) {
            const float side = c < 6 ? 1.0f : -1.0f;
            Expect(split, mesh.indices[c], side, 0, 0, side, "mirrored seam");
            if (mesh.origin[mesh.indices[c]] != both[c]) {
                std::printf("FAIL mirrored seam origin at corner %zu\n", c);
                ++g_failures;
            }
        }
    }

    // UV morphs: moved UVs keep the split, a half turned over does not.
    Vertex morphed[6];
    std::memcpy(morphed, halves, sizeof(morphed));
    m.vertices = reinterpret_cast<const std::uint8_t*>(morphed);
    bool fits = mesh.CompareUvs(m) == TangentMesh::Uvs::Same;
    for (auto& v : morphed)
        v.uv[0] += 0.37f;
    fits = fits && mesh.CompareUvs(m) == TangentMesh::Uvs::Moved;
    morphed[2].uv[0] = morphed[5].uv[0] = 2.37f;
    const bool turned = mesh.CompareUvs(m) == TangentMesh::Uvs::Turned;
    mesh.Build(m);
    if (!fits || !turned || mesh.Splits() || mesh.CompareUvs(m) != TangentMesh::Uvs::Same) {
        std::printf("FAIL morphed UVs: fits %d turned %d splits %d\n", fits, turned, mesh.Splits());
        ++g_failures;
    }

    // Smoothed normals: two faces of a hard edge with split vertices.
    const Vertex edge[6] = {{{0, 0, 0}, {0, 0, -1}, {0, 0}},  {{0, 1, 0}, {0, 0, -1}, {0, 0}},
                            {{-1, 0, 0}, {0, 0, -1}, {0, 0}}, {{0, 0, 0}, {1, 0, 0}, {0, 0}},
                            {{0, 1, 0}, {1, 0, 0}, {0, 0}},   {{0, 0, 1}, {1, 0, 0}, {0, 0}}};
    const std::uint16_t faces[6] = {0, 2, 1, 3, 4, 5};
    TangentSource s;
    s.vertices = reinterpret_cast<const std::uint8_t*>(edge);
    s.vertexCount = 6;
    s.stride = sizeof(Vertex);
    s.normalOffset = 12;
    s.indices = reinterpret_cast<const std::uint8_t*>(faces);
    s.indexCount = 6;
    std::vector<float> smooth;
    ComputeSmoothNormals(s, &smooth);
    const float half = std::sqrt(0.5f);
    for (std::size_t i : {0u, 1u, 3u, 4u}) {
        const float* g = &smooth[i * 3];
        if (std::fabs(g[0] - half) > 1e-4f || std::fabs(g[1]) > 1e-4f || std::fabs(g[2] + half) > 1e-4f) {
            std::printf("FAIL smooth vertex %zu: %g %g %g\n", i, g[0], g[1], g[2]);
            ++g_failures;
        }
    }
    if (std::fabs(smooth[2 * 3 + 2] + 1) > 1e-4f || std::fabs(smooth[5 * 3] - 1) > 1e-4f) {
        std::printf("FAIL smooth unshared vertex\n");
        ++g_failures;
    }

    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}

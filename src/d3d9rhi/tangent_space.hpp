#pragma once
// Per-vertex data derived for effect vertex shaders.  MMD's vertex buffers
// carry no tangents or smoothed normals, so the D3D9 emulation computes them
// from the bound triangle list (positions and normals after skinning / morphs,
// TEXCOORD0).  Tangents (TANGENT0, see TangentMesh):
//
//   xyz : unit tangent along +U, orthogonal to the normal
//   w   : +1 / -1, so that cross(normal, tangent) * w points along +V
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "../model/parallel_for.hpp"

namespace mikudancestudio::d3d9rhi {

struct TangentSource {
    const std::uint8_t* vertices = nullptr; // start of the vertex stream
    std::size_t vertexCount = 0;
    std::size_t stride = 0;
    std::size_t positionOffset = 0; // float3
    std::size_t normalOffset = 0;   // float3
    std::size_t texcoordOffset = 0; // float2
    const std::uint8_t* indices = nullptr;
    std::size_t indexCount = 0;
    bool index32 = false;
    std::int64_t baseVertex = 0;
};

// Tangent frames the way MikkTSpace (mikktspace.c) builds them:
//
//  * vertices with the same position, normal and UV are one point, however the
//    model splits them;
//  * the triangles around a point share a frame when they are connected by
//    edges and their UVs are not mirrored against each other;
//  * each triangle's direction is weighted by its angle at the vertex.
//
// A vertex used by triangles of different frames (the centre line of a model
// with mirrored UVs) has to become several vertices, so Build() returns a new
// index list: the original vertices keep their numbers and the copies follow.
// Which vertices split depends only on the connectivity and UVs, so it is done
// once; Compute() then gives the tangents of a pose.  UV morphs can turn
// triangles over, which CompareUvs() reports: the mesh is then rebuilt.
struct TangentMesh {
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    std::uint32_t sourceVertices = 0;
    std::vector<std::uint32_t> indices;     // corner -> vertex, copies included
    std::vector<std::uint32_t> origin;      // vertex -> the source vertex it copies
    std::vector<std::uint32_t> vertexGroup; // vertex -> frame (kNone: unused)
    std::vector<std::uint32_t> cornerGroup; // corner -> frame (kNone: outside the buffer)
    std::uint32_t groups = 0;
    std::vector<std::uint32_t> groupFirst;   // frame -> its part of groupCorners
    std::vector<std::uint32_t> groupCorners; // corners by frame, ascending
    std::vector<std::int8_t> orientation;    // triangle -> +1 / -1, 0: no UV area
    std::vector<std::uint64_t> uvs;          // the UVs last seen (bits)

    std::size_t VertexCount() const { return origin.size(); }
    bool Splits() const { return origin.size() > sourceVertices; }

    // `s.indices` / `s.baseVertex` give the triangle list; the result counts
    // vertices from the start of the stream (baseVertex applied).
    void Build(const TangentSource& s) {
        sourceVertices = static_cast<std::uint32_t>(s.vertexCount);
        const std::size_t corners = s.indexCount / 3 * 3;
        indices.assign(corners, 0);
        cornerGroup.assign(corners, kNone);
        origin.resize(s.vertexCount);
        for (std::size_t i = 0; i < s.vertexCount; ++i)
            origin[i] = static_cast<std::uint32_t>(i);
        vertexGroup.assign(s.vertexCount, kNone);

        struct Key {
            std::uint32_t bits[8];
            bool operator==(const Key& o) const { return std::memcmp(bits, o.bits, sizeof(bits)) == 0; }
        };
        struct Hash {
            std::size_t operator()(const Key& k) const {
                std::uint64_t h = 1469598103934665603ull;
                for (std::uint32_t v : k.bits)
                    h = (h ^ v) * 1099511628211ull;
                return static_cast<std::size_t>(h);
            }
        };
        std::vector<std::uint32_t> point(s.vertexCount);
        std::unordered_map<Key, std::uint32_t, Hash> points;
        points.reserve(s.vertexCount);
        for (std::size_t i = 0; i < s.vertexCount; ++i) {
            const std::uint8_t* v = s.vertices + i * s.stride;
            Key key;
            std::memcpy(key.bits, v + s.positionOffset, 12);
            std::memcpy(key.bits + 3, v + s.normalOffset, 12);
            std::memcpy(key.bits + 6, v + s.texcoordOffset, 8);
            point[i] = points.emplace(key, static_cast<std::uint32_t>(points.size())).first->second;
        }

        orientation.assign(corners / 3, 0);
        std::vector<bool> inside(corners / 3, true);
        for (std::size_t t = 0; t < corners / 3; ++t) {
            float uv[3][2];
            for (int c = 0; c < 3; ++c) {
                std::uint32_t value = 0;
                if (s.index32) {
                    std::memcpy(&value, s.indices + (t * 3 + c) * 4, 4);
                } else {
                    std::uint16_t narrow = 0;
                    std::memcpy(&narrow, s.indices + (t * 3 + c) * 2, 2);
                    value = narrow;
                }
                const std::int64_t vertex = static_cast<std::int64_t>(value) + s.baseVertex;
                const bool ok = vertex >= 0 && vertex < static_cast<std::int64_t>(s.vertexCount);
                inside[t] = inside[t] && ok;
                indices[t * 3 + c] = static_cast<std::uint32_t>(ok ? vertex : 0);
                if (ok)
                    std::memcpy(uv[c], s.vertices + vertex * s.stride + s.texcoordOffset, 8);
            }
            if (!inside[t])
                continue;
            const float det = (uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) -
                              (uv[2][0] - uv[0][0]) * (uv[1][1] - uv[0][1]);
            orientation[t] = det > 1e-12f ? 1 : det < -1e-12f ? -1 : 0;
        }

        // Union-find over corners.
        std::vector<std::uint32_t> parent(corners);
        for (std::size_t c = 0; c < corners; ++c)
            parent[c] = static_cast<std::uint32_t>(c);
        const auto root = [&parent](std::uint32_t c) {
            while (parent[c] != c)
                c = parent[c] = parent[parent[c]];
            return c;
        };
        const auto join = [&](std::uint32_t a, std::uint32_t b) { parent[root(a)] = root(b); };
        // Directed edge between points -> its first corner, per orientation.
        std::unordered_map<std::uint64_t, std::uint32_t> edges[2];
        const auto edge = [](std::uint32_t a, std::uint32_t b) {
            return (static_cast<std::uint64_t>(a) << 32) | b;
        };
        const auto next = [](std::uint32_t corner) { return corner / 3 * 3 + (corner + 1) % 3; };
        for (std::uint32_t c = 0; c < corners; ++c) {
            const int o = orientation[c / 3];
            if (o == 0)
                continue;
            auto& map = edges[o > 0];
            const std::uint32_t a = point[indices[c]], b = point[indices[next(c)]];
            const auto other = map.find(edge(b, a));
            if (other != map.end()) {
                join(c, next(other->second));
                join(next(c), other->second);
            }
            map.emplace(edge(a, b), c);
        }

        // Triangles without UV area take a frame their vertex (or point) has.
        std::vector<std::uint32_t> ofVertex(s.vertexCount, kNone), ofPoint(points.size(), kNone);
        for (std::uint32_t c = 0; c < corners; ++c) {
            if (orientation[c / 3] == 0)
                continue;
            ofVertex[indices[c]] = root(c);
            ofPoint[point[indices[c]]] = root(c);
        }
        for (std::uint32_t c = 0; c < corners; ++c) {
            if (orientation[c / 3] != 0 || !inside[c / 3])
                continue;
            const std::uint32_t v = indices[c];
            std::uint32_t& shared = ofPoint[point[v]];
            if (shared == kNone)
                shared = c;
            parent[c] = ofVertex[v] != kNone ? ofVertex[v] : shared;
        }

        // Number the frames and give every further frame of a vertex a copy.
        std::vector<std::uint32_t> number(corners, kNone);
        std::unordered_map<std::uint64_t, std::uint32_t> copies; // (vertex, frame)
        groups = 0;
        for (std::uint32_t c = 0; c < corners; ++c) {
            if (!inside[c / 3])
                continue;
            std::uint32_t& id = number[root(c)];
            if (id == kNone)
                id = groups++;
            cornerGroup[c] = id;
            const std::uint32_t v = indices[c];
            if (vertexGroup[v] == kNone)
                vertexGroup[v] = id;
            if (vertexGroup[v] == id)
                continue;
            const auto added = copies.emplace(edge(v, id), static_cast<std::uint32_t>(origin.size()));
            if (added.second) {
                origin.push_back(v);
                vertexGroup.push_back(id);
            }
            indices[c] = added.first->second;
        }

        groupFirst.assign(groups + 1, 0);
        for (std::uint32_t id : cornerGroup)
            if (id != kNone)
                ++groupFirst[id + 1];
        for (std::uint32_t g = 0; g < groups; ++g)
            groupFirst[g + 1] += groupFirst[g];
        groupCorners.resize(groupFirst[groups]);
        std::vector<std::uint32_t> at(groupFirst.begin(), groupFirst.end() - 1);
        for (std::uint32_t c = 0; c < corners; ++c)
            if (cornerGroup[c] != kNone)
                groupCorners[at[cornerGroup[c]]++] = c;

        uvs.resize(s.vertexCount);
        for (std::size_t i = 0; i < s.vertexCount; ++i)
            std::memcpy(&uvs[i], s.vertices + i * s.stride + s.texcoordOffset, 8);
    }

    // Compares the UVs of `s` (same mesh, new vertices) with the last ones seen.
    // Turned: a triangle was turned over since Build(), the split no longer fits.
    enum class Uvs { Same, Moved, Turned };
    Uvs CompareUvs(const TangentSource& s) {
        if (s.vertexCount != uvs.size())
            return Uvs::Turned;
        std::atomic<bool> moved{false}, turned{false};
        ParallelFor(static_cast<int>(uvs.size()), [&](int i) {
            std::uint64_t now;
            std::memcpy(&now, s.vertices + i * s.stride + s.texcoordOffset, 8);
            if (now != uvs[i]) {
                uvs[i] = now;
                moved.store(true, std::memory_order_relaxed);
            }
        });
        if (!moved)
            return Uvs::Same;
        ParallelFor(static_cast<int>(orientation.size()), [&](int t) {
            if (cornerGroup[std::size_t(t) * 3] == kNone)
                return;
            float uv[3][2];
            for (int c = 0; c < 3; ++c)
                std::memcpy(uv[c], &uvs[origin[indices[std::size_t(t) * 3 + c]]], 8);
            const float du1 = uv[1][0] - uv[0][0], dv1 = uv[1][1] - uv[0][1];
            const float du2 = uv[2][0] - uv[0][0], dv2 = uv[2][1] - uv[0][1];
            const float det = du1 * dv2 - du2 * dv1;
            // A sliver's sign is rounding noise while its UVs slide: ignore it,
            // or a scrolling texture would rebuild the mesh every frame.
            float size = 0;
            for (const auto& corner : uv)
                size = (std::max)(size, (std::max)(std::fabs(corner[0]), std::fabs(corner[1])));
            const float noise =
                1e-12f + 1e-6f * size * (std::fabs(du1) + std::fabs(dv1) + std::fabs(du2) + std::fabs(dv2));
            if (std::fabs(det) > noise && orientation[t] != (det > 0 ? 1 : -1))
                turned.store(true, std::memory_order_relaxed);
        });
        return turned ? Uvs::Turned : Uvs::Moved;
    }

    // `out` receives 4 floats per vertex, copies included.
    void Compute(const TangentSource& s, std::vector<float>* out) const {
        struct V3 {
            float x = 0, y = 0, z = 0;
        };
        const auto sub = [](V3 a, V3 b) { return V3{a.x - b.x, a.y - b.y, a.z - b.z}; };
        const auto mul = [](V3 a, float k) { return V3{a.x * k, a.y * k, a.z * k}; };
        const auto dot = [](V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
        const auto cross = [](V3 a, V3 b) {
            return V3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
        };
        const auto add = [](V3& a, V3 b) {
            a.x += b.x;
            a.y += b.y;
            a.z += b.z;
        };
        const auto unit = [&](V3 a) {
            const float length = std::sqrt(dot(a, a));
            return length > 0 ? mul(a, 1.0f / length) : V3{};
        };
        const auto load = [&s](std::size_t vertex, std::size_t offset, void* into, std::size_t bytes) {
            std::memcpy(into, s.vertices + vertex * s.stride + offset, bytes);
        };

        std::vector<V3> normals(s.vertexCount);
        ParallelFor(static_cast<int>(s.vertexCount), [&](int i) {
            load(i, s.normalOffset, &normals[i], 12);
            normals[i] = unit(normals[i]);
            if (dot(normals[i], normals[i]) == 0)
                normals[i] = V3{0, 0, -1};
        });
        // Every triangle's directions of U and V; `used` is 0 without UV area.
        struct Face {
            V3 t, b;
            bool used = false;
        };
        std::vector<Face> faces(indices.size() / 3);
        ParallelFor(static_cast<int>(faces.size()), [&](int f) {
            const std::size_t first = std::size_t(f) * 3;
            if (cornerGroup[first] == kNone)
                return;
            V3 p[3];
            float uv[3][2];
            for (int c = 0; c < 3; ++c) {
                const std::uint32_t v = origin[indices[first + c]];
                load(v, s.positionOffset, &p[c], 12);
                load(v, s.texcoordOffset, uv[c], 8);
            }
            const V3 e1 = sub(p[1], p[0]), e2 = sub(p[2], p[0]);
            const float du1 = uv[1][0] - uv[0][0], dv1 = uv[1][1] - uv[0][1];
            const float du2 = uv[2][0] - uv[0][0], dv2 = uv[2][1] - uv[0][1];
            const float det = du1 * dv2 - du2 * dv1;
            if (!(std::fabs(det) > 1e-12f))
                return; // no UV area: the triangle says nothing about U
            const float sign = det < 0 ? -1.0f : 1.0f;
            faces[f].t = unit(mul(sub(mul(e1, dv2), mul(e2, dv1)), sign));
            faces[f].b = unit(mul(sub(mul(e2, du1), mul(e1, du2)), sign));
            faces[f].used = true;
        });
        // Summed per frame over its corners in index order, so the result does
        // not depend on the number of threads.
        std::vector<V3> tangents(groups), bitangents(groups);
        ParallelFor(static_cast<int>(groups), [&](int g) {
            for (std::uint32_t k = groupFirst[g]; k < groupFirst[g + 1]; ++k) {
                const std::uint32_t corner = groupCorners[k];
                const Face& face = faces[corner / 3];
                if (!face.used)
                    continue;
                const std::uint32_t first = corner / 3 * 3, c = corner % 3;
                const std::uint32_t v = origin[indices[corner]];
                V3 p, q, r;
                load(v, s.positionOffset, &p, 12);
                load(origin[indices[first + (c + 1) % 3]], s.positionOffset, &q, 12);
                load(origin[indices[first + (c + 2) % 3]], s.positionOffset, &r, 12);
                const V3 n = normals[v];
                const auto flat = [&](V3 a) { return unit(sub(a, mul(n, dot(n, a)))); };
                float cosine = dot(flat(sub(q, p)), flat(sub(r, p)));
                cosine = cosine > 1 ? 1.0f : cosine < -1 ? -1.0f : cosine;
                const float angle = std::acos(cosine);
                add(tangents[g], mul(flat(face.t), angle));
                add(bitangents[g], mul(flat(face.b), angle));
            }
        });
        out->resize(origin.size() * 4);
        ParallelFor(static_cast<int>(origin.size()), [&](int i) {
            const V3 n = normals[origin[i]];
            const std::uint32_t group = vertexGroup[i];
            const V3 sum = group == kNone ? V3{} : tangents[group];
            V3 t = sub(sum, mul(n, dot(n, sum)));
            if (!(dot(t, t) > 1e-12f)) // unused vertex or cancelled directions
                t = cross(std::fabs(n.y) < 0.9f ? V3{0, 1, 0} : V3{1, 0, 0}, n);
            t = unit(t);
            float* result = out->data() + std::size_t(i) * 4;
            result[0] = t.x;
            result[1] = t.y;
            result[2] = t.z;
            result[3] = group != kNone && dot(cross(n, t), bitangents[group]) < 0 ? -1.0f : 1.0f;
        });
    }
};

// Makes tangents (4 floats, w is kept) unit vectors orthogonal to the normals of
// `s`; tangent i belongs to vertex origin[i], or i when `origin` is null.
inline void AlignToNormals(const TangentSource& s, const std::uint32_t* origin, std::vector<float>* tangents) {
    ParallelFor(static_cast<int>(tangents->size() / 4), [&](int i) {
        float n[3], *t = tangents->data() + std::size_t(i) * 4;
        const std::size_t vertex = origin != nullptr ? origin[i] : static_cast<std::size_t>(i);
        std::memcpy(n, s.vertices + vertex * s.stride + s.normalOffset, 12);
        float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!(length > 0)) {
            n[0] = n[1] = 0;
            n[2] = -1;
        } else {
            for (float& v : n)
                v /= length;
        }
        const float along = n[0] * t[0] + n[1] * t[1] + n[2] * t[2];
        for (int k = 0; k < 3; ++k)
            t[k] -= n[k] * along;
        length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        if (!(length > 1e-6f)) { // parallel to the normal: any direction will do
            if (std::fabs(n[1]) < 0.9f) {
                t[0] = n[2];
                t[1] = 0;
                t[2] = -n[0];
            } else {
                t[0] = 0;
                t[1] = -n[2];
                t[2] = n[1];
            }
            length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        }
        for (int k = 0; k < 3; ++k)
            t[k] /= length;
    });
}

// Normals smoothed over every vertex sharing a position (split UV / hard-edge
// vertices included), weighted by the corner angle of each triangle.  `out`
// receives 3 floats per vertex; texcoordOffset is not read.
inline void ComputeSmoothNormals(const TangentSource& s, std::vector<float>* out) {
    const auto load = [&s](std::size_t vertex, std::size_t offset, void* into) {
        std::memcpy(into, s.vertices + vertex * s.stride + offset, 12);
    };
    // Vertices by position: an open-addressing table (rebuilt every time, as
    // skinning can part or join vertices), at most half full.
    constexpr std::uint32_t kEmpty = 0xFFFFFFFFu;
    std::vector<std::uint32_t> hashes(s.vertexCount), group(s.vertexCount);
    ParallelFor(static_cast<int>(s.vertexCount), [&](int i) {
        std::uint32_t bits[3];
        load(i, s.positionOffset, bits);
        std::uint64_t h = 1469598103934665603ull;
        for (std::uint32_t v : bits)
            h = (h ^ v) * 1099511628211ull;
        hashes[i] = static_cast<std::uint32_t>(h ^ (h >> 32));
    });
    std::size_t size = 16;
    while (size < s.vertexCount * 2)
        size *= 2;
    std::vector<std::uint32_t> table(size, kEmpty); // -> first vertex of the group
    for (std::size_t i = 0; i < s.vertexCount; ++i) {
        std::size_t slot = hashes[i] & (size - 1);
        const std::uint8_t* own = s.vertices + i * s.stride + s.positionOffset;
        while (table[slot] != kEmpty &&
               (hashes[table[slot]] != hashes[i] ||
                std::memcmp(own, s.vertices + table[slot] * s.stride + s.positionOffset, 12) != 0))
            slot = (slot + 1) & (size - 1);
        if (table[slot] == kEmpty)
            table[slot] = static_cast<std::uint32_t>(i);
        group[i] = table[slot];
    }
    struct Corner {
        std::uint32_t group = 0xFFFFFFFFu; // kEmpty: adds nothing
        float add[3];
    };
    std::vector<Corner> parts(s.indexCount / 3 * 3);
    ParallelFor(static_cast<int>(parts.size() / 3), [&](int t) {
        const std::size_t first = std::size_t(t) * 3;
        std::size_t index[3];
        bool inside = true;
        for (int c = 0; c < 3; ++c) {
            std::uint32_t value = 0;
            if (s.index32) {
                std::memcpy(&value, s.indices + (first + c) * 4, 4);
            } else {
                std::uint16_t narrow = 0;
                std::memcpy(&narrow, s.indices + (first + c) * 2, 2);
                value = narrow;
            }
            const std::int64_t vertex = static_cast<std::int64_t>(value) + s.baseVertex;
            inside = inside && vertex >= 0 && vertex < static_cast<std::int64_t>(s.vertexCount);
            index[c] = static_cast<std::size_t>(vertex);
        }
        if (!inside)
            return;
        float p[3][3];
        for (int c = 0; c < 3; ++c)
            load(index[c], s.positionOffset, p[c]);
        float a[3], b[3];
        for (int k = 0; k < 3; ++k) {
            a[k] = p[1][k] - p[0][k];
            b[k] = p[2][k] - p[0][k];
        }
        float face[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                         a[0] * b[1] - a[1] * b[0]};
        const float length = std::sqrt(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]);
        if (!(length > 0))
            return;
        for (int c = 0; c < 3; ++c) {
            float u[3], v[3];
            float uu = 0, vv = 0, uv = 0;
            for (int k = 0; k < 3; ++k) {
                u[k] = p[(c + 1) % 3][k] - p[c][k];
                v[k] = p[(c + 2) % 3][k] - p[c][k];
                uu += u[k] * u[k];
                vv += v[k] * v[k];
                uv += u[k] * v[k];
            }
            if (!(uu > 0) || !(vv > 0))
                continue;
            float cosine = uv / std::sqrt(uu * vv);
            cosine = cosine > 1 ? 1.0f : cosine < -1 ? -1.0f : cosine;
            float n[3];
            load(index[c], s.normalOffset, n);
            // Winding does not say which side is out; the vertex normal does.
            const float side = face[0] * n[0] + face[1] * n[1] + face[2] * n[2] < 0 ? -1.0f : 1.0f;
            const float weight = std::acos(cosine) * side / length;
            Corner& part = parts[first + c];
            part.group = group[index[c]];
            for (int k = 0; k < 3; ++k)
                part.add[k] = face[k] * weight;
        }
    });
    // Added up in index order: the same result for any number of threads.
    std::vector<float> sum(s.vertexCount * 3, 0.0f);
    for (const Corner& part : parts)
        if (part.group != kEmpty)
            for (int k = 0; k < 3; ++k)
                sum[std::size_t(part.group) * 3 + k] += part.add[k];
    out->resize(s.vertexCount * 3);
    ParallelFor(static_cast<int>(s.vertexCount), [&](int i) {
        float n[3];
        load(i, s.normalOffset, n);
        const float* g = &sum[std::size_t(group[i]) * 3];
        const float length = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        // Nothing to average, or two opposite sheets on one spot: keep the own normal.
        const bool own = !(length > 1e-6f) || g[0] * n[0] + g[1] * n[1] + g[2] * n[2] <= 0;
        for (int k = 0; k < 3; ++k)
            (*out)[std::size_t(i) * 3 + k] = own ? n[k] : g[k] / length;
    });
}

} // namespace mikudancestudio::d3d9rhi

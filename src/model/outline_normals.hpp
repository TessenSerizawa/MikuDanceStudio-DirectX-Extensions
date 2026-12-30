// Smoothed normals for outlines, computed once from the rest pose.  Models split
// their vertices at hard edges and UV seams; pushed along their own normals the
// copies part and the outline breaks there.  Here every copy gets the same
// direction.  The skinning workers (CPU and compute shader) then turn it with the
// bones like any normal.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mikudancestudio {

// `pose`: position and normal, 6 floats per vertex.  Returns 3 floats per vertex,
// unit length (0 where the vertex has no normal).
inline std::vector<float> SmoothOutlineNormals(const float* pose, std::size_t vertexCount,
                                               const std::int32_t* indices, std::size_t indexCount) {
    // Copies whose normals are further apart than about 154 degrees are the two
    // sides of a sheet: they stay apart unless other copies (its rim) link them.
    constexpr float kOpposite = -0.9f;
    constexpr std::size_t kMostCopies = 64; // more is no surface (hidden parts collapsed into a point)

    const auto position = [pose](std::uint32_t v) { return pose + std::size_t(v) * 6; };
    std::vector<float> normals(vertexCount * 3, 0.0f);
    for (std::size_t v = 0; v < vertexCount; ++v) {
        const float* n = pose + v * 6 + 3;
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (length > 1e-12f && std::isfinite(length))
            for (int c = 0; c < 3; ++c)
                normals[v * 3 + c] = n[c] / length;
    }

    // How much of the surface around the point each copy stands for.
    std::vector<float> angles(vertexCount, 0.0f);
    for (std::size_t t = 0; t + 2 < indexCount; t += 3) {
        bool good = true;
        for (int k = 0; k < 3; ++k)
            good = good && indices[t + k] >= 0 && static_cast<std::size_t>(indices[t + k]) < vertexCount;
        for (int k = 0; good && k < 3; ++k) {
            const std::uint32_t v = static_cast<std::uint32_t>(indices[t + k]);
            const float *p = position(v), *q = position(static_cast<std::uint32_t>(indices[t + (k + 1) % 3])),
                        *r = position(static_cast<std::uint32_t>(indices[t + (k + 2) % 3]));
            float aa = 0, bb = 0, ab = 0;
            for (int c = 0; c < 3; ++c) {
                const float a = q[c] - p[c], b = r[c] - p[c];
                aa += a * a;
                bb += b * b;
                ab += a * b;
            }
            if (!(aa > 0) || !(bb > 0))
                continue;
            const float cosine = ab / std::sqrt(aa * bb);
            angles[v] += std::acos((std::max)(-1.0f, (std::min)(1.0f, cosine)));
        }
    }

    std::vector<std::uint32_t> order(vertexCount);
    for (std::size_t v = 0; v < vertexCount; ++v)
        order[v] = static_cast<std::uint32_t>(v);
    const auto compare = [&](std::uint32_t a, std::uint32_t b) {
        const float *p = position(a), *q = position(b);
        for (int c = 0; c < 3; ++c)
            if (p[c] != q[c])
                return p[c] < q[c] ? -1 : 1;
        return 0;
    };
    // Broken files can hold NaN, which has no place in an order.
    order.erase(std::remove_if(order.begin(), order.end(),
                               [&](std::uint32_t v) {
                                   const float* p = position(v);
                                   return !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]);
                               }),
                order.end());
    std::sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        const int c = compare(a, b);
        return c != 0 ? c < 0 : a < b;
    });

    std::vector<float> result = normals;
    std::vector<int> cluster;
    std::vector<std::size_t> open;
    for (std::size_t begin = 0, end; begin < order.size(); begin = end) {
        end = begin + 1;
        while (end < order.size() && compare(order[begin], order[end]) == 0)
            ++end;
        const std::size_t count = end - begin;
        if (count < 2 || count > kMostCopies)
            continue;
        const auto normal = [&](std::size_t i) { return &normals[std::size_t(order[begin + i]) * 3]; };
        const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
        cluster.assign(count, -1);
        for (std::size_t seed = 0; seed < count; ++seed) {
            if (cluster[seed] >= 0)
                continue;
            open.assign(1, seed);
            cluster[seed] = static_cast<int>(seed);
            double sum[3] = {}, plain[3] = {};
            for (std::size_t at = 0; at < open.size(); ++at) {
                const std::size_t i = open[at];
                for (int c = 0; c < 3; ++c) {
                    sum[c] += double(normal(i)[c]) * angles[order[begin + i]];
                    plain[c] += normal(i)[c];
                }
                for (std::size_t j = 0; j < count; ++j)
                    if (cluster[j] < 0 && dot(normal(i), normal(j)) > kOpposite) {
                        cluster[j] = static_cast<int>(seed);
                        open.push_back(j);
                    }
            }
            const double* total = sum;
            double length = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
            if (!(length > 1e-4)) { // no triangle uses them, or they cancel out
                total = plain;
                length = std::sqrt(plain[0] * plain[0] + plain[1] * plain[1] + plain[2] * plain[2]);
            }
            if (!(length > 1e-4))
                continue; // keep their own
            for (const std::size_t i : open)
                for (int c = 0; c < 3; ++c)
                    result[std::size_t(order[begin + i]) * 3 + c] = static_cast<float>(total[c] / length);
        }
    }
    return result;
}

} // namespace mikudancestudio

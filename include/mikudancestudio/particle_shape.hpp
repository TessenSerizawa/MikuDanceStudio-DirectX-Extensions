// Recognises the .x / .pmx body of a particle effect: many equal pieces (mostly
// squares) that the effect's own vertex shader places.  Drawn by any other
// effect the pieces show where the file has them, as a chain of squares
// ("renkite").
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mikudancestudio {

enum class ParticleShape {
    None,
    EqualPieces, // needs another sign: a fence has equal pieces too
    Chain,       // equal flat pieces on one line, or all in one place
};

struct ParticlePoint {
    float x, y, z;
};

inline ParticleShape FindParticleShape(const std::vector<ParticlePoint>& points,
                                       const std::vector<std::uint32_t>& indices) {
    constexpr std::size_t kMostVertices = 2000000, kFewestPieces = 8, kFewestInChain = 16, kMostPerPiece = 64;
    if (points.empty() || points.size() > kMostVertices || indices.size() < kFewestPieces * 3)
        return ParticleShape::None;

    // Pieces: the triangles that share vertices.
    std::vector<std::uint32_t> parent(points.size());
    for (std::uint32_t i = 0; i < parent.size(); ++i)
        parent[i] = i;
    const auto root = [&parent](std::uint32_t i) {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    std::vector<bool> used(points.size(), false);
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        for (int k = 0; k < 3; ++k) {
            if (indices[i + k] >= points.size())
                return ParticleShape::None;
            used[indices[i + k]] = true;
        }
        parent[root(indices[i + 1])] = root(indices[i]);
        parent[root(indices[i + 2])] = root(indices[i]);
    }

    struct Piece {
        float low[3], high[3];
        std::size_t vertices;
    };
    std::vector<Piece> pieces;
    std::unordered_map<std::uint32_t, std::size_t> pieceOf;
    for (std::uint32_t i = 0; i < points.size(); ++i) {
        if (!used[i])
            continue;
        const float p[3] = {points[i].x, points[i].y, points[i].z};
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            return ParticleShape::None;
        const auto found = pieceOf.emplace(root(i), pieces.size());
        if (found.second)
            pieces.push_back({{p[0], p[1], p[2]}, {p[0], p[1], p[2]}, 0});
        Piece& piece = pieces[found.first->second];
        for (int c = 0; c < 3; ++c) {
            piece.low[c] = (std::min)(piece.low[c], p[c]);
            piece.high[c] = (std::max)(piece.high[c], p[c]);
        }
        ++piece.vertices;
    }
    if (pieces.size() < kFewestPieces || pieces[0].vertices > kMostPerPiece)
        return ParticleShape::None;

    const Piece& first = pieces[0];
    float size = 0, thin = INFINITY;
    for (int c = 0; c < 3; ++c) {
        size = (std::max)(size, first.high[c] - first.low[c]);
        thin = (std::min)(thin, first.high[c] - first.low[c]);
    }
    // Far along the chain a float holds fewer digits.
    float reach = 0;
    for (const Piece& piece : pieces)
        for (int c = 0; c < 3; ++c)
            reach = (std::max)(reach, (std::max)(std::fabs(piece.low[c]), std::fabs(piece.high[c])));
    const float same = size * 0.02f + reach * 1e-6f;
    if (!(size > 0))
        return ParticleShape::None;
    for (const Piece& piece : pieces) {
        if (piece.vertices != first.vertices)
            return ParticleShape::None;
        for (int c = 0; c < 3; ++c)
            if (std::fabs((piece.high[c] - piece.low[c]) - (first.high[c] - first.low[c])) > same)
                return ParticleShape::None;
    }
    if (pieces.size() < kFewestInChain || thin > same)
        return ParticleShape::EqualPieces;

    const auto offset = [&first](const Piece& piece, double out[3]) {
        for (int c = 0; c < 3; ++c)
            out[c] = (double(piece.low[c]) + piece.high[c] - first.low[c] - first.high[c]) / 2;
        return std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    };
    double line[3] = {}, length = 0;
    for (const Piece& piece : pieces) {
        double d[3];
        const double away = offset(piece, d);
        if (away > length) {
            length = away;
            std::copy(d, d + 3, line);
        }
    }
    if (length > same) {
        for (const Piece& piece : pieces) {
            double d[3];
            offset(piece, d);
            const double x = d[1] * line[2] - d[2] * line[1], y = d[2] * line[0] - d[0] * line[2],
                         z = d[0] * line[1] - d[1] * line[0];
            if (std::sqrt(x * x + y * y + z * z) / length > same)
                return ParticleShape::EqualPieces;
        }
    }
    return ParticleShape::Chain;
}

} // namespace mikudancestudio

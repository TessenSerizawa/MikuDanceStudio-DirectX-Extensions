// Compute-shader skinning (d3d9rhi::SkinVertices): writes a model's vertex buffer,
// its outline and its smoothed normals.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"

namespace mikudancestudio::d3d9rhi {

// What the compute shader keeps for one model, shared by its two vertex buffers.
struct SkinState {
    struct Source {
        std::unique_ptr<rhi::Buffer> buffer;
        std::size_t bytes = 0;
        std::uint64_t revision = 0;
    };
    Source vertices, moving, bones, materials;
    struct Output {
        std::unique_ptr<rhi::Buffer> buffer;
        std::size_t bytes = 0;
    };
    Output main, edge, smooth; // smooth: float3 per vertex, unit length
    bool active = false;       // draws read the outputs instead of the buffers
    bool stale = false;        // the buffers' CPU copies are older than the outputs
    bool checked = false;      // the first result was compared with the CPU's
    int cpuTurns = 0;          // frames to leave to the CPU, as something reads its copies
    std::function<bool(void* main, void* edge)> cpu; // fills the CPU copies
    void* copies[2] = {};      // their memory, main and edge; null once released
    std::size_t copyBytes[2] = {};

    // When stale.  A reader is likely to come back every frame, and skinning twice
    // is slower than the CPU alone: the next frames are left to the CPU.
    void FillCopies(bool reader = true);
};

class Skinner {
public:
    bool Run(rhi::Device& device, rhi::Context& context, SkinState& state, const SkinningInput& input,
             std::uint32_t mainStride, std::uint32_t edgeColor, std::uint64_t* uploaded);

    // Whether the outputs agree with input.cpu.  Waits for the GPU.
    static bool Agrees(rhi::Device& device, const SkinState& state, const SkinningInput& input,
                       std::uint32_t mainStride);

private:
    std::unique_ptr<rhi::Shader> shader_;
    bool failed_ = false;
};

} // namespace mikudancestudio::d3d9rhi

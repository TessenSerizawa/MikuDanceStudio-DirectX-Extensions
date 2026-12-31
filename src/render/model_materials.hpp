#pragma once

#include <cstdint>
#include <vector>

namespace mikudancestudio {
class MMDApp;
namespace mdl {
struct ModelRecord;
}

// Per-model submissions. The enclosing frame pass owns model order, the active
// object/pass and shared render states; these walks publish the material cursor.
// `list` (extension): only these materials, in this order; each keeps its own
// index and range.
void DrawModelMaterials(MMDApp* app, mdl::ModelRecord* model,
                        const std::vector<std::uint32_t>* list = nullptr);
void DrawModelEffectMaterials(MMDApp* app, mdl::ModelRecord* model,
                              const std::vector<std::uint32_t>* list = nullptr);
void DrawModelShadowCasters(MMDApp* app, mdl::ModelRecord* model);
void DrawModelEdgeGeometry(MMDApp* app, mdl::ModelRecord* model, bool projectedShadow);
} // namespace mikudancestudio

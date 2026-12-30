// Settings of the transparent-material sort: "<model file>.draworder" next to the
// model.  Without the file the model is drawn in MMD's order.
//
//   sort=1                 # draw transparent materials last, far to near
//   material.5=fixed       # keep with the opaque materials, in file order
//   material.6=transparent # sort it even when it looks opaque
#pragma once

#include <map>
#include <vector>

namespace mikudancestudio {

class D3DRenderer;
namespace mdl {
struct ModelRecord;
}

enum class MaterialRule { Auto, Fixed, Transparent };

struct DrawOrderSettings {
    bool sort = false;
    std::map<int, MaterialRule> materials;

    MaterialRule Rule(int material) const {
        const auto found = materials.find(material);
        return found == materials.end() ? MaterialRule::Auto : found->second;
    }
    bool Default() const { return !sort && materials.empty(); }
};

const DrawOrderSettings& DrawOrderOf(const mdl::ModelRecord* model);
void SetDrawOrder(const mdl::ModelRecord* model, const DrawOrderSettings& settings);
bool SaveDrawOrder(const mdl::ModelRecord* model, const DrawOrderSettings& settings);

// Per material: whether it is sorted at the moment (rules applied).
std::vector<bool> TransparentMaterials(D3DRenderer* renderer, const mdl::ModelRecord* model);

} // namespace mikudancestudio

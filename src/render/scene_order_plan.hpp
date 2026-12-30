// Ordering rules of the scene draw order, without the application.
//
// MMD draws the first accessories (up to a set number), then every model, then
// the other accessories, so an accessory can never come between two models.
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace mikudancestudio::scene_order {

// In drawing order.
enum class Kind {
    Sky,         // surrounds everything
    Stage,       // large
    Solid,       // characters, props
    Translucent, // mostly see-through: glass, water
    Particle,    // particle effects and additive blending
    Effect,      // pre- / post-processing; their order among themselves matters
};

struct Object {
    int slot;
    Kind kind;
};

struct Order {
    std::vector<Object> models, accessories;
    int split = 0; // how many accessories come before the models

    std::vector<int> Slots(bool model) const {
        std::vector<int> slots;
        for (const Object& object : model ? models : accessories)
            slots.push_back(object.slot);
        return slots;
    }
};

inline bool BeforeModels(Kind kind) {
    return kind <= Kind::Solid;
}

// Everything sorted by kind.  Objects of one kind keep the order they have, which
// is how post effects depend on each other.
inline Order Sorted(Order order) {
    const auto byKind = [](const Object& a, const Object& b) { return a.kind < b.kind; };
    std::stable_sort(order.models.begin(), order.models.end(), byKind);
    std::stable_sort(order.accessories.begin(), order.accessories.end(), byKind);
    order.split = static_cast<int>(std::count_if(order.accessories.begin(), order.accessories.end(),
                                                 [](const Object& object) { return BeforeModels(object.kind); }));
    return order;
}

// Puts one new object in its place and leaves the others as they are.
inline void Insert(Order* order, bool model, Object object) {
    std::vector<Object>& list = model ? order->models : order->accessories;
    std::size_t begin = 0, end = list.size();
    if (!model) {
        const std::size_t split = (std::min)(static_cast<std::size_t>((std::max)(order->split, 0)), list.size());
        order->split = static_cast<int>(split);
        if (BeforeModels(object.kind)) {
            end = split;
            ++order->split;
        } else {
            begin = split;
        }
    }
    // After the last one that belongs before it.
    std::size_t at = end;
    while (at > begin && list[at - 1].kind > object.kind)
        --at;
    list.insert(list.begin() + static_cast<std::ptrdiff_t>(at), object);
}

struct Extent {
    float low[3], high[3];
    float Size(int axis) const { return high[axis] - low[axis]; }
};

struct Traits {
    bool sceneEffect = false;
    bool particle = false;    // particle effect or additive blending
    bool skyName = false;     // the file name says so
    bool stageName = false;
    float translucent = 0.0f; // share of the triangles
    Extent extent{};          // in MMD units; a character is about 20 high
};

inline Kind Classify(const Traits& traits) {
    if (traits.sceneEffect)
        return Kind::Effect;
    if (traits.particle)
        return Kind::Particle;
    const float height = traits.extent.Size(1);
    const float width = (std::max)(traits.extent.Size(0), traits.extent.Size(2));
    const float depth = (std::min)(traits.extent.Size(0), traits.extent.Size(2));
    if ((traits.skyName && width >= 200 && height >= width * 0.25f) || (std::min)(depth, height) >= 1500)
        return Kind::Sky;
    if (traits.translucent >= 0.8f)
        return Kind::Translucent;
    if (width >= 80 || (traits.stageName && width >= 30))
        return Kind::Stage;
    return Kind::Solid;
}

} // namespace mikudancestudio::scene_order

// See surface_paste.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "mikudancestudio/d3d_wrapper.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/skinning_options.hpp"
#include "mikudancestudio/surface_paste.hpp"

namespace mikudancestudio {
namespace surface_paste {
namespace {

struct Vec {
    float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec Unit(Vec a, Vec fallback) {
    const float length = std::sqrt(Dot(a, a));
    return length > 1e-8f ? a * (1.0f / length) : fallback;
}

// Row vectors as in MMD: point * matrix, translation in the last row.
struct Pose {
    Vec axis[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec origin;
};
Vec Turn(Vec v, const Pose& p) { return p.axis[0] * v.x + p.axis[1] * v.y + p.axis[2] * v.z; }
Vec Apply(Vec v, const Pose& p) { return Turn(v, p) + p.origin; }
Pose Multiply(const Pose& a, const Pose& b) {
    Pose r;
    for (int i = 0; i < 3; ++i)
        r.axis[i] = Turn(a.axis[i], b);
    r.origin = Apply(a.origin, b);
    return r;
}
Pose Inverse(const Pose& p) {
    // general 3x3: a parent may be scaled (camera as external parent)
    const Vec c0 = Cross(p.axis[1], p.axis[2]), c1 = Cross(p.axis[2], p.axis[0]),
              c2 = Cross(p.axis[0], p.axis[1]);
    const float determinant = Dot(p.axis[0], c0);
    const float s = std::fabs(determinant) > 1e-12f ? 1.0f / determinant : 0.0f;
    Pose r;
    r.axis[0] = Vec{c0.x, c1.x, c2.x} * s;
    r.axis[1] = Vec{c0.y, c1.y, c2.y} * s;
    r.axis[2] = Vec{c0.z, c1.z, c2.z} * s;
    r.origin = Turn(p.origin * -1.0f, r);
    return r;
}
Pose FromMatrix(const float m[16]) {
    Pose p;
    for (int i = 0; i < 3; ++i)
        p.axis[i] = {m[i * 4], m[i * 4 + 1], m[i * 4 + 2]};
    p.origin = {m[12], m[13], m[14]};
    return p;
}
void Orthonormalize(Pose* p) {
    p->axis[2] = Unit(p->axis[2], {0, 0, 1});
    p->axis[1] = Unit(p->axis[1] - p->axis[2] * Dot(p->axis[1], p->axis[2]), {0, 1, 0});
    p->axis[0] = Cross(p->axis[1], p->axis[2]);
}
void ToQuaternion(const Pose& p, float q[4]) {
    const float m00 = p.axis[0].x, m11 = p.axis[1].y, m22 = p.axis[2].z;
    float x, y, z, w;
    if (m00 + m11 + m22 > 0) {
        const float s = std::sqrt(m00 + m11 + m22 + 1.0f) * 2;
        w = s / 4;
        x = (p.axis[1].z - p.axis[2].y) / s;
        y = (p.axis[2].x - p.axis[0].z) / s;
        z = (p.axis[0].y - p.axis[1].x) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2;
        w = (p.axis[1].z - p.axis[2].y) / s;
        x = s / 4;
        y = (p.axis[1].x + p.axis[0].y) / s;
        z = (p.axis[2].x + p.axis[0].z) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2;
        w = (p.axis[2].x - p.axis[0].z) / s;
        x = (p.axis[1].x + p.axis[0].y) / s;
        y = s / 4;
        z = (p.axis[2].y + p.axis[1].z) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2;
        w = (p.axis[0].y - p.axis[1].x) / s;
        x = (p.axis[2].x + p.axis[0].z) / s;
        y = (p.axis[2].y + p.axis[1].z) / s;
        z = s / 4;
    }
    q[0] = x;
    q[1] = y;
    q[2] = z;
    q[3] = w;
}

struct Surface {
    std::vector<Vec> positions, normals;
};
struct Spot { // a place on a triangle
    std::uint32_t triangle = 0;
    float a = 1, b = 0, c = 0;
};
struct Attachment {
    int bone;
    Spot spot;
    Pose relative; // the bone's matrix seen from the spot
};
struct State {
    const mdl::ModelRecord* model = nullptr;
    const mdl::ModelRecord* target = nullptr;
    std::vector<Attachment> attachments; // parents first
    float world[16], view[16];
    bool haveView = false;
};
State& Current() {
    static State state;
    return state;
}

void UpdatePose(MMDApp* app, mdl::ModelRecord* model) {
    ModelApplyMorphs(model);
    SetPhysicsMode(model, 0, app->ModelSlots(), 0);
    SetPhysicsMode(model, 1, app->ModelSlots(), 0);
}

Surface SkinSurface(mdl::ModelRecord* model) {
    const std::size_t count = model->vertexCount;
    const std::size_t stride =
        32 +
        16 * static_cast<std::size_t>(model->physicsMode == 2 ? model->pmxAdditionalUvCount : 0);
    std::vector<unsigned char> main(count * stride + 16), edge(count * 16 + 16);
    SkinModelVertices(*model, 0.0f, false, false, main.data(), edge.data());
    Surface surface;
    surface.positions.resize(count);
    surface.normals.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::memcpy(&surface.positions[i], main.data() + i * stride, 12);
        std::memcpy(&surface.normals[i], main.data() + i * stride + 12, 12);
    }
    return surface;
}

std::uint32_t Triangles(const mdl::ModelRecord* model) {
    return model->indices != nullptr ? model->indexCount / 3 : 0;
}
bool Corners(const mdl::ModelRecord* model, const Surface& surface, std::uint32_t triangle,
             int index[3]) {
    for (int c = 0; c < 3; ++c) {
        index[c] = model->indices[triangle * 3 + c];
        if (index[c] < 0 || static_cast<std::size_t>(index[c]) >= surface.positions.size())
            return false;
    }
    return true;
}

// The surface at a spot: z axis = outwards, y axis along the triangle.
Pose FrameAt(const mdl::ModelRecord* model, const Surface& surface, const Spot& spot) {
    int i[3];
    Pose frame;
    if (!Corners(model, surface, spot.triangle, i))
        return frame;
    const Vec p0 = surface.positions[i[0]], p1 = surface.positions[i[1]],
              p2 = surface.positions[i[2]];
    const Vec flat = Unit(Cross(p1 - p0, p2 - p0), {0, 1, 0});
    Vec normal = surface.normals[i[0]] * spot.a + surface.normals[i[1]] * spot.b +
                 surface.normals[i[2]] * spot.c;
    normal = Unit(normal, flat);
    frame.origin = p0 * spot.a + p1 * spot.b + p2 * spot.c;
    frame.axis[2] = normal;
    frame.axis[1] = p1 - p0;
    if (std::fabs(Dot(Unit(frame.axis[1], {1, 0, 0}), normal)) > 0.99f)
        frame.axis[1] = p2 - p0;
    Orthonormalize(&frame);
    return frame;
}

bool HitAlong(const mdl::ModelRecord* model, const Surface& surface, Vec from, Vec to, Spot* spot) {
    const Vec direction = to - from;
    float nearest = 1e30f;
    for (std::uint32_t t = 0; t < Triangles(model); ++t) {
        int i[3];
        if (!Corners(model, surface, t, i))
            continue;
        const Vec p0 = surface.positions[i[0]], e1 = surface.positions[i[1]] - p0,
                  e2 = surface.positions[i[2]] - p0;
        const Vec h = Cross(direction, e2);
        const float d = Dot(e1, h);
        if (std::fabs(d) < 1e-12f)
            continue;
        const Vec s = from - p0;
        const float u = Dot(s, h) / d;
        const Vec q = Cross(s, e1);
        const float v = Dot(direction, q) / d, at = Dot(e2, q) / d;
        if (u < 0 || v < 0 || u + v > 1 || at < 0 || at >= nearest)
            continue;
        nearest = at;
        *spot = {t, 1 - u - v, u, v};
    }
    return nearest < 1e30f;
}

Spot NearestTo(const mdl::ModelRecord* model, const Surface& surface, Vec point) {
    Spot best;
    float least = 1e30f;
    for (std::uint32_t t = 0; t < Triangles(model); ++t) {
        int i[3];
        if (!Corners(model, surface, t, i))
            continue;
        // closest point of a triangle
        const Vec p0 = surface.positions[i[0]], p1 = surface.positions[i[1]],
                  p2 = surface.positions[i[2]];
        const Vec e1 = p1 - p0, e2 = p2 - p0, w = point - p0;
        const float d11 = Dot(e1, e1), d12 = Dot(e1, e2), d22 = Dot(e2, e2), d1 = Dot(w, e1),
                    d2 = Dot(w, e2);
        const float bottom = d11 * d22 - d12 * d12;
        float b = -1, c = -1;
        if (bottom > 1e-20f) {
            b = (d22 * d1 - d12 * d2) / bottom;
            c = (d11 * d2 - d12 * d1) / bottom;
        }
        const auto consider = [&](float bb, float cc) {
            const Vec away = p0 + e1 * bb + e2 * cc - point;
            const float distance = Dot(away, away);
            if (distance < least) {
                least = distance;
                best = {t, 1 - bb - cc, bb, cc};
            }
        };
        if (b >= 0 && c >= 0 && b + c <= 1) {
            consider(b, c);
            continue;
        }
        if (d11 > 0)
            consider(std::clamp(d1 / d11, 0.0f, 1.0f), 0);
        if (d22 > 0)
            consider(0, std::clamp(d2 / d22, 0.0f, 1.0f));
        const Vec e3 = p2 - p1;
        const float d33 = Dot(e3, e3);
        if (d33 > 0) {
            const float s = std::clamp(Dot(point - p1, e3) / d33, 0.0f, 1.0f);
            consider(1 - s, s);
        }
    }
    return best;
}

// Gives a bone the matrix `wanted` through its own rotation and movement.
void PlaceBone(mdl::ModelRecord* model, int index, const Pose& wanted) {
    mdl::BoneRecord& bone = model->boneTable[index];
    const Pose parent = Multiply(Inverse(FromMatrix(bone.matLocal)), FromMatrix(bone.matInit));
    Pose local = Multiply(wanted, Inverse(parent));
    const Vec rest{bone.position[0], bone.position[1], bone.position[2]};
    const Vec moved = Apply(rest, local) - rest;
    Orthonormalize(&local);
    bone.trans[0] = moved.x;
    bone.trans[1] = moved.y;
    bone.trans[2] = moved.z;
    ToQuaternion(local, bone.rotQuat);
}

bool Usable(const mdl::ModelRecord* model, int index) {
    const mdl::BoneRecord& bone = model->boneTable[index];
    return bone.hasRigidBody == 0 &&
           (bone.type == mdl::BoneType::RotateMove || bone.type == mdl::BoneType::Move);
}

bool Under(const mdl::ModelRecord* model, int bone, int ancestor) {
    for (int steps = 0; bone >= 0 && steps < 1000; ++steps) {
        bone = model->boneTable[bone].parent;
        if (bone == ancestor)
            return true;
    }
    return false;
}
int Depth(const mdl::ModelRecord* model, int bone) {
    int depth = 0;
    while (bone >= 0 && depth < 1000) {
        bone = model->boneTable[bone].parent;
        ++depth;
    }
    return depth;
}

// The rest orientation of the model turned so that its front (-z) looks along the
// normal and its top stays up as far as possible.
Pose StandOn(const Pose& surface) {
    Pose pose;
    pose.axis[2] = surface.axis[2] * -1.0f;
    pose.axis[1] = std::fabs(pose.axis[2].y) < 0.95f ? Vec{0, 1, 0}
                                                     : Vec{0, 0, pose.axis[2].y > 0 ? -1.0f : 1.0f};
    pose.axis[1] = Unit(pose.axis[1] - pose.axis[2] * Dot(pose.axis[1], pose.axis[2]), {0, 1, 0});
    pose.axis[0] = Cross(pose.axis[1], pose.axis[2]);
    return pose;
}

// The matrix of a bone whose rest position comes to `place`.
Pose MatrixFor(const mdl::BoneRecord& bone, Pose turned, Vec place) {
    turned.origin = {};
    turned.origin = place - Turn({bone.position[0], bone.position[1], bone.position[2]}, turned);
    return turned;
}

bool PasteOn(MMDApp* app, const Options& options, Vec from, Vec to) {
    mdl::ModelRecord* const model = app->CameraMode() == 0 ? app->SelectedModel() : nullptr;
    mdl::ModelRecord* const target = options.target >= 0 && options.target < kModelSlotCount
                                         ? app->ModelSlot(options.target)
                                         : nullptr;
    const int root = model != nullptr ? model->selectedBone : -1;
    if (target == nullptr || target == model || root < 0 ||
        static_cast<std::uint32_t>(root) >= model->boneCount || !Usable(model, root))
        return false;
    UpdatePose(app, target);
    const Surface surface = SkinSurface(target);
    Spot spot;
    if (!HitAlong(target, surface, from, to, &spot))
        return false;

    State& state = Current();
    state.attachments.clear();
    state.model = model;
    state.target = target;
    const Pose frame = FrameAt(target, surface, spot);
    const Pose stand = StandOn(frame);
    mdl::BoneRecord* const bones = model->boneTable;
    UpdatePose(app, model);
    const Pose wanted =
        MatrixFor(bones[root], stand, frame.origin + frame.axis[2] * options.distance);
    PlaceBone(model, root, wanted);
    UpdatePose(app, model);
    state.attachments.push_back(
        {root, spot, Multiply(FromMatrix(bones[root].matInit), Inverse(frame))});

    if (options.followCurve) {
        std::vector<int> children;
        for (std::uint32_t i = 0; i < model->boneCount; ++i)
            if (Usable(model, static_cast<int>(i)) && Under(model, static_cast<int>(i), root))
                children.push_back(static_cast<int>(i));
        std::stable_sort(children.begin(), children.end(),
                         [&](int a, int b) { return Depth(model, a) < Depth(model, b); });
        const Vec normal = frame.axis[2];
        for (const int child : children) {
            const Pose now = FromMatrix(bones[child].matInit);
            const Vec rest{bones[child].position[0], bones[child].position[1],
                           bones[child].position[2]};
            const Vec place = Apply(rest, now);
            // its height over the flat model stays its height over the surface
            const float height =
                Dot(place - Apply({bones[root].position[0], bones[root].position[1],
                                   bones[root].position[2]},
                                  wanted),
                    normal);
            const Spot under = NearestTo(target, surface, place - normal * height);
            const Pose there = FrameAt(target, surface, under);
            // the smallest turn from the normal of the first bone to the one here
            const Vec axis = Cross(normal, there.axis[2]);
            const float sine = std::sqrt(Dot(axis, axis)), cosine = Dot(normal, there.axis[2]);
            Pose turn;
            if (sine > 1e-6f) {
                const Vec k = axis * (1.0f / sine);
                const auto rotate = [&](Vec v) {
                    return v * cosine + Cross(k, v) * sine + k * (Dot(k, v) * (1 - cosine));
                };
                for (Vec& a : turn.axis)
                    a = rotate(a);
            }
            Pose turned = stand;
            for (Vec& a : turned.axis)
                a = Turn(a, turn);
            PlaceBone(model, child,
                      MatrixFor(bones[child], turned,
                                there.origin + there.axis[2] * (height + options.distance)));
            UpdatePose(app, model);
            state.attachments.push_back(
                {child, under, Multiply(FromMatrix(bones[child].matInit), Inverse(there))});
        }
    }
    const int frameNumber = app->CurrentFrame();
    BeginBoneKeyUndo(model, frameNumber, static_cast<int>(state.attachments.size()));
    for (const Attachment& attachment : state.attachments)
        RegisterBonePoseAtFrame(model, attachment.bone, static_cast<std::uint32_t>(frameNumber), 0);
    if (app->LastRegisteredFrame() < static_cast<std::int32_t>(model->maxFrame))
        app->LastRegisteredFrame() = static_cast<std::int32_t>(model->maxFrame);
    RefreshAfterModelEdit(app);
    return true;
}

} // namespace

void NoteView(const float world[16], const float view[16]) {
    State& state = Current();
    std::memcpy(state.world, world, sizeof state.world);
    std::memcpy(state.view, view, sizeof state.view);
    state.haveView = true;
}

bool PasteAlong(MMDApp* app, const Options& options, const float from[3], const float to[3]) {
    return PasteOn(app, options, {from[0], from[1], from[2]}, {to[0], to[1], to[2]});
}

bool PasteAt(MMDApp* app, const Options& options, int x, int y) {
    const State& state = Current();
    const RECT view = app->ViewportRect();
    if (!state.haveView || x < view.left || x >= view.right || y < view.top || y >= view.bottom)
        return false;
    // View space: z of a point is free, x / z and y / z come from the pixel.
    D3DMATRIX projection{};
    if (FAILED(app->Renderer()->device->GetTransform(D3DTS_PROJECTION, &projection)))
        return false;
    const float* const p = &projection.m[0][0];
    const float sx = 2.0f * (static_cast<float>(x - view.left) + 0.5f) /
                         static_cast<float>(view.right - view.left) -
                     1.0f;
    const float sy = 1.0f - 2.0f * (static_cast<float>(y - view.top) + 0.5f) /
                                static_cast<float>(view.bottom - view.top);
    const auto unproject = [&](float z) {
        const float w = p[11] * z + p[15];
        return Vec{(sx * w - p[8] * z - p[12]) / p[0], (sy * w - p[9] * z - p[13]) / p[5], z};
    };
    const Pose back = Inverse(Multiply(FromMatrix(state.world), FromMatrix(state.view)));
    return PasteOn(app, options, Apply(unproject(1.0f), back), Apply(unproject(1000.0f), back));
}

bool Pasted(MMDApp* app) {
    const State& state = Current();
    if (state.attachments.empty() || app->SelectedModel() != state.model)
        return false;
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) != nullptr && app->ModelSlot(slot) == state.target)
            return state.attachments.back().bone < static_cast<int>(state.model->boneCount);
    return false;
}

bool Bake(MMDApp* app, int first, int last, const std::function<bool(int frame)>& goOn) {
    if (!Pasted(app) || first < 0 || last < first)
        return false;
    State& state = Current();
    mdl::ModelRecord* const model = app->SelectedModel();
    mdl::ModelRecord* target = nullptr;
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) == state.target)
            target = app->ModelSlot(slot);
    const int before = app->CurrentFrame();
    BeginBoneKeyUndo(model, before,
                     static_cast<int>(state.attachments.size()) * (last - first + 1));
    bool all = true;
    for (int frame = first; frame <= last; ++frame) {
        for (int slot = 0; slot < kModelSlotCount; ++slot)
            if (mdl::ModelRecord* const other = app->ModelSlot(slot)) {
                SeekModelFrame(*other, frame, 0);
                UpdatePose(app, other);
            }
        // Once more: external parents may come later in the slots.
        UpdatePose(app, target);
        UpdatePose(app, model);
        const Surface surface = SkinSurface(target);
        for (const Attachment& attachment : state.attachments) {
            PlaceBone(model, attachment.bone,
                      Multiply(attachment.relative, FrameAt(target, surface, attachment.spot)));
            UpdatePose(app, model);
        }
        for (const Attachment& attachment : state.attachments)
            if (RegisterBonePoseAtFrame(model, attachment.bone, static_cast<std::uint32_t>(frame),
                                        0) != frame) {
                all = false; // no room for more keys
                break;
            }
        if (!all || !goOn(frame)) {
            all = false;
            break;
        }
    }
    if (app->LastRegisteredFrame() < static_cast<std::int32_t>(model->maxFrame))
        app->LastRegisteredFrame() = static_cast<std::int32_t>(model->maxFrame);
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) != nullptr)
            SeekModelFrame(*app->ModelSlot(slot), before, app->PlaybackPhysicsMode());
    RefreshAfterModelEdit(app);
    return all;
}

} // namespace surface_paste
} // namespace mikudancestudio

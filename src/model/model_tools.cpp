// See model_tools.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

#include "mikudancestudio/d3dx_api.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/scene_order.hpp"

namespace mikudancestudio {
namespace {

mdl::ModelRecord* ModelIn(MMDApp* app, int slot) {
    return slot >= 0 && slot < kModelSlotCount ? app->ModelSlot(slot) : nullptr;
}

// Every place of a model that names an external parent.
template <class Visit> void VisitParents(mdl::ModelRecord* model, Visit&& visit) {
    for (std::uint32_t r = 0; r < model->boneOrderCount; ++r)
        visit(model->boneOrderTable[r].linkedModel, model->boneOrderTable[r].linkedBone);
    std::uint32_t key = 0;
    do {
        mdl::BoneReference* const references = mdl::SelectorStates(model->displayKeys[key]);
        for (std::uint32_t r = 0; references != nullptr && r < model->boneOrderCount; ++r)
            visit(references[r].modelIndex, references[r].boneIndex);
        key = model->displayKeys[key].next;
    } while (key != 0 && key < mdl::kDisplayKeyCapacity);
}

struct Migration {
    const mdl::ModelRecord* model = nullptr;
    std::vector<mdl::BoneReference> before;
};
Migration& LastMigration() {
    static Migration migration;
    return migration;
}

using Matrix = d3dx::D3DXMATRIXF;

} // namespace

std::wstring Widen(const char* text) {
    const int length = MultiByteToWideChar(932, 0, text, -1, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(std::max(length, 1)), L'\0');
    MultiByteToWideChar(932, 0, text, -1, &wide[0], length);
    wide.resize(wide.size() - 1);
    return wide;
}

bool Narrow(const std::wstring& text, char* out, std::size_t size) {
    BOOL lost = FALSE;
    const int length = WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, text.c_str(), -1, nullptr, 0,
                                           nullptr, &lost);
    if (length <= 0 || lost || static_cast<std::size_t>(length) > size)
        return false;
    return WideCharToMultiByte(932, WC_NO_BEST_FIT_CHARS, text.c_str(), -1, out,
                               static_cast<int>(size), nullptr, nullptr) > 0;
}

std::vector<int> ModelSlotsInOrder(MMDApp* app) {
    std::vector<int> slots;
    for (int slot = 0; slot < kModelSlotCount; ++slot)
        if (app->ModelSlot(slot) != nullptr)
            slots.push_back(slot);
    std::stable_sort(slots.begin(), slots.end(), [&](int a, int b) {
        return app->ModelSlot(a)->comboSelIndex < app->ModelSlot(b)->comboSelIndex;
    });
    return slots;
}

std::vector<std::wstring> ModelNames(MMDApp* app, const std::vector<int>& slots) {
    std::vector<std::wstring> names;
    for (const int slot : slots)
        names.push_back(Widen(app->EnglishUI() != 0 ? app->ModelSlot(slot)->nameEn
                                                    : app->ModelSlot(slot)->name));
    return names;
}

void RefreshAfterModelEdit(MMDApp* app) {
    app->SceneModified() = 1;
    if (mdl::ModelRecord* const model = app->CameraMode() == 0 ? app->SelectedModel() : nullptr)
        SyncModelEditControls(model);
    PanelPaint(app);
    SelectionReeval(app);
    app->PhysicsResetPending() = 1;
    InvalidateRect(static_cast<HWND>(app->Hwnd()), nullptr, FALSE);
}

bool RenameModel(MMDApp* app, int slot, const std::wstring& name) {
    mdl::ModelRecord* const model = ModelIn(app, slot);
    if (model == nullptr || name.empty())
        return false;
    // MMD shows the name in the language of the user interface.
    char* const target = app->EnglishUI() != 0 ? model->nameEn : model->name;
    if (!Narrow(name, target, sizeof model->name))
        return false;
    app->SceneModified() = 1;
    RefillModelLists(app);
    return true;
}

int DuplicateModel(MMDApp* app, int slot) {
    const mdl::ModelRecord* const source = ModelIn(app, slot);
    if (source == nullptr)
        return -1;
    int target = 0;
    while (target < kModelSlotCount && app->ModelSlot(target) != nullptr)
        ++target;
    LoadModelFile(app, source->path, false); // reports when there is no room or no file
    mdl::ModelRecord* const copy = ModelIn(app, target);
    if (copy == nullptr)
        return -1;
    if (copy->boneCount != source->boneCount || copy->morphCount != source->morphCount ||
        copy->ikChainCount != source->ikChainCount ||
        copy->boneOrderCount != source->boneOrderCount)
        return target; // the file was replaced since: a fresh model
    std::memcpy(copy->boneKeys, source->boneKeys, sizeof(mdl::BoneKey) * mdl::kBoneKeyCapacity);
    std::memcpy(copy->morphKeys, source->morphKeys, sizeof(mdl::MorphKey) * mdl::kMorphKeyCapacity);
    for (std::size_t i = 0; i < mdl::kDisplayKeyCapacity; ++i) {
        mdl::DisplayKey& to = copy->displayKeys[i];
        const mdl::DisplayKey& from = source->displayKeys[i];
        to.frame = from.frame;
        to.previous = from.previous;
        to.next = from.next;
        to.visible = from.visible;
        if (to.ikStates != nullptr && from.ikStates != nullptr)
            std::memcpy(to.ikStates, from.ikStates, source->ikChainCount);
        if (to.selectorStates != nullptr && from.selectorStates != nullptr)
            std::memcpy(to.selectorStates, from.selectorStates,
                        sizeof(mdl::BoneReference) * source->boneOrderCount);
    }
    std::copy_n(source->boneOrderTable, source->boneOrderCount, copy->boneOrderTable);
    copy->maxFrame = source->maxFrame;
    copy->edgeScale = source->edgeScale;
    copy->toonFlag = source->toonFlag;

    // "name (2)", or the next free number
    std::set<std::wstring> used;
    for (const std::wstring& name : ModelNames(app, ModelSlotsInOrder(app)))
        used.insert(name);
    const std::wstring base = Widen(app->EnglishUI() != 0 ? source->nameEn : source->name);
    for (int number = 2; number < 1000; ++number) {
        const std::wstring name = base + L" (" + std::to_wstring(number) + L")";
        if (used.count(name) == 0) {
            RenameModel(app, target, name);
            break;
        }
    }
    SeekModelFrame(*copy, app->CurrentFrame(), app->PlaybackPhysicsMode());
    RefreshAfterModelEdit(app);
    return target;
}

std::vector<int> ExternalParentsOf(MMDApp* app, int child) {
    std::set<int> parents;
    if (mdl::ModelRecord* const model = ModelIn(app, child))
        VisitParents(model, [&](int& parent, int&) {
            if (parent >= 0)
                parents.insert(parent);
        });
    return {parents.begin(), parents.end()};
}

std::wstring MigrateExternalParent(MMDApp* app, int child, int from, int to) {
    const bool english = app->EnglishUI() != 0;
    mdl::ModelRecord* const model = ModelIn(app, child);
    const mdl::ModelRecord* const source = ModelIn(app, from);
    const mdl::ModelRecord* const target = ModelIn(app, to);
    if (model == nullptr || source == nullptr || target == nullptr || from == to)
        return english ? L"Choose another model."
                       : L"\u5225\u306E\u30E2\u30C7\u30EB\u3092\u9078\u3093\u3067\u304F\u3060\u3055"
                         L"\u3044\u3002";
    // The new parent must not follow the child, directly or through others.
    std::set<int> followed{to};
    std::vector<int> open{to};
    while (!open.empty()) {
        const int slot = open.back();
        open.pop_back();
        if (slot == child)
            return english ? L"The new parent follows this model itself."
                           : L"\u79FB\u884C\u5148\u306E\u30E2\u30C7\u30EB\u304C\u3001\u3053\u306E"
                             L"\u30E2\u30C7\u30EB\u3092\u5916\u90E8\u89AA\u306B\u3057\u3066\u3044"
                             L"\u307E\u3059\uFF08\u5FAA\u74B0\uFF09\u3002";
        for (const int next : ExternalParentsOf(app, slot))
            if (followed.insert(next).second)
                open.push_back(next);
    }
    std::map<int, int> bones;
    std::wstring problem;
    bool camera = false;
    VisitParents(model, [&](int& parent, int& bone) {
        camera = camera || parent == kCameraParent;
        if (parent != from || bones.count(bone) != 0 || !problem.empty())
            return;
        if (bone < 0 || static_cast<std::uint32_t>(bone) >= source->boneCount) {
            bones[bone] = 0;
            return;
        }
        const char* const name = source->boneTable[bone].name;
        int found = -1;
        for (std::uint32_t b = 0; b < target->boneCount; ++b) {
            if (std::strcmp(target->boneTable[b].name, name) != 0)
                continue;
            if (found >= 0) {
                problem = (english ? L"More than one bone of that name: "
                                   : L"\u540C\u3058\u540D\u524D\u306E\u30DC\u30FC\u30F3\u304C\u8907"
                                     L"\u6570\u3042\u308A\u307E\u3059: ") +
                          Widen(name);
                return;
            }
            found = static_cast<int>(b);
        }
        if (found < 0)
            problem = (english ? L"The model has no bone "
                               : L"\u79FB\u884C\u5148\u306B\u30DC\u30FC\u30F3\u304C\u3042\u308A"
                                 L"\u307E\u305B\u3093: ") +
                      Widen(name);
        bones[bone] = found;
    });
    if (camera)
        return english ? L"Models that follow the camera cannot be moved."
                       : L"\u30AB\u30E1\u30E9\u3092\u5916\u90E8\u89AA\u306B\u3057\u305F\u30E2\u30C7"
                         L"\u30EB\u306F\u5BFE\u8C61\u5916\u3067\u3059\u3002";
    if (!problem.empty())
        return problem;
    Migration& last = LastMigration();
    last.model = model;
    last.before.clear();
    VisitParents(model, [&](int& parent, int& bone) {
        last.before.push_back({parent, bone});
        if (parent == from) {
            bone = bones[bone];
            parent = to;
        }
    });
    RefreshAfterModelEdit(app);
    return {};
}

bool UndoParentMigration(MMDApp* app) {
    Migration& last = LastMigration();
    for (int slot = 0; last.model != nullptr && slot < kModelSlotCount; ++slot) {
        mdl::ModelRecord* const model = app->ModelSlot(slot);
        if (model != last.model)
            continue;
        std::size_t count = 0, at = 0;
        VisitParents(model, [&](int&, int&) { ++count; });
        if (count != last.before.size())
            break; // keys were registered or deleted since
        VisitParents(model, [&](int& parent, int& bone) {
            const mdl::BoneReference& before = last.before[at++];
            if (before.modelIndex < 0 || app->ModelSlot(before.modelIndex) != nullptr) {
                parent = before.modelIndex;
                bone = before.boneIndex;
            }
        });
        last = {};
        RefreshAfterModelEdit(app);
        return true;
    }
    last = {};
    return false;
}

void CameraParentMatrix(float out[16]) {
    MMDApp* const app = g_Block;
    auto& api = d3dx::Get();
    // The same view as UpdateSceneViewTransform builds, from the camera of this frame.
    float focus[3] = {app->CameraPositionX(), app->CameraPositionY(), app->CameraPositionZ()};
    float eye[3] = {app->ViewOffsetX(), app->ViewOffsetY(), app->CameraDistance()};
    Matrix rotation, turn, attachment{};
    attachment.m[0][0] = attachment.m[1][1] = attachment.m[2][2] = attachment.m[3][3] = 1.0f;
    const mdl::ModelRecord* const parent = ModelIn(app, app->CameraParentModel());
    const int bone = app->CameraParentBone();
    if (parent != nullptr && bone >= 0 && static_cast<std::uint32_t>(bone) < parent->boneCount) {
        std::memcpy(eye, focus, sizeof eye);
        const mdl::BoneRecord& followed = parent->boneTable[bone];
        const float* const m = followed.matInit;
        for (int c = 0; c < 3; ++c)
            focus[c] = followed.position[0] * m[c] + followed.position[1] * m[4 + c] +
                       followed.position[2] * m[8 + c] + m[12 + c];
        if (app->CameraAttachmentTransformSuppressed() == 0)
            for (int row = 0; row < 3; ++row)
                for (int col = 0; col < 3; ++col)
                    attachment.m[row][col] = m[col * 4 + row];
    }
    api.rotY(&rotation, app->CameraYaw());
    api.rotX(&turn, app->CameraPitch());
    api.multiply(&rotation, &rotation, &turn);
    api.rotZ(&turn, app->CameraRoll());
    api.multiply(&rotation, &rotation, &turn);
    api.multiply(&rotation, &attachment, &rotation);

    // camera = scale * (eye + p) * rotation^-1 + focus.  What is in front of the camera
    // keeps its size and place on the screen when the angle of view (30 at first) changes.
    const float angle = std::clamp(static_cast<float>(app->CameraFov()), 1.0f, 179.0f);
    const float scale =
        std::tan(angle * 3.14159265f / 360.0f) / std::tan(30.0f * 3.14159265f / 360.0f);
    Matrix pose;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col)
            pose.m[row][col] = rotation.m[col][row] * (row < 2 ? scale : 1.0f);
        pose.m[row][3] = 0.0f;
    }
    for (int col = 0; col < 3; ++col)
        pose.m[3][col] = eye[0] * rotation.m[col][0] + eye[1] * rotation.m[col][1] +
                         eye[2] * rotation.m[col][2] + focus[col];
    pose.m[3][3] = 1.0f;
    std::memcpy(out, &pose, sizeof pose);
}

} // namespace mikudancestudio

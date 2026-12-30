// Extension: rename and duplicate models, move external parents to another model.
#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace mikudancestudio {
class MMDApp;

namespace mdl {
struct ModelRecord;
}

// BoneOrderEntry::linkedModel and BoneReference::modelIndex besides model slots.
constexpr int kNoParent = -1;
constexpr int kGroundParent = -2;
constexpr int kCameraParent = -3; // extension

std::wstring Widen(const char* text); // Shift-JIS, as in the model tables
bool Narrow(const std::wstring& text, char* out,
            std::size_t size); // false: does not fit or not in Shift-JIS

// Model slots in the order of the lists.
std::vector<int> ModelSlotsInOrder(MMDApp* app);
std::vector<std::wstring> ModelNames(MMDApp* app, const std::vector<int>& slots);

bool RenameModel(MMDApp* app, int slot, const std::wstring& name);
// The new slot, or -1.
int DuplicateModel(MMDApp* app, int slot);

// Empty on success, otherwise what is wrong (English or Japanese).
std::wstring MigrateExternalParent(MMDApp* app, int child, int from, int to);
bool UndoParentMigration(MMDApp* app);
std::vector<int> ExternalParentsOf(MMDApp* app, int child);

// The pose of the camera (camera space to world, scaled to the angle of view), for
// models whose external parent is the camera.
void CameraParentMatrix(float out[16]);

void RefreshAfterModelEdit(MMDApp* app);
} // namespace mikudancestudio

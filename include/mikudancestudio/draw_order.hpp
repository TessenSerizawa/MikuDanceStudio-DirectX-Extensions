// Extension: draws the transparent materials of chosen models after everything
// opaque, far to near (File > Render settings; "<model file>.draworder").
#pragma once

#include <Windows.h>

#include <cstdint>
#include <vector>

struct IDirect3DDevice9;

namespace mikudancestudio {

class MMDApp;
namespace mdl {
struct ModelRecord;
}

struct MaterialRun {
    mdl::ModelRecord* model;
    bool all;                            // every material in file order (MMD's way)
    std::vector<std::uint32_t> materials; // otherwise these
};

// What the model pass of a frame draws, in order.  Without a sorted model this is
// every model once, in the model draw order.
std::vector<MaterialRun> PlanMaterialRuns(MMDApp* app, IDirect3DDevice9* device);

// File > Render settings > Transparent draw order of the selected model.
void ShowDrawOrderDialog(MMDApp* app, HWND owner);

} // namespace mikudancestudio

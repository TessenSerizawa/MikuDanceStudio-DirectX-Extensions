// Per-model / per-material settings of the compute pre-tessellation
// (DirectX 11 / 12), stored next to the model file as "<model file>.tess".
#pragma once

#include <Windows.h>

namespace mikudancestudio {

class MMDApp;
class D3DRenderer;
namespace mdl {
struct ModelRecord;
}

// Applies the model's .tess file, if any.  Call once its buffers are filled.
void ApplyModelPreTessellation(D3DRenderer* renderer, mdl::ModelRecord* model);

// File > Render settings > Tessellation of the selected model.
void ShowPreTessellationDialog(MMDApp* app, HWND owner);

} // namespace mikudancestudio

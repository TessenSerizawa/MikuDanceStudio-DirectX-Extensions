// See video_upload.hpp.  A file of its own: tests replace bg_overlay.cpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d9.h>

#include <cstdint>

#include "mikudancestudio/d3d9rhi/d3d9rhi.hpp"
#include "mikudancestudio/video_upload.hpp"

namespace mikudancestudio {
namespace {

// Extension: GetDC on a surface of the GPU waits until the GPU is done with it.  On
// DX9 the picture is drawn into one of three surfaces in memory instead, and the
// driver copies it from there.
struct Uploads {
    IDirect3DDevice9* device = nullptr;
    IDirect3DSurface9* surfaces[3] = {};
    std::int32_t width = 0, height = 0;
    int next = 0;
    bool failed = false;
};
Uploads g_uploads;

} // namespace

IDirect3DSurface9* NextVideoUpload(IDirect3DDevice9* device, std::int32_t width,
                                   std::int32_t height) {
    if (d3d9rhi::GetRhiDevice(device) != nullptr)
        return nullptr; // DX11 / DX12 do not wait
    Uploads& u = g_uploads;
    if (u.device != device || u.width != width || u.height != height) {
        ReleaseVideoUploads();
        u.device = device;
        u.width = width;
        u.height = height;
        for (auto& surface : u.surfaces)
            if (FAILED(device->CreateOffscreenPlainSurface(
                    static_cast<UINT>(width), static_cast<UINT>(height), D3DFMT_X8R8G8B8,
                    D3DPOOL_SYSTEMMEM, &surface, nullptr)))
                u.failed = true;
    }
    if (u.failed)
        return nullptr;
    u.next = (u.next + 1) % 3;
    return u.surfaces[u.next];
}

void VideoUploadFailed() { g_uploads.failed = true; }

void ReleaseVideoUploads() {
    for (auto* surface : g_uploads.surfaces)
        if (surface != nullptr)
            surface->Release();
    g_uploads = Uploads();
}

} // namespace mikudancestudio

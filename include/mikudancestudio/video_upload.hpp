// The surfaces a picture of the background video is drawn into on DX9.
#pragma once

#include <d3d9.h>

#include <cstdint>

namespace mikudancestudio {
// The next one, null when the picture is to be drawn into the surface of the GPU.
IDirect3DSurface9* NextVideoUpload(IDirect3DDevice9* device, std::int32_t width,
                                   std::int32_t height);
void VideoUploadFailed();
void ReleaseVideoUploads(); // before the device goes
} // namespace mikudancestudio

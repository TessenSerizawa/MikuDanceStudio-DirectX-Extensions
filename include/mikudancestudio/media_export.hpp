// ===========================================================================
// media_export.hpp - MP4 and image-sequence output (MikuDanceStudio extension)
// ===========================================================================
// "Output AVI" keeps the original DirectShow graph for .avi.  For the other
// formats a sink takes the place of MMDxShow's push interface
// (DShowRecorder::framePush), so the frame-step recording loop, its physics
// and its frame count are the same for every format.
//
//   MP4   H.264 / H.265 + AAC through Media Foundation (hardware encoders are
//         used when present; Media Foundation is loaded at run time)
//   PNG   name_00000.png ..., with or without a transparent background
//   EXR   name_00000.exr ..., half float, linear, premultiplied alpha
//
// Under Wine, which has neither a working AVI writer for DirectShow nor an
// H.264 encoder, .avi goes through a sink too (uncompressed, with the sound
// file as it is) and .mp4 is encoded by the ffmpeg of the host system.
// ===========================================================================
#pragma once

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mikudancestudio {

struct IPushSource;

enum class ExportKind { Avi, Mp4H264, Mp4Hevc, PngAlpha, Png, ExrAlpha };

// OPENFILENAMEW filter of the output dialog, in ExportKind order, then "All".
const wchar_t* ExportFilter(bool english);
// Format for the chosen filter (1-based) and file name; the extension wins
// when it names a different format.
ExportKind ExportKindFor(unsigned filterIndex, const wchar_t* path);
// Gives `path` the extension of `kind` (the dialog only adds a default one
// when none was typed).
std::wstring ExportPathFor(ExportKind kind, const std::wstring& path);
bool IsImageSequence(ExportKind kind);
// name.png -> name_00012.png
std::wstring SequenceFileName(const std::wstring& path, unsigned index);

// True when the program runs on Wine / Proton.
bool RunningOnWine();
// False when the next recording uses the original DirectShow graph.
bool UsesExportSink();

// The format of the next recording (ExportKind::Avi until it is set).
void SetExportKind(ExportKind kind);
ExportKind CurrentExportKind();

struct ExportRequest {
    HWND owner = nullptr;
    bool english = false;
    std::wstring path;
    std::int32_t width = 0, height = 0; // frames are bottom-up BGRA, tightly packed
    float fps = 30.0f;
    std::wstring wavPath; // empty = no audio
    double seconds = 0.0; // length of the timeline part, limits the audio
    bool blackBackground = false;
};

// Starts an export; nullptr (with `error`) when it cannot run.  The sink ends
// the file in BeginStreaming (called by TeardownDShowGraph), reports write
// errors there, and is freed by Release.
IPushSource* CreateExportSink(ExportKind kind, const ExportRequest& request, std::wstring* error);

// Source of linear float RGBA frames for EXR (the emulated DX11 / DX12 device);
// returns false when there is none and the 8-bit frame has to do.
using FloatFrameSource = bool (*)(std::vector<float>* rgba, std::uint32_t* width, std::uint32_t* height);
void SetFloatFrameSource(FloatFrameSource source);

// ---- pure helpers (tested in tests/media_export_test.cpp) ------------------
namespace media {

// Removes the solid background that alpha blending mixed into a pixel:
// colour = alpha * object + (1 - alpha) * background.  Values are 0..1.
float RemoveBackground(float colour, float alpha, float background);

// BT.709 limited range; `bgra` is bottom-up, width and height even.
void BgraToNv12(const std::uint8_t* bgra, std::int32_t strideWidth, std::int32_t sourceHeight,
                std::int32_t width, std::int32_t height, std::uint8_t* nv12);

// Reads PCM (8/16/24/32-bit) or float WAVE data as 16-bit stereo at 44.1 or
// 48 kHz (other rates are resampled to 48 kHz), at most `maxSeconds` of it.
bool DecodeWave(const std::vector<std::uint8_t>& file, double maxSeconds, std::vector<std::int16_t>* stereo,
                std::uint32_t* rate);

// Frame rate as a fraction (29.97 -> 30000/1001).
void FrameRateOf(float fps, std::uint32_t* numerator, std::uint32_t* denominator);

} // namespace media
} // namespace mikudancestudio

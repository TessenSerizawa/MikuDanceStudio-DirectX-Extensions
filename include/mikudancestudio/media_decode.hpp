// Extension: sound and background video in every format Windows can play (Media
// Foundation).
#pragma once

#include <Windows.h>
#include <vfw.h>

#include <string>

namespace mikudancestudio {

bool IsSoundFile(const wchar_t* path); // besides .wav
bool IsVideoFile(const wchar_t* path); // besides .avi

// A PCM .wav beside `path` ("song.mp3.wav"), written now or left from before.
// Empty: not possible, `problem` says why.
std::wstring DecodeToWave(const std::wstring& path, std::wstring* problem);

// The first video track with the interfaces of an .avi stream: 32-bit frames, the
// last ones kept for going back.  The caller releases both.
bool OpenVideo(const wchar_t* path, IAVIStream** stream, IGetFrame** frames, std::wstring* problem);

} // namespace mikudancestudio

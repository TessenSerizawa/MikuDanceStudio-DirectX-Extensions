// ===========================================================================
// long_path.hpp - files in deep folders (MikuDanceStudio extension)
// ===========================================================================
// Paths live in 256-character buffers, in the application state and (as
// Shift-JIS bytes) in the PMM format.  A path that fits is never touched, so
// a PMM names its files exactly as MMD would.  A longer path is replaced by a shorter one to the same file:
// the folder's 8.3 name when the volume has them, otherwise a junction in
// %LOCALAPPDATA%\MikuDanceStudio\Links.  The file name itself is kept, so
// same-name .emd / .fx / .emm files are still found.
// ===========================================================================
#pragma once

#include <Windows.h>
#include <commdlg.h>
#include <shellapi.h> // HDROP

#include <string>

namespace mikudancestudio {

// Longest path that is used as it is: 255 characters, and 255 bytes in the
// PMM file.
constexpr std::size_t kMaxDirectPath = 255;
bool FitsProjectFile(const std::wstring& path);

// `path` itself when it is short enough or no shorter form can be made.
std::wstring ShortenPath(const std::wstring& path);

// GetOpenFileNameW / GetSaveFileNameW for the 256-character buffers: the
// dialog may return a longer path, which is shortened.  Tells the user and
// returns FALSE when it still does not fit.
BOOL OpenFileNameLong(OPENFILENAMEW* dialog);
BOOL SaveFileNameLong(OPENFILENAMEW* dialog);

// Path `index` of a drop as ShortenPath gives it ("" when it does not fit in
// 255 characters; the user has been told).
std::wstring DroppedPath(HDROP drop, UINT index, HWND owner);

// folder + name for a texture.  A result that Windows cannot open (260
// characters) becomes a shorter name of the same file, or "" when there is none.
void JoinTexturePath(wchar_t* destination, std::size_t count, const wchar_t* folder, const wchar_t* name);

} // namespace mikudancestudio

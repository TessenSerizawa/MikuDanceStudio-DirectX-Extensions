// Paths that fit a PMM stay as they are; longer ones get a name that opens the same file.
#include "mikudancestudio/long_path.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace mikudancestudio;

namespace {

int g_failures = 0;

void Check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++g_failures;
    }
}

bool Opens(const std::wstring& path) {
    char text[4] = {};
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        std::fread(text, 1, 3, f);
        std::fclose(f);
    }
    return std::strcmp(text, "abc") == 0;
}

} // namespace

int main() {
    // As in MMD: up to 255 characters and 255 Shift-JIS bytes.
    const std::wstring drive = L"C:\\";
    Check(ShortenPath(drive + std::wstring(252, L'a')) == drive + std::wstring(252, L'a'), "255 characters are kept");
    Check(FitsProjectFile(drive + std::wstring(126, L'\u30DF')), "255 bytes of Japanese text fit");
    Check(!FitsProjectFile(drive + std::wstring(127, L'\u30DF')), "257 bytes of Japanese text do not fit");

    wchar_t temporary[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, temporary);
    std::vector<std::wstring> folders = {std::wstring(L"\\\\?\\") + temporary + L"mds_long_" +
                                         std::to_wstring(GetCurrentProcessId())};
    CreateDirectoryW(folders[0].c_str(), nullptr);
    for (int i = 0; i < 5; ++i) {
        folders.push_back(folders.back() + L"\\" + std::wstring(60, static_cast<wchar_t>(L'a' + i)));
        CreateDirectoryW(folders.back().c_str(), nullptr);
    }
    const std::wstring extended = folders.back() + L"\\model.pmx", path = extended.substr(4);
    HANDLE file = CreateFileW(extended.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    WriteFile(file, "abc", 3, &written, nullptr);
    CloseHandle(file);

    const std::wstring shortened = ShortenPath(path);
    std::printf("%zu -> %zu characters\n", path.size(), shortened.size());
    Check(path.size() > 255 && FitsProjectFile(shortened) && Opens(shortened), "a longer path opens the same file");

    // Textures: short names are only joined, long ones (also with "..") still open.
    wchar_t joined[280];
    JoinTexturePath(joined, 280, L"C:\\m\\", L"tex\\a.png");
    Check(std::wstring(joined) == L"C:\\m\\tex\\a.png", "a short texture path is unchanged");
    const std::wstring folder = folders.back().substr(4) + L"\\";
    const std::wstring name = L"..\\" + std::wstring(60, L'e') + L"\\model.pmx";
    JoinTexturePath(joined, 280, folder.c_str(), name.c_str());
    Check(Opens(joined), "a long texture path opens");

    DeleteFileW(extended.c_str());
    // A junction, if one was made, points to the folder that is deleted now.
    const std::size_t slash = shortened.find_last_of(L'\\');
    if (shortened.find(L"\\MikuDanceStudio\\Links\\") != std::wstring::npos)
        RemoveDirectoryW(shortened.substr(0, slash).c_str());
    for (auto it = folders.rbegin(); it != folders.rend(); ++it)
        RemoveDirectoryW(it->c_str());
    if (g_failures == 0)
        std::printf("PASS\n");
    return g_failures == 0 ? 0 : 1;
}

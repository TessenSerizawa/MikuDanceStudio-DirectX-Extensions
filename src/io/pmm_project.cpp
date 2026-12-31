#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <cstdio>
#include <cwchar>
#include <fcntl.h>
#include <optional>
#include <share.h>
#include <string>
#include <string_view>
#include <sys/stat.h>

#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/buffered_file.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/load_times.hpp"
#include "mikudancestudio/render_backend.hpp"
#include "mikudancestudio/scene_order.hpp"
#include "mikudancestudio/scenes.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "../window/file_dialog.hpp"
#include "pmm_io_common.hpp"

namespace mikudancestudio {
namespace pmm_io {

ProjectFile::ProjectFile(const wchar_t* path, int flags)
    : error_(_wsopen_s(&fd_, path, flags | _O_BINARY, _SH_DENYNO, _S_IWRITE)) {
}

bool ProjectFile::Close() {
    const int fd = fd_;
    fd_ = -1;
    return fd == -1 || _close(fd) == 0;
}

void SetProjectTitle(MMDApp& app) {
    std::wstring title = AppTitleName();
    if (app.EnvFileName()[0] != L'\0') // "" = untitled
        title += std::wstring(L" [") + app.EnvFileName() + L"]";
    SetWindowTextW(app.MainWindow(), title.c_str());
}

} // namespace pmm_io

namespace {
void SetProjectDirectory(PathResolutionWorkspace& paths, std::wstring_view path) {
    const auto userFile = path.find(L"UserFile");
    if (userFile != path.npos)
        path = path.substr(0, userFile);
    else if (!path.empty() && path.back() != L'\\')
        path = {};
    if (path.empty())
        paths.projectDirectory[0] = L'\0';
    else
        wcsncpy_s(paths.projectDirectory, path.data(), path.size());
}

void OpenError(MMDApp& app, const char* english, const wchar_t* japanese) {
    if (app.EnglishUI())
        MessageBoxA(app.MainWindow(), english, "open file", MB_OK);
    else
        files::JapaneseMessage(app, japanese, L"ファイル読込", MB_OK);
}

enum class Operation {
    Open,
    Save
};

void FileError(MMDApp& app, Operation operation, int error) {
    const bool saving = operation == Operation::Save;
    if (app.EnglishUI()) {
        char message[64];
        sprintf_s(message, saving ? "Cannot save file:%d" : "Cannot open file:%d", error);
        MessageBoxA(app.MainWindow(), message, saving ? "save file" : "open file", MB_OK);
    } else {
        wchar_t message[64];
        swprintf_s(message,
                   saving ? L"ファイルが保存できません:%d" : L"ファイルが読み込めません:%d", error);
        files::JapaneseMessage(app, message, saving ? L"ファイル保存" : L"ファイル読込", MB_OK);
    }
}

std::optional<pmm_io::PmmStream> ReadVersion(MMDApp& app, int fd) {
    constexpr std::string_view signature = "Polygon Movie maker";
    char header[pmm_io::kHeaderSize + 1]{};
    const int count = _read(fd, header, pmm_io::kHeaderSize);
    const auto start = std::string_view(header).find(signature);
    if (start == signature.npos) {
        OpenError(app, "This isn't the data for Polygon Movie Maker!",
                  L"このファイルはPolygon Movie Maker用ファイルではありません");
        return std::nullopt;
    }

    // MMD skips one separator byte and compares all five bytes, including the NUL.
    const auto offset = start + signature.size() + 1;
    if (count == pmm_io::kHeaderSize && offset + 5 <= pmm_io::kHeaderSize) {
        const std::string_view version(header + offset, 5);
        if (version == std::string_view("0001", 5))
            return pmm_io::PmmStream::V1;
        if (version == std::string_view("0002", 5))
            return pmm_io::PmmStream::V2;
    }
    OpenError(app, "Cannot read this version of pmm!", L"このバージョンのpmmファイルは読めません");
    return std::nullopt;
}
} // namespace

void InitializeProjectPaths(MMDApp& app) {
    auto& paths = app.PathWorkspace();
    wcscpy_s(paths.executableDirectory, app.ExeDir());
    SetProjectDirectory(paths, paths.executableDirectory);
}

void AviBgOverlayRefresh(MMDApp* app); // bg_overlay.cpp

static void ReadScenes(MMDApp* app) {
    const load_times::Timer timer(load_times::kScenes);
    scenes::ReadBeside(app, app->EnvFileName());
    if (scenes::g_videoOffset != 0 && app->AviBackgroundEnabled() == 1)
        AviBgOverlayRefresh(app);
}

void LoadSceneFile(MMDApp& app) {
    g_sceneOrderLoaded = true; // extension: keep the draw order of the file
    app.SceneModified() = 0;
    pmm_io::ProjectFile file(app.EnvFileName(), _O_RDONLY);
    if (file.Error()) {
        FileError(app, Operation::Open, file.Error());
        return;
    }

    const LoadGuard guard(app.MainWindow());
    const load_times::Timer timer(load_times::kRest, load_times::Restart(&load_times::g_load));
    load_times::g_effectsPending = true;
    ForgetSceneHistory();
    scenes::Forget();
    app.WindowLayoutReady() = 0;
    SetProjectDirectory(app.PathWorkspace(), app.EnvFileName());
    const auto version = ReadVersion(app, file.Descriptor());
    if (!version)
        return;

    const auto result = [&] {
        const ReadAhead buffer(file.Descriptor()); // not longer: the number is used again
        return *version == pmm_io::PmmStream::V1 ? pmm_io::LoadSceneV1(app, file)
                                                 : pmm_io::LoadSceneV2(app, file);
    }();
    if (result != pmm_io::SceneReadResult::Loaded) {
        pmm_io::ResetFailedScene(app, result);
        return;
    }
    {
        const load_times::Timer effectsTimer(load_times::kEffects);
        mme::NotifyPmmLoaded(&app);
    }
    pmm_io::RefreshLoadedScene(app, *version);
    ReadScenes(&app);
}

// MikuDanceStudio extension (auto save): the project as it is now, into another
// file.  Leaves the project's name, title and unsaved-changes flag alone.
bool WriteSceneCopy(MMDApp* app, const wchar_t* path) {
    int fd = -1;
    if (_wsopen_s(&fd, path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _SH_DENYNO, _S_IWRITE) !=
        0)
        return false;
    bool written = false;
    {
        WriteBehind buffer(fd);
        pmm_io::WriteSceneV2(*app, fd);
        written = buffer.Finish() && _lseeki64(fd, 0, SEEK_CUR) > 0;
    }
    return _close(fd) == 0 && written;
}

void SetSceneTitle(MMDApp* app) {
    pmm_io::SetProjectTitle(*app);
}

void SaveSceneFile(MMDApp& app) {
    if (app.EnvFileName()[0] == L'\\') {
        if (app.EnglishUI())
            MessageBoxA(app.MainWindow(), "Cannot open save file", "save", MB_OK);
        else
            files::JapaneseMessage(app, L"そのフォルダにはセーブできません", L"save", MB_OK);
        return;
    }

    const load_times::Timer timer(load_times::kRest, load_times::Restart(&load_times::g_save));
    app.SceneModified() = 0;
    pmm_io::ProjectFile file(app.EnvFileName(), _O_WRONLY | _O_CREAT | _O_TRUNC);
    if (file.Error()) {
        FileError(app, Operation::Save, file.Error());
        return;
    }

    app.WindowLayoutReady() = 0;
    bool written = false;
    {
        const scenes::SaveScope scope(&app); // extension: scene 1, the others go beside the file
        WriteBehind buffer(file.Descriptor());
        pmm_io::WriteSceneV2(app, file.Descriptor());
        written = buffer.Finish();
        const load_times::Timer scenesTimer(load_times::kScenes);
        written = written && scope.WriteBeside(app.EnvFileName());
    }
    if (!file.Close() || !written) { // extension: the original does not notice
        app.SceneModified() = 1;
        app.WindowLayoutReady() = 1;
        MessageBoxW(
            app.MainWindow(),
            app.EnglishUI() != 0
                ? L"The project could not be written completely.\nCheck the free space and save it "
                  L"again."
                : L"\u30D7\u30ED\u30B8\u30A7\u30AF\u30C8\u3092\u6700\u5F8C\u307E\u3067\u4FDD\u5B58"
                  L"\u3067\u304D\u307E\u305B\u3093\u3067\u3057\u305F\u3002\n"
                  L"\u7A7A\u304D\u5BB9\u91CF\u3092\u78BA\u8A8D\u3057\u3066\u3001\u3082\u3046\u4E00"
                  L"\u5EA6\u4FDD\u5B58\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
            L"MikuDanceStudio", MB_OK | MB_ICONWARNING);
        return;
    }
    pmm_io::SetProjectTitle(app);
    MessageBeep(MB_ICONASTERISK);
    app.WindowLayoutReady() = 1;
    const load_times::Timer effectsTimer(load_times::kEffects);
    mme::NotifyPmmSaved(&app);
}

} // namespace mikudancestudio

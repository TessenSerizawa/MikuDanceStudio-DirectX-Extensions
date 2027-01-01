#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "file_dialog.hpp"

#include <Windows.h>
#include <shellapi.h>
#include <cwchar>
#include <string_view>
#include <type_traits>

#include "mikudancestudio/charset_conv.hpp"
#include "mikudancestudio/long_path.hpp"
#include "mikudancestudio/media_decode.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/mme_bridge.hpp"
#include "mikudancestudio/motion_files.hpp"
#include "mikudancestudio/ported_funcs.hpp"

namespace mikudancestudio {
namespace files {
namespace {
enum class Source {
    Startup,
    Drop,
    Dialog
};
enum class Match {
    StartupAndDrop,
    DropOnly
};

struct FilePattern {
    Type type;
    Match sources;
    const wchar_t* lower;
    const wchar_t* upper;
    const wchar_t* mixed;
    FolderPolicy folder = FolderPolicy::FollowMenu;
};

// Both entry points search the entire path in this order. Mixed case is drop-only.
constexpr FilePattern kPatterns[] = {
    {Type::Project, Match::StartupAndDrop, L".pmm", L".PMM", L".Pmm"},
    {Type::Model, Match::StartupAndDrop, L".pmd", L".PMD", L".Pmd"},
    {Type::Model, Match::StartupAndDrop, L".pmx", L".PMX", L".Pmx"},
    {Type::Pose, Match::DropOnly, L".vpd", L".VPD", L".Vpd"},
    {Type::Motion, Match::DropOnly, L".vmd", L".VMD", L".Vmd"},
    {Type::Accessory, Match::StartupAndDrop, L".x", L".X", nullptr},
    {Type::Accessory, Match::DropOnly, L".vac", L".VAC", L"Vac"},
    {Type::Video, Match::DropOnly, L".avi", L".AVI", L".Avi"},
    {Type::Picture, Match::DropOnly, L".bmp", L".BMP", L".Bmp"},
    {Type::Picture, Match::DropOnly, L".jpg", L".JPG", L".Jpg", FolderPolicy::Keep},
    {Type::Wave, Match::DropOnly, L".wav", L".WAV", L".Wav"},
    {Type::LipSync, Match::DropOnly, L".vsq", L".VSQ", L".Vsq"},
    {Type::OpenNI, Match::DropOnly, L".oni", L".ONI", L".Oni"},
};

const FilePattern* Identify(std::wstring_view path, Source source) {
    const auto contains = [&](const wchar_t* text) { return path.find(text) != path.npos; };
    for (const auto& pattern : kPatterns) {
        if (source == Source::Startup && pattern.sources == Match::DropOnly)
            continue;
        if (contains(pattern.lower) || contains(pattern.upper) ||
            (source == Source::Drop && pattern.mixed && contains(pattern.mixed)))
            return &pattern;
    }
    return nullptr;
}

bool HasExtension(const wchar_t* path, const wchar_t* extension) {
    const wchar_t* dot = std::wcsrchr(path, L'.');
    return dot != nullptr && _wcsicmp(dot, extension) == 0;
}

// MikuDanceStudio extension: an effect or a .emd mapping dropped on the window
// is assigned to the selected model.  False when the file is neither.
bool DropEffectFile(MMDApp& app, const wchar_t* path) {
    if (!HasExtension(path, L".fx") && !HasExtension(path, L".fxsub") && !HasExtension(path, L".emd"))
        return false;
    mdl::ModelRecord* model = app.CameraMode() == 0 ? app.SelectedModel() : nullptr;
    if (model == nullptr) {
        MessageBoxW(app.MainWindow(),
                    app.EnglishUI() != 0
                        ? L"Select the model the effect is for, then drop the file again."
                        : L"エフェクトを割り当てるモデルを選択してから、もう一度ドロップしてください。",
                    L"MMEffect", MB_OK | MB_ICONINFORMATION);
        return true;
    }
    mme::AssignEffectFile(model, path);
    app.state.messageSeen = 1; // draw a frame
    app.SceneModified() = 1;
    return true;
}

// Extension: formats MMD does not know.
const FilePattern* IdentifyMedia(const wchar_t* path) {
    static constexpr FilePattern video{Type::Video, Match::DropOnly, L"", L"", nullptr},
        sound{Type::Wave, Match::DropOnly, L"", L"", nullptr},
        picture{Type::Picture, Match::DropOnly, L"", L"", nullptr, FolderPolicy::Keep};
    if (HasExtension(path, L".png"))
        return &picture;
    if (IsVideoFile(path))
        return &video;
    return IsSoundFile(path) ? &sound : nullptr;
}

void RequireModelForOpenNI(MMDApp& app, UINT flags) {
    if (app.EnglishUI())
        MessageBoxA(app.MainWindow(), "Please select model!", "open oni data", flags);
    else
        JapaneseMessage(app, L"カメラ・照明モードではoniデータは読めません", L"oni読込", flags);
}

void Load(MMDApp& app, Type type, const wchar_t* path, Source source,
          FolderPolicy folder = FolderPolicy::FollowMenu) {
    if (type == Type::Wave)
        wcscpy_s(app.state.wavPath, path);
    RememberFolder(app, type, path, folder);

    switch (type) {
    case Type::Project:
        wcscpy_s(app.state.envFileName, path);
        LoadSceneFile(app);
        return;
    case Type::Model:
        LoadModelFile(&app, path);
        return;
    case Type::Accessory:
        LoadAccessoryFile(path);
        return;
    case Type::Pose:
        LoadVpdFile(app, path);
        break;
    case Type::Motion:
        LoadVmdMotion(app, path);
        break;
    case Type::Wave:
        LoadWaveFile(&app);
        break;
    case Type::Video:
        wcscpy_s(app.state.aviBackgroundPath, path);
        LoadAviFile(&app);
        break;
    case Type::Picture:
        wcscpy_s(app.state.pictureBackgroundPath, path);
        LoadBackgroundPicture(&app);
        break;
    case Type::LipSync:
        LoadVsqFile(app, path);
        break;
    case Type::OpenNI: {
        if (app.state.depthDeviceEnabled)
            DisableKinect(&app);
        char sjisPath[256]{};
        WideToSjis(app.Renderer(), sjisPath, path, sizeof sjisPath);
        OpenNiInit(&app, sjisPath);
        return;
    }
    }

    // The editor records an accepted import even when the reader reports an error.
    if (type != Type::Pose)
        app.SceneModified() = 1;
    if (source == Source::Dialog && (type == Type::Pose || type == Type::Motion))
        app.PhysicsResetPending() = 1;
}

bool AcceptDrop(MMDApp& app, const wchar_t* path, bool confirm = true) {
    if (DropEffectFile(app, path))
        return true;
    const auto* pattern = Identify(path, Source::Drop);
    if (const auto* media = IdentifyMedia(path))
        pattern = media;
    if (!pattern)
        return true;
    const auto type = pattern->type;
    // Motion readers use the drop path directly. The other loaders first copy it
    // into a fixed-size model, project or media path.
    if (type != Type::Pose && type != Type::Motion && type != Type::LipSync &&
        std::wcslen(path) >= std::extent_v<Path>)
        return true;
    if (type == Type::Project && confirm && !ConfirmOpenProject(app, false))
        return false;
    if (app.CameraMode()) {
        switch (type) {
        case Type::Pose:
            if (app.EnglishUI())
                MessageBoxA(app.MainWindow(), "Not selected model!", "open pose data", MB_OK);
            else
                JapaneseMessage(app, L"カメラ・照明モードではポーズデータは読めません",
                                L"ポーズ読込", MB_OK);
            return true;
        case Type::LipSync:
            if (app.EnglishUI())
                MessageBoxA(app.MainWindow(), "Not selected model!", "open vsq data", MB_OK);
            else
                JapaneseMessage(app, L"カメラ・照明モードではvsqデータは読めません", L"vsq読込",
                                MB_OK);
            return true;
        case Type::OpenNI:
            RequireModelForOpenNI(app, MB_OK);
            return true;
        default:
            break;
        }
    }
    Load(app, type, path, Source::Drop, pattern->folder);
    return true;
}
} // namespace

void Open(MMDApp& app, Type type) {
    if (type == Type::OpenNI && app.CameraMode()) {
        RequireModelForOpenNI(app, MB_TOPMOST);
        return;
    }
    Path path;
    if (ChooseInput(app, type, path))
        Load(app, type, path, Source::Dialog);
}

OpenResult OpenPath(MMDApp& app, const wchar_t* path, bool discard) {
    const DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return OpenResult::Unknown;
    const std::wstring usable = ShortenPath(path);
    const auto* media = IdentifyMedia(usable.c_str());
    const auto* pattern = media ? media : Identify(usable, Source::Drop);
    if (!pattern || usable.size() >= std::extent_v<Path>)
        return OpenResult::Unknown;
    if (pattern->type == Type::Project && app.SceneModified() && !discard)
        return OpenResult::Unsaved;
    AcceptDrop(app, usable.c_str(), false);
    app.MessageSeen() = 1;
    return OpenResult::Opened;
}

void OpenStartupFile(MMDApp& app) {
    auto* argument = app.EnvFileName();
    if (!*argument)
        return;
    SetCurrentDirectoryW(app.ExeDir());
    if (*argument == L'"') {
        ++argument;
        if (auto* end = std::wcschr(argument, L'"'))
            *end = L'\0';
    }
    Path path;
    wcscpy_s(path, argument);
    if (const auto* pattern = Identify(path, Source::Startup))
        Load(app, pattern->type, path, Source::Startup, FolderPolicy::Startup);
}
} // namespace files

void HandleDropFiles(HDROP drop) {
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        // Extension: longer paths are replaced by a shorter one to the same file.
        const std::wstring path = DroppedPath(drop, i, g_Block->MainWindow());
        if (!path.empty() && !files::AcceptDrop(*g_Block, path.c_str()))
            break;
    }
    DragFinish(drop);
}
} // namespace mikudancestudio

// See extras_menu.hpp.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cmath>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "../media/wave_shift.hpp"
#include "mikudancestudio/edit_tools.hpp"
#include "mikudancestudio/extras_menu.hpp"
#include "mikudancestudio/load_guard.hpp"
#include "mikudancestudio/long_path.hpp"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/model.hpp"
#include "mikudancestudio/model_tools.hpp"
#include "mikudancestudio/playback_speed.hpp"
#include "mikudancestudio/ported_funcs.hpp"
#include "mikudancestudio/edit_history.hpp"
#include "mikudancestudio/scene_export.hpp"
#include "mikudancestudio/scenes.hpp"
#include "mikudancestudio/shortcuts.hpp"
#include "mikudancestudio/simple_form.hpp"
#include "mikudancestudio/timeline_view.hpp"

namespace mikudancestudio {
void AviBgOverlayRefresh(MMDApp* app); // bg_overlay.cpp

namespace {

enum : unsigned {
    kSpeedFirst = kExtrasMenuFirst, // 0.25, 0.5, 0.75, 1, 1.25, 1.5, 2
    kSpeedLast = kSpeedFirst + 6,
    kWaveShift,
    kRename,
    kDuplicate,
    kMigrateParent,
    kUndoMigration,
    kCorrectKeys,
    kSurfacePaste,
    kReplaceModel,
    kSceneNew,
    kSceneCopy,
    kSceneRename,
    kSceneExport,
    kSceneDelete,
    kSlower, // these four only by key
    kFaster,
    kPreviousScene,
    kNextScene,
    kExportScenes,
    kVideoOffset,
    kSettings,
    kShortcuts,
    kSceneFirst = kExtrasMenuFirst + 0x100, // one for each scene
    kSceneLast = kSceneFirst + 98,
};
constexpr float kSpeeds[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f};

HMENU g_menu = nullptr;
HMENU g_sceneMenu = nullptr;
constexpr int kSceneButtons = 9; // in the menu bar

const wchar_t* Text(MMDApp* app, const wchar_t* japanese, const wchar_t* english) {
    return app->EnglishUI() != 0 ? english : japanese;
}

HWND Main(MMDApp* app) { return static_cast<HWND>(app->Hwnd()); }

void Tell(MMDApp* app, const std::wstring& text) {
    MessageBoxW(Main(app), text.c_str(), Text(app, L"\u62E1\u5F35", L"Extras"),
                MB_OK | MB_ICONINFORMATION);
}

// The selected model in model edit mode, -1 otherwise.
int EditedModel(MMDApp* app) {
    return app->CameraMode() == 0 && app->SelectedModel() != nullptr ? app->SelectedModelSlot()
                                                                     : -1;
}

void ShiftWaveFile(MMDApp* app) {
    if (app->WaveEnabled() == 0 || app->WavePath()[0] == L'\0') {
        Tell(app, Text(app,
                       L"WAV "
                       L"\u3092\u8AAD\u307F\u8FBC\u3093\u3067\u304B\u3089\u4F7F\u3063\u3066\u304F"
                       L"\u3060\u3055\u3044\u3002",
                       L"Load a WAV file first."));
        return;
    }
    std::vector<FormField> fields(2);
    fields[0].kind = FormField::Kind::Note;
    fields[0].label = Text(app,
                           L"\u6B63\u306E\u6570\u3067\u9045\u304F\u3001\u8CA0\u306E\u6570\u3067"
                           L"\u65E9\u304F\u59CB\u307E\u308A\u307E\u3059\uFF08\u00B130 "
                           L"\u30D5\u30EC\u30FC\u30E0\uFF09\u3002\n\u5143\u306E WAV "
                           L"\u306F\u5909\u66F4\u305B\u305A\u3001\u5225\u540D\u3067\u4FDD\u5B58"
                           L"\u3057\u307E\u3059\u3002",
                           L"Positive: starts later, negative: earlier (up to 30 frames).\nThe WAV "
                           L"file itself is kept; a copy is written.");
    fields[1].label =
        Text(app, L"\u305A\u3089\u3059\u30D5\u30EC\u30FC\u30E0\u6570", L"Frames to move");
    fields[1].text = L"0";
    if (!AskForm(Main(app),
                 Text(app, L"WAV \u306E\u958B\u59CB\u4F4D\u7F6E\u3092\u8ABF\u6574",
                      L"Move the start of the WAV"),
                 &fields, app->EnglishUI() != 0))
        return;
    const int frames = _wtoi(fields[1].text.c_str());
    if (frames == 0)
        return;
    if (frames < -30 || frames > 30) {
        Tell(app,
             Text(app, L"-30\uFF5E30 \u3067\u5165\u529B\u3057\u3066\u304F\u3060\u3055\u3044\u3002",
                  L"Enter a number from -30 to 30."));
        return;
    }
    const std::wstring source = app->WavePath();
    const std::size_t dot = source.find_last_of(L'.');
    const std::size_t slash = source.find_last_of(L"\\/");
    const std::wstring stem =
        dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)
            ? source.substr(0, dot)
            : source;
    std::wstring target;
    for (int copy = 1; copy < 1000; ++copy) {
        wchar_t tail[64];
        if (copy == 1)
            swprintf_s(tail, L"_%+df.wav", frames);
        else
            swprintf_s(tail, L"_%+df_%d.wav", frames, copy);
        target = stem + tail;
        if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES)
            break;
    }
    if (target.size() >= 256) {
        Tell(app, Text(app, L"\u30D1\u30B9\u304C\u9577\u3059\u304E\u307E\u3059\u3002",
                       L"The path is too long."));
        return;
    }
    switch (ShiftWave(source.c_str(), target.c_str(), frames / 30.0)) {
    case WaveShiftResult::Done:
        break;
    case WaveShiftResult::NotPcm:
        Tell(app, Text(app,
                       L"8 / 16 \u30D3\u30C3\u30C8 PCM \u306E WAV "
                       L"\u306B\u5BFE\u5FDC\u3057\u3066\u3044\u307E\u3059\u3002",
                       L"Only 8 and 16-bit PCM files are supported."));
        return;
    default:
        DeleteFileW(target.c_str());
        Tell(app,
             Text(app,
                  L"WAV \u3092\u66F8\u304D\u51FA\u305B\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
                  L"The WAV file could not be written."));
        return;
    }
    CloseDataFile(app->Audio());
    wcscpy_s(app->WavePath(), 0x100, target.c_str());
    LoadWaveFile(app);
    app->SceneModified() = 1;
}

void AskNewName(MMDApp* app) {
    const int slot = EditedModel(app);
    if (slot < 0)
        return;
    std::vector<FormField> fields(1);
    fields[0].label = Text(app, L"\u30E2\u30C7\u30EB\u540D", L"Model name");
    fields[0].text = ModelNames(app, {slot})[0];
    if (!AskForm(Main(app),
                 Text(app, L"\u30E2\u30C7\u30EB\u540D\u306E\u5909\u66F4", L"Rename the model"),
                 &fields, app->EnglishUI() != 0))
        return;
    if (!RenameModel(app, slot, fields[0].text))
        Tell(app, Text(app,
                       L"\u3053\u306E\u540D\u524D\u306F\u4F7F\u3048\u307E\u305B\u3093\u3002\u5168"
                       L"\u89D2 24 \u6587\u5B57\u307E\u3067\u306E\u3001Shift_JIS "
                       L"\u3067\u8868\u305B\u308B\u540D\u524D\u306B\u3057\u3066\u304F\u3060\u3055"
                       L"\u3044\u3002",
                       L"This name cannot be used: at most 49 bytes in Shift-JIS."));
}

void AskNewParent(MMDApp* app) {
    const int child = EditedModel(app);
    if (child < 0)
        return;
    const std::vector<int> from = ExternalParentsOf(app, child);
    if (from.empty()) {
        Tell(app,
             Text(app,
                  L"\u3053\u306E\u30E2\u30C7\u30EB\u306B\u306F\u3001\u5225\u306E\u30E2\u30C7\u30EB"
                  L"\u3078\u306E\u5916\u90E8\u89AA\u304C\u3042\u308A\u307E\u305B\u3093\u3002",
                  L"This model does not follow another model."));
        return;
    }
    std::vector<int> to;
    for (const int slot : ModelSlotsInOrder(app))
        if (slot != child)
            to.push_back(slot);
    std::vector<FormField> fields(2);
    fields[0].kind = fields[1].kind = FormField::Kind::List;
    fields[0].label = Text(app, L"\u4ECA\u306E\u5916\u90E8\u89AA", L"External parent now");
    fields[0].items = ModelNames(app, from);
    fields[1].label = Text(app, L"\u79FB\u884C\u5148", L"New parent");
    fields[1].items = ModelNames(app, to);
    if (!AskForm(Main(app),
                 Text(app, L"\u5225\u30E2\u30C7\u30EB\u3078\u5916\u90E8\u89AA\u3092\u79FB\u884C",
                      L"Move the external parent"),
                 &fields, app->EnglishUI() != 0) ||
        fields[0].choice < 0 || fields[1].choice < 0)
        return;
    const std::wstring problem =
        MigrateExternalParent(app, child, from[static_cast<std::size_t>(fields[0].choice)],
                              to[static_cast<std::size_t>(fields[1].choice)]);
    if (!problem.empty())
        Tell(app, problem);
}

bool AskFile(MMDApp* app, bool save, const wchar_t* title, const wchar_t* filter,
             const wchar_t* extension, std::wstring* path) {
    wchar_t file[256] = {};
    wcscpy_s(file, path->size() < 256 ? path->c_str() : L"");
    wchar_t name[256] = {};
    OPENFILENAMEW ask{};
    ask.lStructSize = sizeof ask;
    ask.hwndOwner = Main(app);
    ask.lpstrFilter = filter;
    ask.lpstrFile = file;
    ask.nMaxFile = 256;
    ask.lpstrFileTitle = name;
    ask.nMaxFileTitle = 256;
    ask.lpstrTitle = title;
    ask.lpstrDefExt = extension;
    ask.Flags = save ? OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR : OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (save ? !SaveFileNameLong(&ask) : !OpenFileNameLong(&ask))
        return false;
    *path = file;
    return true;
}

bool SameFile(const std::wstring& a, const std::wstring& b) {
    wchar_t left[1024] = {}, right[1024] = {};
    return GetFullPathNameW(a.c_str(), 1024, left, nullptr) != 0 &&
           GetFullPathNameW(b.c_str(), 1024, right, nullptr) != 0 && _wcsicmp(left, right) == 0;
}

// "<project>_<tail>.pmm" beside the open project, or empty.
std::wstring Suggest(MMDApp* app, const std::wstring& tail) {
    std::wstring path = app->EnvFileName();
    const std::size_t dot = path.find_last_of(L'.');
    return dot == std::wstring::npos ? std::wstring() : path.substr(0, dot) + L"_" + tail + L".pmm";
}

constexpr wchar_t kProjectFilter[] = L"PMM (*.pmm)\0*.pmm\0";

bool AskProject(MMDApp* app, const wchar_t* title, std::wstring* path) {
    if (!AskFile(app, true, title, kProjectFilter, L"pmm", path))
        return false;
    if (app->EnvFileName()[0] != L'\0' && SameFile(*path, app->EnvFileName())) {
        Tell(app, Text(app,
                       L"\u958B\u3044\u3066\u3044\u308B PMM "
                       L"\u3068\u306F\u5225\u306E\u540D\u524D\u306B\u3057\u3066\u304F\u3060\u3055"
                       L"\u3044\u3002",
                       L"Choose another name than the open project."));
        return false;
    }
    return true;
}

void ReplaceModel(MMDApp* app) {
    const int slot = EditedModel(app);
    if (slot < 0)
        return;
    std::wstring model, project = Suggest(app, L"replaced");
    if (!AskFile(
            app, false,
            Text(app, L"\u5DEE\u3057\u66FF\u3048\u5148\u306E\u30E2\u30C7\u30EB", L"The new model"),
            L"PMX, PMD\0*.pmx;*.pmd\0", L"pmx", &model) ||
        !AskProject(
            app,
            Text(app, L"\u65B0\u3057\u3044 PMM \u306E\u4FDD\u5B58\u5148", L"Save the new project"),
            &project))
        return;
    const std::wstring problem = scenes::ExportWithModel(app, slot, model.c_str(), project.c_str());
    Tell(app, problem.empty() ? Text(app,
                                     L"\u65B0\u3057\u3044 PMM "
                                     L"\u3092\u66F8\u304D\u51FA\u3057\u307E\u3057\u305F\u3002\u958B"
                                     L"\u3044\u3066\u3044\u308B\u30B7\u30FC\u30F3\u306F\u5909\u66F4"
                                     L"\u3057\u3066\u3044\u307E\u305B\u3093\u3002",
                                     L"The new project was written. The open one is unchanged.")
                              : problem.c_str());
}

void ExportShownScene(MMDApp* app) {
    std::wstring project = Suggest(app, scenes::Name(scenes::Current()));
    if (project.find_first_of(L"*?\"<>|", 3) != std::wstring::npos)
        project.clear();
    if (AskProject(app,
                   Text(app,
                        L"\u8868\u793A\u4E2D\u306E\u30B7\u30FC\u30F3\u3092\u5358\u72EC\u306E PMM "
                        L"\u3068\u3057\u3066\u66F8\u304D\u51FA\u3059",
                        L"Write the shown scene as a project"),
                   &project) &&
        !scenes::Export(app, project.c_str()))
        Tell(app,
             Text(app,
                  L"PMM \u3092\u66F8\u304D\u51FA\u305B\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
                  L"The project could not be written."));
}

void AskSceneName(MMDApp* app) {
    std::vector<FormField> fields(1);
    fields[0].label = Text(app, L"\u30B7\u30FC\u30F3\u540D", L"Scene name");
    fields[0].text = scenes::Name(scenes::Current());
    if (AskForm(Main(app),
                Text(app, L"\u30B7\u30FC\u30F3\u540D\u306E\u5909\u66F4", L"Rename the scene"),
                &fields, app->EnglishUI() != 0))
        scenes::Rename(app, scenes::Current(), fields[0].text);
}

void DeleteScene(MMDApp* app) {
    const std::wstring question =
        Text(app, L"\u8868\u793A\u4E2D\u306E\u30B7\u30FC\u30F3\u300C",
             L"Delete the shown scene \"") +
        scenes::Name(scenes::Current()) +
        Text(app,
             L"\u300D\u306E\u30AD\u30FC\u3092\u524A\u9664\u3057\u307E\u3059\u3002\u5143\u306B\u623B"
             L"\u305B\u307E\u305B\u3093\u3002",
             L"\" with all its keys? This cannot be undone.");
    if (MessageBoxW(Main(app), question.c_str(),
                    Text(app, L"\u30B7\u30FC\u30F3\u306E\u524A\u9664", L"Delete the scene"),
                    MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK)
        scenes::Remove(app, scenes::Current());
}

void AskVideoOffset(MMDApp* app) {
    std::vector<FormField> fields(2);
    fields[0].kind = FormField::Kind::Note;
    fields[0].label =
        Text(app,
             L"\u6B63\u306E\u6570\u3067\u9045\u304F\u3001\u8CA0\u306E\u6570\u3067\u65E9\u304F\u59CB"
             L"\u307E\u308A\u307E\u3059\u3002\n\u59CB\u307E\u308B\u524D\u306F\u3001\u52D5\u753B"
             L"\u306E\u6700\u521D\u306E\u753B\u50CF\u3092\u8868\u793A\u3057\u307E\u3059\u3002",
             L"Positive: starts later, negative: earlier.\nBefore it starts its first picture is "
             L"shown.");
    fields[1].label =
        Text(app, L"\u305A\u3089\u3059\u30D5\u30EC\u30FC\u30E0\u6570", L"Frames to move");
    fields[1].text = std::to_wstring(scenes::g_videoOffset);
    if (!AskForm(Main(app),
                 Text(app,
                      L"\u80CC\u666F\u52D5\u753B\u306E\u958B\u59CB\u4F4D\u7F6E\u3092\u8ABF\u6574",
                      L"Move the start of the background video"),
                 &fields, app->EnglishUI() != 0))
        return;
    const int offset = _wtoi(fields[1].text.c_str());
    if (offset < -scenes::kMaxVideoOffset || offset > scenes::kMaxVideoOffset) {
        Tell(app, Text(app, L"\u6570\u304C\u5927\u304D\u3059\u304E\u307E\u3059\u3002",
                       L"The number is too large."));
        return;
    }
    if (offset == scenes::g_videoOffset)
        return;
    scenes::g_videoOffset = offset;
    AviBgOverlayRefresh(app);
    app->SceneModified() = 1;
    app->state.messageSeen = 1; // draw a frame
    InvalidateRect(Main(app), nullptr, FALSE);
}

void AskSettings(MMDApp* app) {
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring ini(path, length < MAX_PATH ? length : 0);
    ini = ini.substr(0, ini.find_last_of(L'\\') + 1) + L"Data\\Renderer.ini";
    struct Setting {
        const wchar_t *section, *key;
        int preset, low, high; // high 1: a check box
        const wchar_t *japanese, *english;
    };
    static const Setting settings[] = {
        {L"Edit", L"ModelUndoSteps", 60, 30, 1000,
         L"\u5143\u306B\u623B\u3059\u56DE\u6570\uFF1A\u30E2\u30C7\u30EB", L"Undo steps: models"},
        {L"Edit", L"CameraUndoSteps", 60, 1, 1000,
         L"\u5143\u306B\u623B\u3059\u56DE\u6570\uFF1A\u30AB\u30E1\u30E9\u306A\u3069",
         L"Undo steps: camera and so on"},
        {L"Edit", L"CameraUndo", 1, 0, 1,
         L"\u30AB\u30E1\u30E9\u3092\u5143\u306B\u623B\u305B\u308B\u3088\u3046\u306B\u3059\u308B",
         L"Undo for the camera"},
        {L"Edit", L"SceneUndo", 1, 0, 1,
         L"\u7167\u660E\u3001\u5F71\u3001\u91CD\u529B\u3001\u30A2\u30AF\u30BB\u30B5\u30EA\u3092"
         L"\u5143\u306B\u623B\u305B\u308B\u3088\u3046\u306B\u3059\u308B",
         L"Undo for light, shadow, gravity and accessories"},
        {L"Edit", L"MorphUndo", 1, 0, 1,
         L"\u8868\u60C5\u3092\u5143\u306B\u623B\u305B\u308B\u3088\u3046\u306B\u3059\u308B",
         L"Undo for morphs"},
        {L"Edit", L"PlaybackSpeedKeepPitch", 1, 0, 1,
         L"\u518D\u751F\u901F\u5EA6\u3092\u5909\u3048\u3066\u3082\u97F3\u306E\u9AD8\u3055\u3092"
         L"\u4FDD\u3064",
         L"Keep the pitch at other playback speeds"},
        {L"Video", L"Mp4Mbps", 0, 0, 1000, L"MP4 \u306E\u30D3\u30C3\u30C8\u30EC\u30FC\u30C8 (Mbps)",
         L"Bit rate of MP4 (Mbps)"},
    };
    std::vector<FormField> fields;
    for (const Setting& s : settings) {
        FormField field;
        const int value =
            static_cast<int>(GetPrivateProfileIntW(s.section, s.key, s.preset, ini.c_str()));
        field.label = Text(app, s.japanese, s.english);
        if (s.high == 1) {
            field.kind = FormField::Kind::Check;
            field.choice = value != 0;
        } else {
            field.text = std::to_wstring(value);
        }
        fields.push_back(field);
    }
    FormField note;
    note.kind = FormField::Kind::Note;
    note.label = Text(
        app,
        L"\u30E2\u30C7\u30EB\u306E\u56DE\u6570\u306F 30\uFF5E1000 "
        L"\u3067\u3001\u6B21\u306B\u8D77\u52D5\u3057\u305F\u3068\u304D\u304B\u3089\u5909\u308F"
        L"\u308A\u307E\u3059\u3002\n\u30D3\u30C3\u30C8\u30EC\u30FC\u30C8\u306E 0 "
        L"\u306F\u81EA\u52D5\u3067\u3059\u3002",
        L"The steps of models (30 to 1000) change with the next start.\nBit rate 0: automatic.");
    fields.push_back(note);
    while (
        AskForm(Main(app),
                Text(app, L"\u62E1\u5F35\u6A5F\u80FD\u306E\u8A2D\u5B9A", L"Settings of the extras"),
                &fields, app->EnglishUI() != 0)) {
        const Setting* wrong = nullptr;
        std::vector<int> values;
        for (std::size_t i = 0; i < std::size(settings); ++i) {
            const Setting& s = settings[i];
            wchar_t* end = nullptr;
            const long value =
                s.high == 1 ? fields[i].choice : std::wcstol(fields[i].text.c_str(), &end, 10);
            if (s.high != 1 &&
                (end == fields[i].text.c_str() || *end != L'\0' || value < s.low ||
                 value > s.high) &&
                wrong == nullptr)
                wrong = &s;
            values.push_back(static_cast<int>(value));
        }
        if (wrong != nullptr) {
            Tell(app, std::wstring(Text(app, wrong->japanese, wrong->english)) + L": " +
                          std::to_wstring(wrong->low) + L" - " + std::to_wstring(wrong->high));
            continue;
        }
        CreateDirectoryW(ini.substr(0, ini.find_last_of(L'\\')).c_str(), nullptr);
        bool good = true;
        for (std::size_t i = 0; i < std::size(settings); ++i)
            good = WritePrivateProfileStringW(settings[i].section, settings[i].key,
                                              std::to_wstring(values[i]).c_str(),
                                              ini.c_str()) != FALSE &&
                   good;
        if (!good)
            Tell(app,
                 Text(app,
                      L"Data\\Renderer.ini "
                      L"\u306B\u66F8\u304D\u8FBC\u3081\u307E\u305B\u3093\u3067\u3057\u305F\u3002",
                      L"Data\\Renderer.ini could not be written."));
        ReadEditHistorySettings(false);
        return;
    }
}

// The menu items with a key show it.
void ShowShortcuts() {
    static const struct {
        unsigned id;
        Shortcut shortcut;
    } items[] = {{kSpeedFirst + 3, Shortcut::NormalSpeed}, {kRename, Shortcut::Rename},
                 {kDuplicate, Shortcut::Duplicate},        {kCorrectKeys, Shortcut::CorrectKeys},
                 {kSurfacePaste, Shortcut::SurfacePaste},  {kExportScenes, Shortcut::ExportScenes},
                 {kSceneNew, Shortcut::NewScene},          {kSceneCopy, Shortcut::CopyScene}};
    for (const auto& item : items) {
        HMENU menu = item.id == kSceneNew || item.id == kSceneCopy ? g_sceneMenu : g_menu;
        wchar_t text[256] = {};
        if (GetMenuStringW(menu, item.id, text, 256, MF_BYCOMMAND) == 0)
            continue;
        std::wstring label = text;
        label = label.substr(0, label.find(L'\t'));
        if (const std::wstring key = ShortcutText(item.shortcut); !key.empty())
            label += L"\t" + key;
        if (label == text)
            continue;
        const UINT state = GetMenuState(menu, item.id, MF_BYCOMMAND);
        ModifyMenuW(menu, item.id, MF_BYCOMMAND | MF_STRING | (state & (MF_CHECKED | MF_GRAYED)),
                    item.id, label.c_str());
    }
}

// "scene 1 | scene 2 | +" to the right of this menu in the menu bar.
void ShowSceneButtons(MMDApp* app) {
    static std::vector<std::wstring> shown;
    std::vector<std::wstring> wanted;
    for (int i = 0; i < scenes::Count(); ++i)
        wanted.push_back((i == scenes::Current() ? L"\u25CF" : L"") + scenes::Name(i));
    HMENU bar = GetMenu(Main(app));
    if (bar == nullptr || g_sceneMenu == nullptr || shown == wanted)
        return;
    int at = 0;
    while (at < GetMenuItemCount(bar) && GetSubMenu(bar, at) != g_menu)
        ++at;
    if (at == GetMenuItemCount(bar))
        return;
    ++at;
    for (int count = GetMenuItemCount(bar) - 1; count >= at; --count) {
        const UINT id = GetMenuItemID(bar, count);
        if (id >= kSceneFirst && id <= kSceneLast)
            RemoveMenu(bar, static_cast<UINT>(count), MF_BYPOSITION);
    }
    for (int i = 0; i < static_cast<int>(wanted.size()) && i < kSceneButtons; ++i) {
        std::wstring label;
        for (const wchar_t c : wanted[static_cast<std::size_t>(i)])
            label += c == L'&' ? std::wstring(L"&&") : std::wstring(1, c);
        InsertMenuW(bar, static_cast<UINT>(at + i), MF_BYPOSITION | MF_STRING,
                    kSceneFirst + static_cast<unsigned>(i), label.c_str());
    }
    shown = wanted;
    DrawMenuBar(Main(app));
}

} // namespace

void InstallExtrasMenu(HWND main, bool english) {
    HMENU bar = GetMenu(main);
    if (bar == nullptr || g_menu != nullptr)
        return;
    const auto text = [&](const wchar_t* japanese, const wchar_t* englishText) {
        return english ? englishText : japanese;
    };
    g_menu = CreatePopupMenu();
    HMENU speed = CreatePopupMenu();
    const wchar_t* const names[] = {L"0.25", L"0.5", L"0.75", L"1", L"1.25", L"1.5", L"2"};
    for (unsigned i = 0; i < 7; ++i)
        AppendMenuW(speed, MF_STRING, kSpeedFirst + i,
                    (std::wstring(names[i]) + (english ? L"x" : L"\u500D")).c_str());
    AppendMenuW(g_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(speed),
                text(L"\u518D\u751F\u901F\u5EA6(&S)", L"Playback speed(&S)"));
    AppendMenuW(g_menu, MF_STRING, kWaveShift,
                text(L"WAV \u306E\u958B\u59CB\u4F4D\u7F6E\u3092\u8ABF\u6574(&W)...",
                     L"Move the start of the WAV(&W)..."));
    AppendMenuW(g_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(
        g_menu, MF_STRING, kRename,
        text(L"\u30E2\u30C7\u30EB\u540D\u3092\u5909\u66F4(&N)...", L"Rename the model(&N)..."));
    AppendMenuW(g_menu, MF_STRING, kDuplicate,
                text(L"\u30E2\u30C7\u30EB\u3092\u8907\u88FD(&D)", L"Duplicate the model(&D)"));
    AppendMenuW(g_menu, MF_STRING, kReplaceModel,
                text(L"\u30E2\u30C7\u30EB\u3092\u5DEE\u3057\u66FF\u3048\u3066\u65B0\u3057\u3044 "
                     L"PMM \u3092\u66F8\u304D\u51FA\u3059(&R)...",
                     L"Write a new project with another model(&R)..."));
    AppendMenuW(g_menu, MF_STRING, kMigrateParent,
                text(L"\u5225\u30E2\u30C7\u30EB\u3078\u5916\u90E8\u89AA\u3092\u79FB\u884C(&P)...",
                     L"Move the external parent to another model(&P)..."));
    AppendMenuW(g_menu, MF_STRING, kUndoMigration,
                text(L"\u5916\u90E8\u89AA\u306E\u79FB\u884C\u3092\u5143\u306B\u623B\u3059",
                     L"Undo moving the external parent"));
    AppendMenuW(g_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(
        g_menu, MF_STRING, kCorrectKeys,
        text(L"\u753B\u9762\u64CD\u4F5C\u3067\u9078\u629E\u30AD\u30FC\u3092\u88DC\u6B63(&K)...",
             L"Correct the selected keys on screen(&K)..."));
    AppendMenuW(g_menu, MF_STRING, kSurfacePaste,
                text(L"\u30DC\u30FC\u30F3\u3092\u8868\u9762\u306B\u8CBC\u308A\u4ED8\u3051(&B)...",
                     L"Paste a bone onto a surface(&B)..."));
    AppendMenuW(
        g_menu, MF_STRING, kVideoOffset,
        text(L"\u80CC\u666F\u52D5\u753B\u306E\u958B\u59CB\u4F4D\u7F6E\u3092\u8ABF\u6574(&V)...",
             L"Move the start of the background video(&V)..."));
    HMENU scene = CreatePopupMenu();
    AppendMenuW(scene, MF_STRING, kSceneRename,
                text(L"\u540D\u524D\u3092\u5909\u66F4(&N)...", L"Rename(&N)..."));
    AppendMenuW(scene, MF_STRING, kSceneExport,
                text(L"\u5358\u72EC\u306E PMM \u3068\u3057\u3066\u66F8\u304D\u51FA\u3059(&E)...",
                     L"Write as a project of its own(&E)..."));
    AppendMenuW(scene, MF_STRING, kSceneDelete, text(L"\u524A\u9664(&D)...", L"Delete(&D)..."));
    AppendMenuW(g_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(scene),
                text(L"\u8868\u793A\u4E2D\u306E\u30B7\u30FC\u30F3(&C)", L"The shown scene(&C)"));
    AppendMenuW(g_menu, MF_STRING, kExportScenes,
                text(L"\u5168\u30B7\u30FC\u30F3\u3092\u9806\u306B\u51FA\u529B(&A)...",
                     L"Write all scenes(&A)..."));
    AppendMenuW(g_menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(g_menu, MF_STRING, kSettings,
                text(L"\u62E1\u5F35\u6A5F\u80FD\u306E\u8A2D\u5B9A(&O)...", L"Settings(&O)..."));
    AppendMenuW(g_menu, MF_STRING, kShortcuts,
                text(L"\u30B7\u30E7\u30FC\u30C8\u30AB\u30C3\u30C8\u30AD\u30FC(&Y)...",
                     L"Shortcut keys(&Y)..."));
    int at = GetMenuItemCount(bar); // in front of the plug-in and MMEffect menus, which come later
    InsertMenuW(bar, static_cast<UINT>(at), MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(g_menu), text(L"\u62E1\u5F35(&X)", L"Extras(&X)"));
    g_sceneMenu = CreatePopupMenu();
    AppendMenuW(g_sceneMenu, MF_STRING, kSceneNew,
                text(L"\u65B0\u3057\u3044\u30B7\u30FC\u30F3\uFF080 "
                     L"\u30D5\u30EC\u30FC\u30E0\u76EE\u306E\u307F\uFF09(&N)",
                     L"New scene with the keys at frame 0(&N)"));
    AppendMenuW(g_sceneMenu, MF_STRING, kSceneCopy,
                text(L"\u8868\u793A\u4E2D\u306E\u30B7\u30FC\u30F3\u3092\u8907\u88FD(&C)",
                     L"Copy of the shown scene(&C)"));
    InsertMenuW(bar, static_cast<UINT>(at + 1), MF_BYPOSITION | MF_POPUP,
                reinterpret_cast<UINT_PTR>(g_sceneMenu), L"\uFF0B");
    ShowShortcuts();
    DrawMenuBar(main);
}

void UpdateExtrasMenu(MMDApp* app) {
    if (g_menu == nullptr)
        return;
    for (unsigned i = 0; i < 7; ++i)
        CheckMenuItem(g_menu, kSpeedFirst + i,
                      kSpeeds[i] == PlaybackSpeed() ? MF_CHECKED : MF_UNCHECKED);
    const bool still = app->PlaybackActive() == 0;
    const bool model = still && EditedModel(app) >= 0;
    const auto enable = [&](unsigned id, bool on) {
        EnableMenuItem(g_menu, id, on ? MF_ENABLED : MF_GRAYED);
    };
    enable(kWaveShift, still && app->WaveEnabled() != 0);
    for (const unsigned id :
         {kRename, kDuplicate, kMigrateParent, kUndoMigration, kSurfacePaste, kReplaceModel})
        enable(id, model);
    for (const unsigned id : {kSceneRename, kSceneExport, kSceneDelete})
        enable(id, still && scenes::Count() > 1);
    for (const unsigned id : {kSceneNew, kSceneCopy})
        EnableMenuItem(g_sceneMenu, id, still ? MF_ENABLED : MF_GRAYED);
    enable(kCorrectKeys, still);
    enable(kExportScenes, still && scenes::Count() > 1);
    enable(kVideoOffset, still && app->AviBackgroundEnabled() != 0);
}

bool HandleExtrasCommand(MMDApp* app, unsigned id) {
    if (id < kExtrasMenuFirst || id > kExtrasMenuLast)
        return false;
    if (id <= kSpeedLast) {
        SetPlaybackSpeed(app, kSpeeds[id - kSpeedFirst]);
        return true;
    }
    if (id == kSlower || id == kFaster) {
        StepPlaybackSpeed(app, id == kSlower ? -1 : 1);
        return true;
    }
    if (app->PlaybackActive() != 0 || app->RecordingWindow() != nullptr || scene_export::Running())
        return true;
    switch (id) {
    case kPreviousScene:
    case kNextScene:
        if (scenes::Count() > 1)
            scenes::Show(app, (scenes::Current() + (id == kNextScene ? 1 : scenes::Count() - 1)) %
                                  scenes::Count());
        break;
    case kExportScenes:
        scene_export::Ask(app);
        break;
    case kVideoOffset:
        if (app->AviBackgroundEnabled() != 0)
            AskVideoOffset(app);
        break;
    case kSettings:
        AskSettings(app);
        break;
    case kShortcuts:
        AskShortcuts(app);
        ShowShortcuts();
        break;
    case kWaveShift:
        ShiftWaveFile(app);
        break;
    case kRename:
        AskNewName(app);
        break;
    case kDuplicate:
        if (EditedModel(app) >= 0)
            DuplicateModel(app, EditedModel(app));
        break;
    case kMigrateParent:
        AskNewParent(app);
        break;
    case kUndoMigration:
        if (!UndoParentMigration(app))
            Tell(app, Text(app,
                           L"\u5143\u306B\u623B\u305B\u308B\u79FB\u884C\u306F\u3042\u308A\u307E"
                           L"\u305B\u3093\u3002",
                           L"There is nothing to undo."));
        break;
    case kCorrectKeys:
        ShowKeyCorrection(app);
        break;
    case kSurfacePaste:
        ShowSurfacePaste(app);
        break;
    case kReplaceModel:
        ReplaceModel(app);
        break;
    case kSceneNew:
    case kSceneCopy:
        scenes::Add(app, id == kSceneCopy);
        break;
    case kSceneRename:
        if (scenes::Count() > 1)
            AskSceneName(app);
        break;
    case kSceneExport:
        ExportShownScene(app);
        break;
    case kSceneDelete:
        if (scenes::Count() > 1)
            DeleteScene(app);
        break;
    default:
        if (id >= kSceneFirst && id <= kSceneLast)
            scenes::Show(app, static_cast<int>(id - kSceneFirst));
        break;
    }
    return true;
}

bool HandleExtrasKey(MMDApp* app, const MSG& message) {
    if (EditToolsClick(app, message))
        return true;
    if (app == nullptr || LoadGuard::Active() ||
        (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN))
        return false;
    // Not in the windows of effects and plug-ins, which come through here as well.
    const HWND root = GetAncestor(message.hwnd, GA_ROOT);
    if (root != Main(app) && root != app->FloatingWindow())
        return false;
    if (message.message == WM_KEYDOWN && message.wParam >= '1' && message.wParam <= '9' &&
        SceneNumberKeys() && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) < 0) {
        const int scene = static_cast<int>(message.wParam - '1');
        if (scenes::Count() > 1 && scene < scenes::Count())
            HandleExtrasCommand(app, kSceneFirst + static_cast<unsigned>(scene));
        return true;
    }
    static const unsigned commands[] = {kSlower,    kFaster,      kSpeedFirst + 3, kPreviousScene,
                                        kNextScene, kSceneNew,    kSceneCopy,      kRename,
                                        kDuplicate, kCorrectKeys, kSurfacePaste,   kExportScenes};
    static_assert(std::size(commands) == static_cast<std::size_t>(Shortcut::Count));
    const Shortcut shortcut = ShortcutFor(message);
    if (shortcut == Shortcut::Count)
        return false;
    HandleExtrasCommand(app, commands[static_cast<std::size_t>(shortcut)]);
    return true;
}

void ExtrasTick(MMDApp* app) {
    if (app == nullptr || LoadGuard::Active())
        return;
    TimelineViewTick(app);
    PlaybackSpeedTick(app);
    scenes::PlaybackEnded(app);
    scene_export::Tick(app);
    ShowSceneButtons(app);
}

} // namespace mikudancestudio

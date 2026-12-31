// Extension: see scene_export.hpp.
#include <Windows.h>

#include <algorithm>
#include <cwchar>
#include <set>
#include <string>
#include <vector>

#include "mikudancestudio/media_export.hpp"
#include "mikudancestudio/menu_commands.h"
#include "mikudancestudio/mmd_app.hpp"
#include "mikudancestudio/scene_export.hpp"
#include "mikudancestudio/scenes.hpp"
#include "mikudancestudio/simple_form.hpp"

namespace mikudancestudio {
void StartAviRecordWindow(MMDApp* app); // avi_record_start.cpp

namespace scene_export {
namespace {

struct Batch {
    bool asked = false, running = false, completed = false;
    bool wholeScenes = true; // each up to its last key
    std::vector<std::wstring> paths;
    std::wstring original; // what the output dialog had set
    int next = 0, shownBefore = 0;
    int start = 0, end = 0;
};
Batch g_batch;

HWND Main(MMDApp* app) { return static_cast<HWND>(app->Hwnd()); }

void Tell(MMDApp* app, const std::wstring& text, UINT icon = MB_ICONINFORMATION) {
    MessageBoxW(Main(app), text.c_str(), app->EnglishUI() != 0 ? L"Extras" : L"\u62E1\u5F35",
                MB_OK | icon);
}

// "movie.mp4" -> "movie_<scene>.mp4"
std::vector<std::wstring> PathsFor(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        dot = path.size();
    std::vector<std::wstring> paths;
    std::set<std::wstring> used;
    for (int i = 0; i < scenes::Count(); ++i) {
        std::wstring name = scenes::Name(i);
        for (wchar_t& c : name)
            if (c < 32 || std::wcschr(L"\\/:*?\"<>|", c) != nullptr)
                c = L'_';
        std::wstring lower = name;
        CharLowerW(lower.data());
        if (!used.insert(lower).second)
            name += L"_" + std::to_wstring(i + 1);
        paths.push_back(path.substr(0, dot) + L"_" + name + path.substr(dot));
    }
    return paths;
}

bool Exists(const std::wstring& path) {
    const std::wstring file =
        IsImageSequence(CurrentExportKind()) ? SequenceFileName(path.c_str(), 0) : path;
    return GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void Finish(MMDApp* app, const std::wstring& text, UINT icon) {
    scenes::g_followSwitchModel = true;
    wcscpy_s(app->AviOutputPath(), 0x100, g_batch.original.c_str());
    app->AviRecordStartFrame() = g_batch.start;
    app->AviRecordEndFrame() = g_batch.end;
    const int shown = g_batch.shownBefore;
    g_batch = Batch();
    if (shown < scenes::Count() && shown != scenes::Current())
        scenes::Show(app, shown);
    Tell(app, text, icon);
}

void StartNext(MMDApp* app) {
    const bool english = app->EnglishUI() != 0;
    const int count = static_cast<int>(g_batch.paths.size());
    if (g_batch.next >= count || count != scenes::Count()) {
        Finish(app,
               std::to_wstring(g_batch.next) +
                   (english ? L" scenes were written."
                            : L" \u500B\u306E\u30B7\u30FC\u30F3\u3092\u66F8\u304D\u51FA\u3057\u307E"
                              L"\u3057\u305F\u3002"),
               MB_ICONINFORMATION);
        return;
    }
    const int scene = g_batch.next++;
    if (scene != scenes::Current())
        scenes::Show(app, scene);
    wcscpy_s(app->AviOutputPath(), 0x100, g_batch.paths[scene].c_str());
    app->AviRecordStartFrame() = g_batch.start;
    app->AviRecordEndFrame() =
        g_batch.wholeScenes
            ? (std::max)(g_batch.start, static_cast<int>(app->LastRegisteredFrame()))
            : g_batch.end;
    g_batch.completed = false;
    StartAviRecordWindow(app);
}

} // namespace

bool Running() { return g_batch.running; }

void Ask(MMDApp* app) {
    if (g_batch.running || scenes::Count() < 2)
        return;
    const bool english = app->EnglishUI() != 0;
    std::vector<FormField> fields(2);
    fields[0].kind = FormField::Kind::Note;
    fields[0].label =
        english ? L"Every scene becomes a file of its own: <name>_<scene>.\nThe next two windows "
                  L"are the usual ones of the video output."
                : L"\u30B7\u30FC\u30F3\u3054\u3068\u306B\u300C\u30D5\u30A1\u30A4\u30EB\u540D_"
                  L"\u30B7\u30FC\u30F3\u540D\u300D\u3067\u66F8\u304D\u51FA\u3057\u307E\u3059\u3002"
                  L"\n\u6B21\u306B\u3001\u901A\u5E38\u306E\u52D5\u753B\u51FA\u529B\u3068\u540C"
                  L"\u3058 2 \u3064\u306E\u753B\u9762\u304C\u958B\u304D\u307E\u3059\u3002";
    fields[1].kind = FormField::Kind::List;
    fields[1].label = english ? L"Length" : L"\u9577\u3055";
    fields[1].items = {
        english ? L"Each scene up to its last key"
                : L"\u30B7\u30FC\u30F3\u3054\u3068\u306B\u6700\u5F8C\u306E\u30AD\u30FC\u307E\u3067",
        english ? L"The frames of the output window"
                : L"\u51FA\u529B\u306E\u753B\u9762\u3067\u6307\u5B9A\u3057\u305F\u7BC4\u56F2"};
    if (!AskForm(Main(app),
                 english ? L"Write all scenes"
                         : L"\u5168\u30B7\u30FC\u30F3\u3092\u9806\u306B\u51FA\u529B",
                 &fields, english))
        return;
    g_batch = Batch();
    g_batch.asked = true;
    g_batch.wholeScenes = fields[1].choice == 0;
    SendMessageW(Main(app), WM_COMMAND, MDS_CMD_RENDER_VIDEO, 0);
    g_batch.asked = false; // cancelled, when it is not running now
}

bool TakeOver(MMDApp* app) {
    if (!g_batch.asked)
        return false;
    g_batch.asked = false;
    const bool english = app->EnglishUI() != 0;
    app->AviStereoOutput() = 0;
    g_batch.original = app->AviOutputPath();
    g_batch.paths = PathsFor(g_batch.original);
    bool overwrites = false;
    for (const std::wstring& path : g_batch.paths) {
        if (path.size() > 240) { // image sequences add a number
            Tell(app,
                 english ? L"The path is too long."
                         : L"\u30D1\u30B9\u304C\u9577\u3059\u304E\u307E\u3059\u3002",
                 MB_ICONWARNING);
            return true;
        }
        overwrites = overwrites || Exists(path);
    }
    if (overwrites &&
        MessageBoxW(
            Main(app),
            english ? L"Files with these names already exist. Overwrite them?"
                    : L"\u540C\u3058\u540D\u524D\u306E\u30D5\u30A1\u30A4\u30EB\u304C\u3042\u308A"
                      L"\u307E\u3059\u3002\u4E0A\u66F8\u304D\u3057\u307E\u3059\u304B\uFF1F",
            L"MikuDanceStudio", MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
        return true;
    g_batch.start = app->AviRecordStartFrame();
    g_batch.end = app->AviRecordEndFrame();
    g_batch.shownBefore = scenes::Current();
    g_batch.running = true;
    scenes::g_followSwitchModel = false;
    StartNext(app);
    return true;
}

void NoteCompleted() { g_batch.completed = true; }

void Tick(MMDApp* app) {
    if (!g_batch.running || app->RecordingWindow() != nullptr || app->PlaybackActive() != 0)
        return;
    if (g_batch.completed) {
        StartNext(app);
        return;
    }
    const bool english = app->EnglishUI() != 0;
    Finish(app,
           english
               ? L"The output was stopped. Written completely: " + std::to_wstring(g_batch.next - 1)
               : L"\u51FA\u529B\u3092\u4E2D\u6B62\u3057\u307E\u3057\u305F\u3002\u6700\u5F8C\u307E"
                 L"\u3067\u66F8\u304D\u51FA\u3057\u305F\u30B7\u30FC\u30F3\uFF1A" +
                     std::to_wstring(g_batch.next - 1),
           MB_ICONWARNING);
}

} // namespace scene_export
} // namespace mikudancestudio

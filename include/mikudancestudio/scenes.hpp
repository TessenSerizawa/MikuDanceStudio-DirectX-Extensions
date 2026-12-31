// Extension: several scenes (sets of keys) in one project.  The keys of the shown
// scene are in the usual tables, those of the others here.  The .pmm holds scene 1,
// the others go into "<project>.pmm.scenes" beside it.
#pragma once

#include <memory>
#include <string>

namespace mikudancestudio {
class MMDApp;

namespace scenes {

int Count(); // 1 without further scenes
int Current();
std::wstring Name(int scene);

bool Add(MMDApp* app, bool copyKeys); // and shows it
bool Show(MMDApp* app, int scene);
void Rename(MMDApp* app, int scene, const std::wstring& name);
bool Remove(MMDApp* app, int scene);
void Forget(); // another project

// A project file is being written: scene 1 is in the tables meanwhile.
class SaveScope {
public:
    explicit SaveScope(MMDApp* app);
    ~SaveScope();
    SaveScope(const SaveScope&) = delete;
    SaveScope& operator=(const SaveScope&) = delete;
    // The file beside `project`; without further scenes it is removed.
    bool WriteBeside(const wchar_t* project) const;

private:
    MMDApp* app_;
    int shown_;
};
void ReadBeside(MMDApp* app, const wchar_t* project); // after loading

// The shown scene as a project of its own.
bool Export(MMDApp* app, const wchar_t* project);
// A new project with another file for one model.  The open project stays as it is.
// Empty on success, otherwise what went wrong.
std::wstring ExportWithModel(MMDApp* app, int slot, const wchar_t* model, const wchar_t* project);

// While playing or recording: the scene a switch model asks for (its morphs
// "シーン2", "シーン3", ... at 0.5 or more; its keys belong to all scenes).
void PlaybackTick(MMDApp* app, float seconds);
void PlaybackEnded(MMDApp* app);
inline bool g_followSwitchModel = true;

// The background video starts this many frames later (earlier when negative).  Kept
// in the file of the scenes as well: a .pmm has no place for it.
inline int g_videoOffset = 0;
constexpr int kMaxVideoOffset = 100000;

} // namespace scenes
} // namespace mikudancestudio

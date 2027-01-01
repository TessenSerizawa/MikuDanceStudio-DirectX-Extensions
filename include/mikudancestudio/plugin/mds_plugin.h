/* ===========================================================================
 * MikuDanceStudio plug-in API  (docs/PLUGINS.md)
 *
 * A plug-in is a DLL in the "plugins" folder beside the program (EXE)
 * (plugins\name.dll or plugins\name\name.dll) of the same architecture as the
 * application, exporting one function:
 *
 *     MDS_PLUGIN_EXPORT int MDS_CALL MdsPluginMain(const MdsHost* host, MdsPlugin* plugin);
 *
 * It fills `plugin` and returns 1, or returns 0 to refuse to run.  This header
 * is all a plug-in needs; it is plain C and pulls in no other headers.
 *
 * Rules
 *   - Every callback runs on the application's main thread.  Call the host
 *     functions from that thread too; only post() and log() may be called
 *     from others.
 *   - Strings are UTF-16.  The host copies everything it is given.
 *   - Functions return a value >= 0 on success and MDS_E_* on failure.
 *   - `host` stays valid until unload() returns.  Stop your threads there.
 *   - The structures only grow at the end; MDS_PLUGIN_API counts up with them.
 *     Check MdsHost::api before using what a later version added.
 * =========================================================================== */
#ifndef MIKUDANCESTUDIO_MDS_PLUGIN_H
#define MIKUDANCESTUDIO_MDS_PLUGIN_H

#include <stdint.h>
#include <wchar.h>

#define MDS_PLUGIN_API 2
#define MDS_CALL __cdecl

#ifdef __cplusplus
#define MDS_PLUGIN_EXPORT extern "C" __declspec(dllexport)
extern "C" {
#else
#define MDS_PLUGIN_EXPORT __declspec(dllexport)
#endif

/* ---- results ------------------------------------------------------------ */
#define MDS_OK 0
#define MDS_E_ARGUMENT (-1) /* null pointer, bad index, non-finite number ... */
#define MDS_E_NOT_FOUND (-2) /* no such model, bone, morph or command */
#define MDS_E_BUSY (-3)      /* playing or recording: try again later */
#define MDS_E_THREAD (-4)    /* not on the main thread */
#define MDS_E_FULL (-5)      /* no room for that many keys: nothing was changed */
#define MDS_E_UNSAVED (-6)   /* the project has changes that would be lost */
#define MDS_E_FAILED (-7)    /* the file could not be used */

/* ---- drawing ------------------------------------------------------------ */
typedef struct MdsRender {
    uint32_t size;
    /* IDirect3DDevice9*, whichever renderer is in use (DX11 / DX12 emulate
     * it).  Inside BeginScene / EndScene; all states are restored afterwards,
     * the render target must be left as it is. */
    void* device;
    int32_t left, top, right, bottom; /* the picture within the render target */
    int32_t recording;                /* 1: this frame goes into a video / image file */
} MdsRender;

/* ---- events (MdsPlugin::event) ------------------------------------------ */
#define MDS_EVENT_FRAME_CHANGED 1    /* value: the current frame */
#define MDS_EVENT_PLAYBACK 2         /* value: 1 started, 0 stopped */
#define MDS_EVENT_MODELS_CHANGED 3   /* a model was loaded or removed */
#define MDS_EVENT_MODEL_SELECTED 4   /* value: model slot, -1 in camera mode */
#define MDS_EVENT_LANGUAGE_CHANGED 5 /* value: 1 English, 0 Japanese */

/* ---- what the plug-in fills in ------------------------------------------ */
typedef struct MdsPlugin {
    uint32_t size; /* set by the host */
    uint32_t api;  /* set to MDS_PLUGIN_API */
    const wchar_t* name; /* required */
    const wchar_t* version;
    const wchar_t* author;
    const wchar_t* description;
    void* user; /* passed to every callback */
    /* Callbacks; leave the ones you do not need null. */
    void(MDS_CALL* unload)(void* user);
    void(MDS_CALL* command)(void* user, int32_t command);     /* a menu item was chosen */
    void(MDS_CALL* idle)(void* user, float seconds);          /* once per drawn frame */
    void(MDS_CALL* render)(void* user, const MdsRender* info); /* over the finished picture */
    void(MDS_CALL* event)(void* user, int32_t event, int32_t value);
    /* Around IDirect3DDevice9::Reset: release / recreate D3DPOOL_DEFAULT
     * resources.  device_lost() is also called before unload(). */
    void(MDS_CALL* device_lost)(void* user);
    void(MDS_CALL* device_reset)(void* user, void* device);
} MdsPlugin;

/* ---- scene data --------------------------------------------------------- */
typedef struct MdsModelInfo {
    uint32_t size; /* set before the call */
    int32_t slot;
    wchar_t name[64], name_en[64];
    wchar_t path[260];
    int32_t bone_count, morph_count;
    int32_t last_frame;    /* the last registered key */
    int32_t visible;
    int32_t selected_bone; /* -1: none */
} MdsModelInfo;

typedef struct MdsBoneInfo {
    uint32_t size; /* set before the call */
    wchar_t name[64], name_en[64];
    int32_t parent;    /* -1: none */
    float position[3]; /* in the model, without any pose */
    int32_t can_move;  /* 0: rotates only */
    int32_t can_key;   /* 0: display-only tip */
    int32_t selected;
} MdsBoneInfo;

typedef struct MdsMorphInfo {
    uint32_t size; /* set before the call */
    wchar_t name[64], name_en[64];
    int32_t panel; /* 1 brow, 2 eye, 3 lip, 4 other, 0 hidden */
    float value;
} MdsMorphInfo;

/* Interpolation as in VMD files, 0..127: [0..3] x1, [4..7] y1, [8..11] x2,
 * [12..15] y2, each for X, Y, Z and rotation.  Linear is 20, 20, 107, 107. */
typedef struct MdsBoneKey {
    int32_t bone;
    int32_t frame;
    float position[3];
    float rotation[4]; /* quaternion x, y, z, w */
    uint8_t interpolation[16];
    int32_t physics_off;
    int32_t selected; /* read only: marked in the timeline */
} MdsBoneKey;

typedef struct MdsMorphKey {
    int32_t morph;
    int32_t frame;
    float value;
    int32_t selected; /* read only */
} MdsMorphKey;

/* interpolation: [0..5] x1, [6..11] y1, [12..17] x2, [18..23] y2, each for
 * X, Y, Z, rotation, distance and field of view. */
typedef struct MdsCameraKey {
    int32_t frame;
    float center[3];
    float rotation[3]; /* radians */
    float distance;    /* negative: in front of the centre */
    int32_t fov;       /* degrees */
    int32_t perspective;
    uint8_t interpolation[24];
    int32_t parent_model; /* slot, -1: none */
    int32_t parent_bone;
    int32_t selected; /* read only */
} MdsCameraKey;

/* Something an effect can be assigned to. */
#define MDS_OBJECT_MODEL 0
#define MDS_OBJECT_ACCESSORY 1

typedef struct MdsAccessoryInfo {
    uint32_t size; /* set before the call */
    int32_t slot;
    wchar_t name[104];
    wchar_t path[260];
    int32_t visible;
    int32_t material_count;
} MdsAccessoryInfo;

typedef struct MdsEffectInfo {
    uint32_t size; /* set before the call */
    int32_t loaded;    /* 1: compiled and in use.  0: none, not drawn yet, or broken */
    wchar_t path[260]; /* empty: no effect */
} MdsEffectInfo;

/* A tab of the window "effect assignment": 0 is "Main", the others are the
 * off-screen render targets of the effects in use, e.g. ObjectLuminousMap.
 * They come and go with the effects: look them up by name before each use. */
typedef struct MdsEffectTab {
    uint32_t size;       /* set before the call */
    int32_t owner;       /* MDS_OBJECT_* whose effect has the target, -1 for Main */
    int32_t owner_slot;  /* -1 for Main */
    wchar_t name[128];
    wchar_t description[260];
    wchar_t defaults[520]; /* the effect's own rules, e.g. "self=hide; *=none; " */
} MdsEffectTab;

typedef struct MdsTabEffect {
    uint32_t size; /* set before the call */
    int32_t shown;     /* the object / material is drawn into this target */
    int32_t loaded;    /* as in MdsEffectInfo */
    wchar_t path[260]; /* the effect used there, also when it is the default one; empty: none */
} MdsTabEffect;

/* A texture of an effect, e.g. one of its render targets, as of the last frame. */
typedef struct MdsTexture {
    uint32_t size; /* set before the call */
    int32_t width;
    int32_t height;
    wchar_t format[32]; /* "A16B16G16R16F" ... */
} MdsTexture;

/* What the accessory panel shows; no key frame. */
typedef struct MdsAccessoryState {
    uint32_t size; /* set before the call */
    float position[3];
    float rotation[3]; /* radians */
    float scale;       /* "Si" */
    float opacity;     /* "Tr", 0..1 */
    int32_t visible;
    int32_t shadow;
} MdsAccessoryState;

typedef struct MdsLight {
    uint32_t size; /* set before the call */
    float color[3]; /* 0..1; the panel shows 256 times this */
    float direction[3];
} MdsLight;

#define MDS_EFFECT_ASSIGN 0  /* `path`, or no effect when that is null or empty; also shows the object */
#define MDS_EFFECT_SHOW 1    /* the check box of the row */
#define MDS_EFFECT_HIDE 2
#define MDS_EFFECT_DEFAULT 3 /* drops the assignment made in this tab */

/* The view that is on screen; no key frame.  Units as in MdsCameraKey. */
typedef struct MdsView {
    uint32_t size; /* set before the call */
    float center[3];
    float rotation[3];
    float distance;
    float fov; /* degrees */
    int32_t perspective;
} MdsView;

/* ---- what the host offers ----------------------------------------------- */
typedef struct MdsHost MdsHost;
struct MdsHost {
    uint32_t size;
    uint32_t api; /* the host's MDS_PLUGIN_API */
    void* context;
    const wchar_t* app_version;
    const wchar_t* folder; /* of the plug-in DLL, with a final backslash */
    int32_t renderer;      /* 9, 11 or 12 */

    /* -- general -- */
    /* One line for Data\plugins.log.  Any thread. */
    void(MDS_CALL* log)(const MdsHost* host, const wchar_t* text);
    /* Runs task(data) on the main thread before the next frame.  Any thread.
     * Tasks still waiting at unload() are dropped. */
    int32_t(MDS_CALL* post)(const MdsHost* host, void(MDS_CALL* task)(void* data), void* data);
    /* The application's main window (HWND), e.g. as the owner of dialogs. */
    void*(MDS_CALL* window)(const MdsHost* host);
    int32_t(MDS_CALL* english)(const MdsHost* host);
    /* Adds an item to the plug-in's menu; `command` (your number) comes back
     * through MdsPlugin::command.  A null text adds a separator. */
    int32_t(MDS_CALL* add_command)(const MdsHost* host, int32_t command, const wchar_t* text);
    int32_t(MDS_CALL* set_command)(const MdsHost* host, int32_t command, int32_t is_checked,
                                   int32_t is_enabled);

    /* -- timeline -- */
    int32_t(MDS_CALL* current_frame)(const MdsHost* host);
    int32_t(MDS_CALL* set_current_frame)(const MdsHost* host, int32_t frame);
    int32_t(MDS_CALL* is_playing)(const MdsHost* host);

    /* -- models: addressed by slot, which stays the same while loaded -- */
    /* Writes up to `capacity` slots and returns how many models there are. */
    int32_t(MDS_CALL* models)(const MdsHost* host, int32_t* slots, int32_t capacity);
    int32_t(MDS_CALL* selected_model)(const MdsHost* host); /* MDS_E_NOT_FOUND in camera mode */
    int32_t(MDS_CALL* model_info)(const MdsHost* host, int32_t slot, MdsModelInfo* info);
    int32_t(MDS_CALL* bone_info)(const MdsHost* host, int32_t slot, int32_t bone, MdsBoneInfo* info);
    int32_t(MDS_CALL* morph_info)(const MdsHost* host, int32_t slot, int32_t morph, MdsMorphInfo* info);
    int32_t(MDS_CALL* find_bone)(const MdsHost* host, int32_t slot, const wchar_t* name);
    int32_t(MDS_CALL* find_morph)(const MdsHost* host, int32_t slot, const wchar_t* name);

    /* The pose on screen (relative to the parent, as in key frames), and the
     * world matrix (row vectors, translation in [12..14]). */
    int32_t(MDS_CALL* bone_pose)(const MdsHost* host, int32_t slot, int32_t bone, float* position3,
                                 float* rotation4);
    int32_t(MDS_CALL* bone_matrix)(const MdsHost* host, int32_t slot, int32_t bone, float* matrix16);
    /* Poses without registering keys, like dragging the bones.  One undo step
     * for the whole call; `frame` and `interpolation` are not used. */
    int32_t(MDS_CALL* set_bone_poses)(const MdsHost* host, int32_t slot, const MdsBoneKey* poses,
                                      int32_t count);
    int32_t(MDS_CALL* set_morph_value)(const MdsHost* host, int32_t slot, int32_t morph, float value);

    /* -- keys --
     * Reading: writes up to `capacity` keys in frame order and returns how
     * many there are (keys may be null).  Every track has a key at frame 0.
     * Writing: adds keys or overwrites those at the same frame.  All keys are
     * checked first: on an error nothing changes.  The written keys become
     * the selected ones.  A call is one undo step for bone keys; morph and
     * camera keys cannot be undone, as everywhere in the application.
     * Deleting: first_frame..last_frame inclusive; the key at frame 0 is
     * reset instead.  Returns the number of keys. */
    int32_t(MDS_CALL* bone_keys)(const MdsHost* host, int32_t slot, int32_t bone, MdsBoneKey* keys,
                                 int32_t capacity);
    int32_t(MDS_CALL* set_bone_keys)(const MdsHost* host, int32_t slot, const MdsBoneKey* keys,
                                     int32_t count);
    int32_t(MDS_CALL* delete_bone_keys)(const MdsHost* host, int32_t slot, int32_t bone,
                                        int32_t first_frame, int32_t last_frame);
    int32_t(MDS_CALL* morph_keys)(const MdsHost* host, int32_t slot, int32_t morph, MdsMorphKey* keys,
                                  int32_t capacity);
    int32_t(MDS_CALL* set_morph_keys)(const MdsHost* host, int32_t slot, const MdsMorphKey* keys,
                                      int32_t count);
    int32_t(MDS_CALL* delete_morph_keys)(const MdsHost* host, int32_t slot, int32_t morph,
                                         int32_t first_frame, int32_t last_frame);
    int32_t(MDS_CALL* camera_keys)(const MdsHost* host, MdsCameraKey* keys, int32_t capacity);
    int32_t(MDS_CALL* set_camera_keys)(const MdsHost* host, const MdsCameraKey* keys, int32_t count);
    int32_t(MDS_CALL* delete_camera_keys)(const MdsHost* host, int32_t first_frame, int32_t last_frame);

    /* -- files, effects and pictures (MDS_PLUGIN_API 2) --
     * While a file is being read the application may show its usual messages;
     * the call then returns after they were closed.  MDS_E_BUSY during
     * playback, recording and while a picture is being saved. */
    /* 1 when the project has changes that were not saved. */
    int32_t(MDS_CALL* modified)(const MdsHost* host);
    /* As if the file was dropped on the window (project, model, accessory,
     * motion, pose, sound, picture, video).  A project replaces the current
     * one: MDS_E_UNSAVED unless `discard` is 1 when that has changes. */
    int32_t(MDS_CALL* open_file)(const MdsHost* host, const wchar_t* path, int32_t discard);
    int32_t(MDS_CALL* new_project)(const MdsHost* host, int32_t discard);
    /* 1 starts and 0 stops the playback, as the play button does. */
    int32_t(MDS_CALL* play)(const MdsHost* host, int32_t start);
    int32_t(MDS_CALL* view)(const MdsHost* host, MdsView* view);
    int32_t(MDS_CALL* set_view)(const MdsHost* host, const MdsView* view);
    int32_t(MDS_CALL* accessories)(const MdsHost* host, int32_t* slots, int32_t capacity);
    int32_t(MDS_CALL* accessory_info)(const MdsHost* host, int32_t slot, MdsAccessoryInfo* info);
    /* material: -1 for the whole object.  path: .fx / .fxsub, or .emd for the
     * whole object; null or empty for none.  Takes effect with the next frame. */
    int32_t(MDS_CALL* set_effect)(const MdsHost* host, int32_t object, int32_t slot, int32_t material,
                                  const wchar_t* path);
    int32_t(MDS_CALL* effect_info)(const MdsHost* host, int32_t object, int32_t slot, int32_t material,
                                   MdsEffectInfo* info);
    int32_t(MDS_CALL* reload_effects)(const MdsHost* host);
    /* The effect log (MMEffect > error log) from character `from` on: writes up
     * to `capacity` characters with a final zero, returns the whole length. */
    int32_t(MDS_CALL* effect_log)(const MdsHost* host, int32_t from, wchar_t* text, int32_t capacity);
    /* File > save as picture: .png, .bmp, .jpg ...  A size of 0 x 0 is the one
     * that is set in the application.  The file is there a few frames later,
     * when saving_picture() is 0 again. */
    int32_t(MDS_CALL* save_picture)(const MdsHost* host, const wchar_t* path, int32_t width, int32_t height);
    int32_t(MDS_CALL* saving_picture)(const MdsHost* host);
    /* The tabs of the effect assignment.  Known after the effects and objects
     * were drawn once.  effect_tab() returns the number of tabs; `info` may be
     * null.  set_tab_effect(): path as in set_effect(); pre- and post-effects
     * cannot be used in the tabs after Main (MDS_E_ARGUMENT).  MDS_E_FAILED:
     * the effect does not compile, see effect_log(). */
    int32_t(MDS_CALL* effect_tab)(const MdsHost* host, int32_t tab, MdsEffectTab* info);
    int32_t(MDS_CALL* tab_effect)(const MdsHost* host, int32_t tab, int32_t object, int32_t slot,
                                  int32_t material, MdsTabEffect* info);
    int32_t(MDS_CALL* set_tab_effect)(const MdsHost* host, int32_t tab, int32_t object, int32_t slot,
                                      int32_t material, int32_t action, const wchar_t* path);
    /* For checking effects.  Texts are JSON, written up to `capacity` characters
     * with a final zero; the whole length is returned.
     * describe_effect(): techniques and parameters with their values, of the
     * effect that is used in the tab.  check_effect(): the same for a file that
     * is compiled but not assigned; `compiled` is 0 and the text has "errors"
     * when it is broken. */
    int32_t(MDS_CALL* describe_effect)(const MdsHost* host, int32_t tab, int32_t object, int32_t slot,
                                       int32_t material, wchar_t* text, int32_t capacity);
    int32_t(MDS_CALL* check_effect)(const MdsHost* host, const wchar_t* path, int32_t* compiled, wchar_t* text,
                                    int32_t capacity);
    /* The pixels of a texture parameter as 4 floats (RGBA; 0 where the format
     * has no such channel), rows from the top.  `capacity` counts floats; null
     * fills only `info`.  face: 0..5 of a cube map.  MDS_E_FAILED: the format
     * cannot be read (compressed, depth). */
    int32_t(MDS_CALL* read_texture)(const MdsHost* host, int32_t tab, int32_t object, int32_t slot, int32_t material,
                                    const wchar_t* name, int32_t level, int32_t face, MdsTexture* info, float* rgba,
                                    int32_t capacity);
    /* Asks for a new frame; without changes the last one stays on screen. */
    int32_t(MDS_CALL* redraw)(const MdsHost* host);
    /* Without registering keys: a change of the frame brings back the values of the keys. */
    int32_t(MDS_CALL* accessory_state)(const MdsHost* host, int32_t slot, MdsAccessoryState* state);
    int32_t(MDS_CALL* set_accessory_state)(const MdsHost* host, int32_t slot, const MdsAccessoryState* state);
    int32_t(MDS_CALL* light)(const MdsHost* host, MdsLight* light);
    int32_t(MDS_CALL* set_light)(const MdsHost* host, const MdsLight* light);
};

typedef int(MDS_CALL* MdsPluginMainFunction)(const MdsHost* host, MdsPlugin* plugin);

#ifdef __cplusplus
} /* extern "C" */
#endif
#endif

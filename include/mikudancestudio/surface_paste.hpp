// Extension: puts a bone on the surface of another model and keeps it there while
// that model moves (keys for a range of frames).
#pragma once

#include <functional>

namespace mikudancestudio {
class MMDApp;

namespace surface_paste {

struct Options {
    int target = -1;          // model slot
    bool followCurve = false; // the child bones lie on the surface as well
    float distance = 0.0f;    // from the surface
};

// The point of the target model under a pixel of the main view.  The selected bone
// of the selected model goes there and gets a key.  False: nothing there.
bool PasteAt(MMDApp* app, const Options& options, int x, int y);
bool Pasted(MMDApp* app); // PasteAt succeeded for the selected model

// Keys for every frame of the range.  `goOn` is asked after each frame.  One undo step.
bool Bake(MMDApp* app, int first, int last, const std::function<bool(int frame)>& goOn);

// Called while the view is set up: what a pixel shows.
void NoteView(const float world[16], const float view[16]);

// For tests: the surface point along a ray.
bool PasteAlong(MMDApp* app, const Options& options, const float from[3], const float to[3]);

} // namespace surface_paste
} // namespace mikudancestudio

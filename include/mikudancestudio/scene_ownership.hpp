// ===========================================================================
// MikuDanceStudio - ownership of scene-resident heap allocations
// ===========================================================================
#pragma once

#include "mikudancestudio/global_key_layout.hpp"
#include "mikudancestudio/zeroed_table.hpp"

namespace mikudancestudio {

class MMDApp;

template <typename Key> Key* NewZeroedTrack() {
    return mdl::NewZeroed<Key>(mdl::kTimelineKeyCapacity);
}

void ResetCameraAttachment(MMDApp& app);
void CloseSceneVideo(MMDApp& app);
void ClearVideoBackground(MMDApp& app);
void ClearSceneMedia(MMDApp& app);

void AllocateGlobalTimelineTracks(MMDApp& app);
void AllocateAccessoryTrack(MMDApp& app, int slot);
void AllocateAccessoryTracks(MMDApp& app);
void InitializeDefaultTracks(MMDApp& app);
void ReleaseAccessoryAndTrack(MMDApp& app, int slot);
void ReleaseSceneModels(MMDApp& app);
void ReleaseGlobalTimelineTracks(MMDApp& app);
void ReleaseAccessoriesAndTracks(MMDApp& app);

} // namespace mikudancestudio

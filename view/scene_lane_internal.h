#ifndef MELD_VIEW_SCENE_LANE_INTERNAL_H
#define MELD_VIEW_SCENE_LANE_INTERNAL_H

#include "view/scene_lane.h"

/**
 * Internal state for a per-scene MeldSceneLane.
 *
 * MeldView *view - borrowed target MeldView owning the 3-slot SceneImageRing
 * vthread worker - owned VTHREAD_ROLE_MELD CPU+GPU lane
 */
struct MeldSceneLane {
    MeldView *view;
    vthread worker;
};

#endif

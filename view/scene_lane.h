#ifndef MELD_VIEW_SCENE_LANE_H
#define MELD_VIEW_SCENE_LANE_H

/**
 * view/scene_lane.h -- per-scene VTHREAD_ROLE_MELD execution lane pairing a
 * MeldView with its own CPU thread + GPU command queue so each 3D scene runs
 * concurrently with datamosh videos and collage UI composition.
 */

#include "vex.h"
#include "graphvex.h"
#include "meld.h"

;;CLASSNAME("MeldSceneLane")

typedef struct MeldSceneLane MeldSceneLane;

MeldSceneLane *MeldSceneLane_2(Graphics *g, MeldView *view);
MeldSceneLane *MeldSceneLane_3(Graphics *g, MeldView *view, string sceneName);
#define MeldSceneLane(...) CONSTRUCTOR_DISPATCH(MeldSceneLane, __VA_ARGS__)
fn MeldSceneLane_destroy(MeldSceneLane *lane);

bool MeldSceneLane_submit(MeldSceneLane *lane, VThreadTaskFn renderFn, any userdata);
bool MeldSceneLane_waitProducer(MeldSceneLane *lane, vthread producer, u64 fenceValue);
u64 MeldSceneLane_publishAndSignal(MeldSceneLane *lane);
bool MeldSceneLane_flush(MeldSceneLane *lane, u32 timeoutMs);

MeldView *MeldSceneLane_view(const MeldSceneLane *lane);
vthread MeldSceneLane_vthread(const MeldSceneLane *lane);
u64 MeldSceneLane_fenceValue(const MeldSceneLane *lane);

#endif

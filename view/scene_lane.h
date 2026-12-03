#ifndef MELD_VIEW_SCENE_LANE_H
#define MELD_VIEW_SCENE_LANE_H

/**
 * view/scene_lane.h -- per-scene VTHREAD_ROLE_MELD execution lane pairing a
 * MeldView with its own CPU thread + GPU command queue and refresh-rate Timer
 * (thread + owned Clock) so each 3D scene runs concurrently with datamosh
 * videos and collage UI composition.
 */

#include "vex.h"
#include "graphvex.h"
#include "meld.h"
#include "vexspoke/time/timer.h"

;;CLASSNAME("MeldSceneLane")

typedef struct MeldSceneLane MeldSceneLane;
typedef bool (*MeldSceneTickFn)(MeldSceneLane *lane, d64 dtSeconds, u64 tickIndex, any userdata);

MeldSceneLane *MeldSceneLane_2(Graphics *g, MeldView *view);
MeldSceneLane *MeldSceneLane_3(Graphics *g, MeldView *view, string sceneName);
#define MeldSceneLane(...) CONSTRUCTOR_DISPATCH(MeldSceneLane, __VA_ARGS__)
fn MeldSceneLane_destroy(MeldSceneLane *lane);

bool MeldSceneLane_submit(MeldSceneLane *lane, VThreadTaskFn renderFn, any userdata);
bool MeldSceneLane_waitProducer(MeldSceneLane *lane, vthread producer, u64 fenceValue);
u64 MeldSceneLane_publishAndSignal(MeldSceneLane *lane);
bool MeldSceneLane_flush(MeldSceneLane *lane, u32 timeoutMs);

/** Scene refresh-rate Timer and owned Clock controls */
fn MeldSceneLane_setRefreshRate(MeldSceneLane *lane, d64 rateHz);
fn MeldSceneLane_setUncapped(MeldSceneLane *lane, bool uncapped);
fn MeldSceneLane_setTickCallback(MeldSceneLane *lane, MeldSceneTickFn onTick, any userdata);
bool MeldSceneLane_startTimer(MeldSceneLane *lane);
fn MeldSceneLane_stopTimer(MeldSceneLane *lane);
fn MeldSceneLane_wakeTimer(MeldSceneLane *lane);
Timer *MeldSceneLane_timer(MeldSceneLane *lane);
Clock *MeldSceneLane_clock(MeldSceneLane *lane);

MeldView *MeldSceneLane_view(const MeldSceneLane *lane);
vthread MeldSceneLane_vthread(const MeldSceneLane *lane);
u64 MeldSceneLane_fenceValue(const MeldSceneLane *lane);

#endif

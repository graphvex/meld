#include "vex.h"
#include "view/scene_lane_internal.h"
#include "nio/meld_memory.h"

#include <string.h>

;;DEFINITION
/**
 * ============================================================================
 * DEFINITION: MeldSceneLane (graphvex/meld/view/scene_lane.c)
 * ============================================================================
 * Per-scene VTHREAD_ROLE_MELD runner binding a MeldView to a dedicated CPU+GPU
 * vthread lane and an owned vexspoke Timer (thread + Clock) paced to the scene
 * refresh rate. Allows 3D scenes to consume datamosh video textures via GPU
 * fence waits and publish completed SceneImages concurrently with collage UI.
 * ============================================================================
 */

;;OVERVIEW
/**
 * ============================================================================
 * CLASS: MeldSceneLane (view/scene_lane.c)
 * ============================================================================
 * Per-scene CPU+GPU vthread + Timer owner allocated in Meld_arena().
 *
 * --CONSTRUCTORS-------------------------
 * public   MeldSceneLane_2..3         opens a VTHREAD_ROLE_MELD lane + Timer
 *
 * --FUNCTIONS----------------------------
 * public   MeldSceneLane_destroy      stops Timer, tears down vthread, frees lane
 * public   MeldSceneLane_submit       queues a scene render pass
 * public   MeldSceneLane_waitProducer encodes GPU wait on upstream vthread
 * public   MeldSceneLane_publishAndSignal publishes ring slot + signals fence
 * public   MeldSceneLane_flush        bounded drain wait
 * public   MeldSceneLane_startTimer   starts refresh-rate scene Timer
 * public   MeldSceneLane_stopTimer    stops scene Timer (bounded wait)
 * public   MeldSceneLane_wakeTimer    wakes parked scene Timer
 *
 * --GETTERS------------------------------
 * public   MeldSceneLane_view         returns borrowed MeldView
 * public   MeldSceneLane_vthread      returns owned vthread handle
 * public   MeldSceneLane_timer        returns owned vexspoke Timer
 * public   MeldSceneLane_clock        returns Timer's owned Clock
 * public   MeldSceneLane_fenceValue   reads latest scene fence value
 *
 * --SETTERS------------------------------
 * public   MeldSceneLane_setRefreshRate updates scene Timer Hz
 * public   MeldSceneLane_setTickCallback updates scene tick callback
 * ============================================================================
 */

;;GETTER
static MeldView *sceneLaneViewRaw(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return (*lane).view;
}

;;SETTER
static fn sceneLaneSetView(MeldSceneLane *lane, MeldView *view)
{
    if (!lane)
        return;

    (*lane).view = view;
}

;;GETTER
static vthread sceneLaneWorkerRaw(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return (*lane).worker;
}

;;SETTER
static fn sceneLaneSetWorker(MeldSceneLane *lane, vthread vt)
{
    if (!lane)
        return;

    (*lane).worker = vt;
}

;;GETTER
static Timer *sceneLaneTimerRaw(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return (*lane).timer;
}

;;SETTER
static fn sceneLaneSetTimer(MeldSceneLane *lane, Timer *t)
{
    if (!lane)
        return;

    (*lane).timer = t;
}

;;GETTER
static MeldSceneTickFn sceneLaneOnTickRaw(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return (*lane).onTick;
}

;;GETTER
static any sceneLaneTickUdRaw(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return (*lane).tickUserdata;
}

;;SETTER
static fn sceneLaneSetTickFields(MeldSceneLane *lane, MeldSceneTickFn cb, any ud)
{
    if (!lane)
        return;

    (*lane).onTick = cb;
    (*lane).tickUserdata = ud;
}

static bool sceneLaneTimerTick(Timer *timer, d64 dtSeconds, u64 tickIndex, any userdata)
{
    (discard) timer;
    MeldSceneLane *lane = (MeldSceneLane*) userdata;
    if (!lane)
        return false;

    MeldSceneTickFn cb = sceneLaneOnTickRaw(lane);
    if (!cb)
        return false;

    return cb(lane, dtSeconds, tickIndex, sceneLaneTickUdRaw(lane));
}

;;CONSTRUCTOR
MeldSceneLane *MeldSceneLane_3(Graphics *g, MeldView *view, string sceneName)
{
    if (!view)
        return nullptr;

    MeldSceneLane *lane = (MeldSceneLane*) MemoryArena_alloc(
        Meld_arena(), 0u, sizeof(MeldSceneLane));
    if (!lane)
        return nullptr;

    memset(lane, 0, sizeof(MeldSceneLane));
    string label = (sceneName && sceneName[0] != '\0') ? sceneName : "meld.scene";
    vthread vt = vthread(g, VTHREAD_ROLE_MELD, label);
    if (!vt) {
        MemoryArena_free(Meld_arena(), lane);
        return nullptr;
    }

    Timer *t = Timer(60.0, sceneLaneTimerTick, lane);
    if (!t) {
        vthread_destroy(vt);
        MemoryArena_free(Meld_arena(), lane);
        return nullptr;
    }

    sceneLaneSetView(lane, view);
    sceneLaneSetWorker(lane, vt);
    sceneLaneSetTimer(lane, t);
    return lane;
}

;;CONSTRUCTOR
MeldSceneLane *MeldSceneLane_2(Graphics *g, MeldView *view)
{
    return MeldSceneLane_3(g, view, "meld.scene");
}

;;DECONSTRUCT
fn MeldSceneLane_destroy(MeldSceneLane *lane)
{
    if (!lane)
        return;

    Timer *t = sceneLaneTimerRaw(lane);
    sceneLaneSetTimer(lane, nullptr);
    if (t)
        Timer_destroy(t);

    vthread vt = sceneLaneWorkerRaw(lane);
    sceneLaneSetWorker(lane, nullptr);
    if (vt)
        vthread_destroy(vt);

    MemoryArena_free(Meld_arena(), lane);
}

bool MeldSceneLane_submit(MeldSceneLane *lane, VThreadTaskFn renderFn, any userdata)
{
    if (!lane)
        return false;

    return vthread_submit(sceneLaneWorkerRaw(lane), renderFn, userdata);
}

bool MeldSceneLane_waitProducer(MeldSceneLane *lane, vthread producer, u64 fenceValue)
{
    if (!lane)
        return false;

    return vthread_wait(sceneLaneWorkerRaw(lane), producer, fenceValue);
}

u64 MeldSceneLane_publishAndSignal(MeldSceneLane *lane)
{
    if (!lane)
        return 0u;

    MeldView *view = sceneLaneViewRaw(lane);
    if (view)
        (discard) SceneImageRing_publishNext(MeldView_ring(view));

    return vthread_signal(sceneLaneWorkerRaw(lane));
}

bool MeldSceneLane_flush(MeldSceneLane *lane, u32 timeoutMs)
{
    if (!lane)
        return false;

    return vthread_flush(sceneLaneWorkerRaw(lane), timeoutMs);
}

fn MeldSceneLane_setRefreshRate(MeldSceneLane *lane, d64 rateHz)
{
    if (!lane)
        return;

    Timer_setRateHz(sceneLaneTimerRaw(lane), rateHz);
}

fn MeldSceneLane_setUncapped(MeldSceneLane *lane, bool uncapped)
{
    if (!lane)
        return;

    Timer_setUncapped(sceneLaneTimerRaw(lane), uncapped);
}

fn MeldSceneLane_setTickCallback(MeldSceneLane *lane, MeldSceneTickFn onTick, any userdata)
{
    if (!lane)
        return;

    sceneLaneSetTickFields(lane, onTick, userdata);
    if (onTick)
        Timer_wake(sceneLaneTimerRaw(lane));
}

bool MeldSceneLane_startTimer(MeldSceneLane *lane)
{
    if (!lane)
        return false;

    return Timer_start(sceneLaneTimerRaw(lane));
}

fn MeldSceneLane_stopTimer(MeldSceneLane *lane)
{
    if (!lane)
        return;

    Timer_stop(sceneLaneTimerRaw(lane));
}

fn MeldSceneLane_wakeTimer(MeldSceneLane *lane)
{
    if (!lane)
        return;

    Timer_wake(sceneLaneTimerRaw(lane));
}

Timer *MeldSceneLane_timer(MeldSceneLane *lane)
{
    return sceneLaneTimerRaw(lane);
}

Clock *MeldSceneLane_clock(MeldSceneLane *lane)
{
    return Timer_clock(sceneLaneTimerRaw(lane));
}

;;GETTER
MeldView *MeldSceneLane_view(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return sceneLaneViewRaw(lane);
}

;;GETTER
vthread MeldSceneLane_vthread(const MeldSceneLane *lane)
{
    if (!lane)
        return nullptr;

    return sceneLaneWorkerRaw(lane);
}

;;GETTER
u64 MeldSceneLane_fenceValue(const MeldSceneLane *lane)
{
    if (!lane)
        return 0u;

    return vthread_fenceValue(sceneLaneWorkerRaw(lane));
}

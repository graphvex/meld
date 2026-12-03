#include "type/re_type.h"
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
private MeldView *sceneLaneViewRaw(MeldSceneLane lane)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return nullptr;

    return (*x).view;
}

;;SETTER
private fn sceneLaneSetView(MeldSceneLane lane, MeldView *view)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return;

    (*x).view = view;
}

;;GETTER
private vthread sceneLaneWorkerRaw(MeldSceneLane lane)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED) {
        vthread empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).worker;
}

;;SETTER
private fn sceneLaneSetWorker(MeldSceneLane lane, vthread vt)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return;

    (*x).worker = vt;
}

;;GETTER
private Timer sceneLaneTimerRaw(MeldSceneLane lane)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return Timer_zero();

    return (*x).timer;
}

;;SETTER
private fn sceneLaneSetTimer(MeldSceneLane lane, Timer t)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return;

    (*x).timer = t;
}

;;GETTER
private MeldSceneTickFn sceneLaneOnTickRaw(MeldSceneLane lane)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return nullptr;

    return (*x).onTick;
}

;;GETTER
private any sceneLaneTickUdRaw(MeldSceneLane lane)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return nullptr;

    return (*x).tickUserdata;
}

;;SETTER
private fn sceneLaneSetTickFields(MeldSceneLane lane, MeldSceneTickFn cb, any ud)
{
    MeldSceneLaneData *x = lane.pointer;

    if (!x || x == FREED)
        return;

    (*x).onTick = cb;
    (*x).tickUserdata = ud;
}

private bool sceneLaneTimerTick(Timer timer, d64 dtSeconds, u64 tickIndex, any userdata)
{
    (discard) timer;
    if (!userdata)
        return false;

    MeldSceneLane lane;
    lane.id = TYPE_BYTE_ARRAY;
    lane.pointer = (MeldSceneLaneData*) userdata;

    MeldSceneTickFn cb = sceneLaneOnTickRaw(lane);
    if (!cb)
        return false;

    return cb(lane, dtSeconds, tickIndex, sceneLaneTickUdRaw(lane));
}

;;CONSTRUCTOR
MeldSceneLane MeldSceneLane_3(Graphics g, MeldView *view, string sceneName)
{
    MeldSceneLane empty;
    empty.id = 0u;
    empty.pointer = nullptr;

    if (!view)
        return empty;

    MeldSceneLaneData *data = (MeldSceneLaneData*) MemoryArena_alloc(
        Meld_arena(), TYPE_BYTE_ARRAY, sizeof(MeldSceneLaneData));
    if (!data)
        return empty;

    memset(data, 0, sizeof(MeldSceneLaneData));
    MeldSceneLane lane;
    lane.id = TYPE_BYTE_ARRAY;
    lane.pointer = data;

    string label = (sceneName && sceneName[0] != '\0') ? sceneName : "meld.scene";
    vthread vt = vthread(g, VTHREAD_ROLE_MELD, label);
    if (!vt.pointer || vt.pointer == FREED) {
        Object_free(lane);
        return empty;
    }

    Timer t = Timer(60.0, sceneLaneTimerTick, data);
    if (!t.pointer || t.pointer == FREED) {
        vthread_destroy(&vt);
        Object_free(lane);
        return empty;
    }

    sceneLaneSetView(lane, view);
    sceneLaneSetWorker(lane, vt);
    sceneLaneSetTimer(lane, t);
    return lane;
}

;;CONSTRUCTOR
MeldSceneLane MeldSceneLane_2(Graphics g, MeldView *view)
{
    return MeldSceneLane_3(g, view, "meld.scene");
}

;;DECONSTRUCT
fn MeldSceneLane_destroy(MeldSceneLane *lane)
{
    if (!lane)
        return;

    MeldSceneLane handle = *lane;
    if (!handle.pointer || handle.pointer == FREED)
        return;

    Timer t = sceneLaneTimerRaw(handle);
    sceneLaneSetTimer(handle, Timer_zero());
    if (t.pointer && t.pointer != FREED)
        (discard) Timer_destroy(t);

    vthread vt = sceneLaneWorkerRaw(handle);
    vthread emptyVt;
    emptyVt.id = 0u;
    emptyVt.pointer = nullptr;
    sceneLaneSetWorker(handle, emptyVt);
    if (vt.pointer && vt.pointer != FREED)
        vthread_destroy(&vt);

    Object_free(*lane);
}

bool MeldSceneLane_submit(MeldSceneLane lane, VThreadTaskFn renderFn, any userdata)
{
    if (!lane.pointer || lane.pointer == FREED)
        return false;

    return vthread_submit(sceneLaneWorkerRaw(lane), renderFn, userdata);
}

bool MeldSceneLane_waitProducer(MeldSceneLane lane, vthread producer, u64 fenceValue)
{
    if (!lane.pointer || lane.pointer == FREED)
        return false;

    return vthread_wait(sceneLaneWorkerRaw(lane), producer, fenceValue);
}

u64 MeldSceneLane_publishAndSignal(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return 0u;

    MeldView *view = sceneLaneViewRaw(lane);
    if (view)
        (discard) SceneImageRing_publishNext(MeldView_ring(view));

    return vthread_signal(sceneLaneWorkerRaw(lane));
}

bool MeldSceneLane_flush(MeldSceneLane lane, u32 timeoutMs)
{
    if (!lane.pointer || lane.pointer == FREED)
        return false;

    return vthread_flush(sceneLaneWorkerRaw(lane), timeoutMs);
}

fn MeldSceneLane_setRefreshRate(MeldSceneLane lane, d64 rateHz)
{
    if (!lane.pointer || lane.pointer == FREED)
        return;

    Timer_setRateHz(sceneLaneTimerRaw(lane), rateHz);
}

fn MeldSceneLane_setUncapped(MeldSceneLane lane, bool uncapped)
{
    if (!lane.pointer || lane.pointer == FREED)
        return;

    Timer_setUncapped(sceneLaneTimerRaw(lane), uncapped);
}

fn MeldSceneLane_setTickCallback(MeldSceneLane lane, MeldSceneTickFn onTick, any userdata)
{
    if (!lane.pointer || lane.pointer == FREED)
        return;

    sceneLaneSetTickFields(lane, onTick, userdata);
    if (onTick)
        Timer_wake(sceneLaneTimerRaw(lane));
}

bool MeldSceneLane_startTimer(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return false;

    return Timer_start(sceneLaneTimerRaw(lane));
}

fn MeldSceneLane_stopTimer(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return;

    Timer_stop(sceneLaneTimerRaw(lane));
}

fn MeldSceneLane_wakeTimer(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return;

    Timer_wake(sceneLaneTimerRaw(lane));
}

Timer MeldSceneLane_timer(MeldSceneLane lane)
{
    return sceneLaneTimerRaw(lane);
}

Clock *MeldSceneLane_clock(MeldSceneLane lane)
{
    return Timer_clock(sceneLaneTimerRaw(lane));
}

;;GETTER
MeldView *MeldSceneLane_view(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return nullptr;

    return sceneLaneViewRaw(lane);
}

;;GETTER
vthread MeldSceneLane_vthread(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED) {
        vthread empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return sceneLaneWorkerRaw(lane);
}

;;GETTER
u64 MeldSceneLane_fenceValue(MeldSceneLane lane)
{
    if (!lane.pointer || lane.pointer == FREED)
        return 0u;

    return vthread_fenceValue(sceneLaneWorkerRaw(lane));
}

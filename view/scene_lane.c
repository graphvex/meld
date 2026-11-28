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
 * vthread lane. Allows 3D scenes to consume datamosh video textures via GPU
 * fence waits and publish completed SceneImages concurrently with collage UI.
 * ============================================================================
 */

;;OVERVIEW
/**
 * ============================================================================
 * CLASS: MeldSceneLane (view/scene_lane.c)
 * ============================================================================
 * Per-scene CPU+GPU vthread owner allocated in Meld_arena().
 *
 * --CONSTRUCTORS-------------------------
 * public   MeldSceneLane_2..3         opens a VTHREAD_ROLE_MELD lane for view
 *
 * --FUNCTIONS----------------------------
 * public   MeldSceneLane_destroy      tears down vthread and frees lane
 * public   MeldSceneLane_submit       queues a scene render pass
 * public   MeldSceneLane_waitProducer encodes GPU wait on upstream vthread
 * public   MeldSceneLane_publishAndSignal publishes ring slot + signals fence
 * public   MeldSceneLane_flush        bounded drain wait
 *
 * --GETTERS------------------------------
 * public   MeldSceneLane_view         returns borrowed MeldView
 * public   MeldSceneLane_vthread      returns owned vthread handle
 * public   MeldSceneLane_fenceValue   reads latest scene fence value
 * ============================================================================
 */

;;GETTER
static MeldView *sceneLaneViewRaw(const MeldSceneLane *lane)
{
    return (*lane).view;
}

;;SETTER
static fn sceneLaneSetView(MeldSceneLane *lane, MeldView *view)
{
    (*lane).view = view;
}

;;GETTER
static vthread sceneLaneWorkerRaw(const MeldSceneLane *lane)
{
    return (*lane).worker;
}

;;SETTER
static fn sceneLaneSetWorker(MeldSceneLane *lane, vthread vt)
{
    (*lane).worker = vt;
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

    sceneLaneSetView(lane, view);
    sceneLaneSetWorker(lane, vt);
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

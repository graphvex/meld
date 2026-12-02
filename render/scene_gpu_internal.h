#ifndef MELD_RENDER_SCENE_GPU_INTERNAL_H
#define MELD_RENDER_SCENE_GPU_INTERNAL_H

#include "vex.h"
#include "meld.h"
#include "re/atomic/atomic.h"

/**
 * GPU constant buffer matching MeldSceneUniform in shader/meld_scene3d.metal.
 *
 * u32 width         - target image width in pixels
 * u32 height        - target image height in pixels
 * u32 strideBytes   - target row stride in bytes
 * u32 flags         - bit 0 = wireframe mode
 * f32 camPos[4]     - xyz camera eye position, w tan(fov / 2)
 * f32 camRight[4]   - xyz camera right basis, w aspect ratio
 * f32 camUp[4]      - xyz camera up basis, w ground plane Y
 * f32 camForward[4] - xyz camera forward basis, w spin angle rad
 * f32 cubeVerts[8][4] - 8 world-space cube vertices, [0][3] bounding radius
 * f32 octVerts[6][4]  - 6 world-space octahedron vertices, [0][3] bounding radius
 */
typedef struct MeldSceneUniform {
    u32 width;
    u32 height;
    u32 strideBytes;
    u32 flags;
    f32 camPos[4];
    f32 camRight[4];
    f32 camUp[4];
    f32 camForward[4];
    f32 cubeVerts[8][4];
    f32 octVerts[6][4];
} MeldSceneUniform;

_Static_assert(sizeof(MeldSceneUniform) == 304, "MeldSceneUniform must match Metal constant layout (304B)");

/**
 * Private state for MeldSceneGpu allocated in Meld_arena().
 *
 * MeldView *view        - borrowed MeldView owning the 3-slot SceneImageRing
 * ImagePool *pool       - owned isolated GPU ScenePool
 * ImageArena *arena     - owned GPU SceneArena holding 3 ring slots + uniform
 * Graphics *gfx         - owned dedicated Graphics context (separate GPU queue)
 * u32 shaderId          - compiled meld_scene3d_render compute shader ID
 * vpointer uniformAddr  - persistent GPU buffer for MeldSceneUniform
 * u32 width             - fixed render width in pixels
 * u32 height            - fixed render height in pixels
 * SpinLock ringLock     - guards 20ns slot selection, publish, acquire, release
 */
struct MeldSceneGpu {
    MeldView *view;
    ImagePool *pool;
    ImageArena *arena;
    Graphics *gfx;
    u32 shaderId;
    vpointer uniformAddr;
    u32 width;
    u32 height;
    SpinLock ringLock;
};

#endif
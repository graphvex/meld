#ifndef MELD_VIEW_H
#define MELD_VIEW_H

/**
 * view/view.h, SceneImage, 3-slot SceneImageRing and MeldView producer handoff.
 *
 * Scene Image Producer Law / Independent Scene Cadence Law: meld publishes
 * completed linear-premultiplied RGBA16F SceneImages into a 3-slot ring;
 * consumers acquire the newest completed image without blocking meld.
 */

#include "graphvex.h"
#include "coord/coord.h"
#include "render/render.h"

#define SCENE_IMAGE_RING_SLOTS 3u

;;CLASSNAME("MeldFence")

typedef struct MeldFence {
    u64 targetValue;
    u64 completedValue;
    any driverHandle;
    bool signaled;
    u8 _pad[7];
} MeldFence;

_Static_assert(sizeof(MeldFence) == 32, "MeldFence obeys 32-byte floor");

MeldFence MeldFence_0();
#define MeldFence(...) CONSTRUCTOR_DISPATCH(MeldFence, __VA_ARGS__)

;;CLASSNAME("SceneImage")

typedef struct SceneImage {
    GraphicsImage image;
    MeldFence ready;
    u64 version;
    u32 refCount;
    bool completed;
    u8 _pad[19];
} SceneImage;

_Static_assert(sizeof(SceneImage) == 128, "SceneImage obeys 32-byte multiple (128B)");

;;CLASSNAME("SceneImageRing")

typedef struct SceneImageRing {
    SceneImage slots[SCENE_IMAGE_RING_SLOTS];
    u32 newestSlot;
    u32 writeSlot;
    u64 nextVersion;
    bool hasPublished;
    u8 _pad[15];
} SceneImageRing;

_Static_assert(sizeof(SceneImageRing) == 416, "SceneImageRing obeys 32-byte multiple (416B)");

SceneImageRing SceneImageRing_2(u32 width, u32 height);
#define SceneImageRing(...) CONSTRUCTOR_DISPATCH(SceneImageRing, __VA_ARGS__)

/** Producer (meld): select free write slot, bind slot image, and publish completed frame. */
u32 SceneImageRing_selectWriteSlot(const SceneImageRing *self);
SceneImage *SceneImageRing_slot(SceneImageRing *self, u32 idx);
fn SceneImage_setImage(SceneImage *self, GraphicsImage image);
u64 SceneImageRing_publishSlot(SceneImageRing *self, u32 slotIdx);
u64 SceneImageRing_publishNext(SceneImageRing *self);

/**
 * Consumer (collage / darling): acquire the newest completed SceneImage without
 * waiting on in-flight producer work. Increments refCount so the slot stays
 * alive until SceneImageRing_release is called.
 */
const SceneImage *SceneImageRing_acquireNewest(SceneImageRing *self);
fn SceneImageRing_release(SceneImageRing *self, const SceneImage *acquired);

;;CLASSNAME("MeldView")

typedef struct MeldView {
    u32 width;
    u32 height;
    u64 _pad[3];
    Camera camera;
    FloatingOrigin origin;
    PostChain postChain;
    SceneImageRing ring;
} MeldView;

_Static_assert(sizeof(MeldView) % 32 == 0, "MeldView obeys 32-byte floor");

const GraphicsImage *SceneImage_image(const SceneImage *self);
const Image *SceneImage_asImage(const SceneImage *self);
u64 SceneImage_version(const SceneImage *self);

MeldView MeldView_2(u32 width, u32 height);
#define MeldView(...) CONSTRUCTOR_DISPATCH(MeldView, __VA_ARGS__)
SceneImageRing *MeldView_ring(MeldView *self);

#endif

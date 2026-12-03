#ifndef MELD_RENDER_H
#define MELD_RENDER_H

/**
 * render/render.h, explicit post-processing filter chain (bloom, tonemap,
 * exposure, and opt-in Dither; never TAA).
 *
 * Explicit Filter Law: no TAA; dithering is a deliberate PostChain step that
 * must be explicitly added by the developer.
 */

#include "vex.h"

#define POST_CHAIN_MAX_STEPS 8u

;;CLASSNAME("PostFilterKind")

typedef enum PostFilterKind {
    POST_FILTER_NONE     = 0,
    POST_FILTER_BLOOM    = 1,
    POST_FILTER_EXPOSURE = 2,
    POST_FILTER_TONEMAP  = 3,
    POST_FILTER_DITHER   = 4
} PostFilterKind;

;;CLASSNAME("PostChain")

typedef struct PostChain {
    PostFilterKind steps[POST_CHAIN_MAX_STEPS];
    u32 count;
    f32 exposureEV;
    f32 bloomIntensity;
    f32 ditherStrength;
    u32 _pad[4];
} PostChain;

_Static_assert(sizeof(PostChain) == 64, "PostChain obeys 32-byte multiple (64B)");

PostChain PostChain_0();
#define PostChain(...) CONSTRUCTOR_DISPATCH(PostChain, __VA_ARGS__)

bool PostChain_addFilter(PostChain *self, PostFilterKind kind);
bool PostChain_hasFilter(const PostChain *self, PostFilterKind kind);

typedef struct MeldView MeldView;
typedef struct SceneImage SceneImage;
typedef struct ImagePool ImagePool;

;;CLASSNAME("MeldRenderPipeline")

/**
 * Hardware rasterization pipeline mode for MeldSceneGpu.
 *
 * MELD_PIPELINE_CLUSTERED_FORWARD  - Cluster Cull to Hardware Raster + Clustered Fragment Shading
 * MELD_PIPELINE_CLUSTERED_DEFERRED - Cluster Cull to Hardware Z-Prepass + G-Buffer to Screen-Space Clustered Shade
 */
typedef enum MeldRenderPipeline {
    MELD_PIPELINE_CLUSTERED_FORWARD  = 0,
    MELD_PIPELINE_CLUSTERED_DEFERRED = 1
} MeldRenderPipeline;

;;CLASSNAME("MeldSceneParams")

/**
 * Per-frame 3D camera, pipeline, and scene animation parameters passed to MeldSceneGpu.
 *
 * f32 yawDeg                  - orbit camera azimuth in degrees
 * f32 pitchDeg                - orbit camera elevation in degrees
 * f32 distance                - orbit camera radial distance from origin
 * f32 spinAngleRad            - animated object rotation angle in radians
 * f32 fovRad                  - vertical field of view in radians (0 defaults to 60 deg)
 * bool wireframe              - true for hardware wireframe fill mode
 * MeldRenderPipeline pipeline - Clustered Forward or Clustered Deferred pipeline
 */
typedef struct MeldSceneParams {
    f32 yawDeg;
    f32 pitchDeg;
    f32 distance;
    f32 spinAngleRad;
    f32 fovRad;
    bool wireframe;
    MeldRenderPipeline pipeline;
} MeldSceneParams;

MeldSceneParams MeldSceneParams_0();
MeldSceneParams MeldSceneParams_6(f32 yawDeg, f32 pitchDeg, f32 distance,
                                  f32 spinAngleRad, f32 fovRad, bool wireframe);
MeldSceneParams MeldSceneParams_7(f32 yawDeg, f32 pitchDeg, f32 distance,
                                  f32 spinAngleRad, f32 fovRad, bool wireframe,
                                  MeldRenderPipeline pipeline);
#define MeldSceneParams(...) CONSTRUCTOR_DISPATCH(MeldSceneParams, __VA_ARGS__)

;;CLASSNAME("MeldSceneGpu")

typedef struct MeldSceneGpu MeldSceneGpu;

/**
 * Allocates a GPU 3D scene renderer owning an isolated ImagePool, ImageArena,
 * dedicated Graphics context, and 3 pre-allocated SceneImageRing textures at
 * fixed full dimensions (e.g. monitor physical LCD glass resolution).
 * @param view   borrowed MeldView owning the 3-slot SceneImageRing
 * @param width  fixed render width in pixels
 * @param height fixed render height in pixels
 * @return allocated MeldSceneGpu from Meld_arena(), or nullptr on failure
 */
MeldSceneGpu *MeldSceneGpu_3(MeldView *view, u32 width, u32 height);
#define MeldSceneGpu(...) CONSTRUCTOR_DISPATCH(MeldSceneGpu, __VA_ARGS__)

/**
 * Releases all 3 ring textures, dedicated Graphics context, ImageArena,
 * ImagePool, and frees MeldSceneGpu back to Meld_arena().
 * @param gpu target MeldSceneGpu (nullable)
 */
fn MeldSceneGpu_destroy(MeldSceneGpu *gpu);

/**
 * Returns the isolated ScenePool backing the 3 SceneImageRing slots so
 * consumers can attach it once via Graphics_attachPool for zero-copy sampling.
 * @param gpu target MeldSceneGpu
 * @return borrowed const ImagePool pointer, or nullptr
 */
const ImagePool *MeldSceneGpu_pool(const MeldSceneGpu *gpu);

u32 MeldSceneGpu_width(const MeldSceneGpu *gpu);
u32 MeldSceneGpu_height(const MeldSceneGpu *gpu);

/**
 * Renders one 3D frame on the dedicated GPU queue into the next free
 * SceneImageRing slot and publishes it atomically. Safe to call off Thread 0.
 * @param gpu    target MeldSceneGpu
 * @param params scene orbit, spin, and wireframe parameters
 * @return published monotonic version (> 0 on success, 0 on failure)
 */
u64 MeldSceneGpu_render(MeldSceneGpu *gpu, const MeldSceneParams *params);

/**
 * Thread-safe non-blocking consumer acquisition of the newest published slot.
 * @param gpu target MeldSceneGpu
 * @return pinned const SceneImage pointer, or nullptr if none published yet
 */
const SceneImage *MeldSceneGpu_acquireNewest(MeldSceneGpu *gpu);

/**
 * Thread-safe release of a previously acquired SceneImage slot.
 * @param gpu      target MeldSceneGpu
 * @param acquired pinned slot returned by MeldSceneGpu_acquireNewest
 */
fn MeldSceneGpu_release(MeldSceneGpu *gpu, const SceneImage *acquired);

#endif

#ifndef MELD_RENDER_SCENE_GPU_INTERNAL_H
#define MELD_RENDER_SCENE_GPU_INTERNAL_H

#include "vex.h"
#include "meld.h"
#include "graphvex.h"
#include "re/atomic/atomic.h"

#define MELD_CLUSTER_X        16u
#define MELD_CLUSTER_Y        9u
#define MELD_CLUSTER_Z        8u
#define MELD_CLUSTER_TOTAL    (MELD_CLUSTER_X * MELD_CLUSTER_Y * MELD_CLUSTER_Z)
#define MELD_LIGHT_COUNT      16u
#define MELD_CLUSTER_ALIGNED_BYTES 8192u

/**
 * Static GPU vertex matching MeldVertex in shader/meld_scene3d.metal (48B).
 *
 * f32 posMesh[4]   - xyz local vertex position, w meshId (0 ground, 1 cube, 2 oct, 16..31 orbs)
 * f32 normalMat[4] - xyz local normal, w material kind (0 ground, 1 cube, 2 oct, 3 orb)
 * f32 colorRough[4]- rgb base albedo, a roughness
 */
typedef struct MeldVertex {
    f32 posMesh[4];
    f32 normalMat[4];
    f32 colorRough[4];
} MeldVertex;

_Static_assert(sizeof(MeldVertex) == 48, "MeldVertex must be 48B");

/**
 * Dynamic point light in MeldSceneUniform (32B).
 *
 * f32 posRadius[4]      - xyz world position, w influence radius
 * f32 colorIntensity[4] - rgb linear color, w intensity
 */
typedef struct MeldPointLight {
    f32 posRadius[4];
    f32 colorIntensity[4];
} MeldPointLight;

_Static_assert(sizeof(MeldPointLight) == 32, "MeldPointLight must be 32B");

/**
 * One 3D frustum cluster bitmask entry in the cluster light grid (4B).
 *
 * u32 mask - 32-bit active light bitmask iterated via ctz(mask)
 */
typedef struct MeldCluster {
    u32 mask;
} MeldCluster;

_Static_assert(sizeof(MeldCluster) == 4, "MeldCluster must be 4B");

/**
 * One G-Buffer pixel written by hardware rasterization in Clustered Deferred (32B).
 *
 * f32 worldPosDepth[4] - xyz world position, w positive linear view depth
 * u16 normalMatHalf[4] - fp16 packed world normal xyz and material kind w
 * u32 albedoRgba       - packed RGBA8 albedo + roughness in alpha
 * u32 frameId          - monotonic frame stamp avoiding G-Buffer clear pass
 */
typedef struct MeldGBufferPixel {
    f32 worldPosDepth[4];
    u16 normalMatHalf[4];
    u32 albedoRgba;
    u32 frameId;
} MeldGBufferPixel;

_Static_assert(sizeof(MeldGBufferPixel) == 32, "MeldGBufferPixel must be 32B");

/**
 * GPU constant buffer matching MeldSceneUniform in shader/meld_scene3d.metal (832B).
 *
 * u32 width                - target width in pixels
 * u32 height               - target height in pixels
 * u32 strideBytes          - target row stride in bytes
 * u32 flags                - bit 0 wireframe, bit 1 deferred
 * u32 frameId              - monotonic frame stamp for G-Buffer validity
 * u32 lightCount           - number of active dynamic point lights
 * u32 gbufferOffsetBytes   - byte offset from sceneDataAddr to MeldGBufferPixel array
 * u32 pad0                 - alignment padding
 * f32 camPos[4]            - xyz world camera position, w near plane
 * f32 camParams[4]         - x tanHalfFov, y aspect, z far plane, w spinRad
 * f32 viewProj[16]         - column-major projection * view matrix
 * f32 viewMat[16]          - column-major view matrix
 * f32 cubeModel[16]        - column-major cube model matrix
 * f32 octModel[16]         - column-major octahedron model matrix
 * MeldPointLight lights[16]- 16 dynamic orbiting point lights
 */
typedef struct MeldSceneUniform {
    u32 width;
    u32 height;
    u32 strideBytes;
    u32 flags;
    u32 frameId;
    u32 lightCount;
    u32 gbufferOffsetBytes;
    u32 pad0;
    f32 camPos[4];
    f32 camParams[4];
    f32 viewProj[16];
    f32 viewMat[16];
    f32 cubeModel[16];
    f32 octModel[16];
    MeldPointLight lights[MELD_LIGHT_COUNT];
} MeldSceneUniform;

_Static_assert(sizeof(MeldSceneUniform) == 832, "MeldSceneUniform must match Metal layout (832B)");

/**
 * Per-slot async GPU completion context passed to GraphicsCompute host callback.
 *
 * MeldSceneGpu *gpu - owning MeldSceneGpu
 * u32 slotIdx       - SceneImageRing slot index (0..2)
 */
typedef struct MeldSlotCompleteCtx {
    MeldSceneGpu *gpu;
    u32 slotIdx;
} MeldSlotCompleteCtx;

/**
 * Private state for MeldSceneGpu allocated in Meld_arena().
 *
 * MeldView *view                - borrowed MeldView owning 3-slot SceneImageRing
 * ImagePool *pool               - owned isolated GPU ScenePool
 * ImageArena *arena             - owned GPU SceneArena for ring, meshes, clusters, G-Buffer
 * Graphics *gfx                 - owned dedicated Graphics context
 * vthread gpuLane               - owned GPU command queue lane
 * GraphicsCompute *slotPass[3]  - one GraphicsCompute per ring slot for 3-in-flight pipelining
 * MeldSlotCompleteCtx slotCtx[3]- per-slot completion callback contexts
 * vpointer uniformAddr[3]       - per-slot persistent MeldSceneUniform GPU buffers
 * bool slotInFlight[3]          - true while slot's GPU command buffer is in flight
 * u32 clusterShaderId           - meld_cluster_cull compute shader ID
 * u32 forwardShaderId           - meld_forward_vert:meld_forward_frag mesh pipeline ID
 * u32 zprepassShaderId          - meld_zprepass_vert:meld_zprepass_frag mesh pipeline ID
 * u32 gbufferShaderId           - meld_gbuffer_vert:meld_gbuffer_frag mesh pipeline ID
 * u32 deferredShaderId          - meld_deferred_shade compute shader ID
 * vpointer vertexAddr           - static MeldVertex buffer
 * vpointer indexAddr            - static u32 index buffer
 * vpointer sceneDataAddr        - contiguous cluster bitmask + G-Buffer backing memory
 * vpointer gbufferAddr          - pointer inside sceneDataAddr where G-Buffer begins
 * bytes clusterBytes            - aligned byte size of cluster grid (8192B)
 * bytes gbufferBytes            - byte size of G-Buffer pixel array
 * GraphicsImage sceneDataImg    - GraphicsImage view over cluster+G-Buffer
 * u32 vertexCount               - static vertex count
 * u32 indexCount                - static index count
 * u32 width                     - fixed render width in pixels
 * u32 height                    - fixed render height in pixels
 * u32 frameCounter              - monotonic frame stamp for G-Buffer
 * u64 latestPublishedVersion    - newest published SceneImageRing version
 * SpinLock ringLock             - guards slot selection, publish, acquire, release
 */
struct MeldSceneGpu {
    MeldView *view;
    ImagePool *pool;
    ImageArena *arena;
    Graphics *gfx;
    vthread gpuLane;
    GraphicsCompute *slotPass[SCENE_IMAGE_RING_SLOTS];
    MeldSlotCompleteCtx slotCtx[SCENE_IMAGE_RING_SLOTS];
    vpointer uniformAddr[SCENE_IMAGE_RING_SLOTS];
    bool slotInFlight[SCENE_IMAGE_RING_SLOTS];
    u32 clusterShaderId;
    u32 forwardShaderId;
    u32 zprepassShaderId;
    u32 gbufferShaderId;
    u32 deferredShaderId;
    vpointer vertexAddr;
    vpointer indexAddr;
    vpointer sceneDataAddr;
    vpointer gbufferAddr;
    bytes clusterBytes;
    bytes gbufferBytes;
    GraphicsImage sceneDataImg;
    u32 vertexCount;
    u32 indexCount;
    u32 width;
    u32 height;
    u32 frameCounter;
    u64 latestPublishedVersion;
    SpinLock ringLock;
};

#endif

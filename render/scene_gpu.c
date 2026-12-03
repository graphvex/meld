#include "type/re_type.h"
#include "vex.h"
#include "render/scene_gpu_internal.h"
#include "nio/meld_memory.h"

#include <math.h>
#include <string.h>

;;DEFINITION
/**
 * ============================================================================
 * DEFINITION: MeldSceneGpu (graphvex/meld/render/scene_gpu.c)
 * ============================================================================
 * Hardware-rasterized 3D scene renderer owned by meld over graphvex's custom
 * GPU floor (vthread command queue, single-vfn-per-frame recording, and
 * 3-in-flight GraphicsCompute passes paired with the 3-slot SceneImageRing).
 * Showcases both Clustered Forward and Clustered Deferred pipelines over a
 * 16x9x8 view-frustum bitmask cluster grid (zero-overflow ctz iteration) with
 * 16 dynamic orbiting point lights and hardware Depth32Float depth testing.
 * ============================================================================
 */

;;OVERVIEW
/**
 * ============================================================================
 * CLASS: MeldSceneGpu (render/scene_gpu.c)
 * ============================================================================
 * Dedicated hardware 3D renderer over meld's 3-slot SceneImageRing with
 * 3-in-flight async pipelining and zero redundant staging blits.
 *
 * --CONSTANTS----------------------------
 * private  const f32 MELD_GPU_PI             pi constant
 * private  const f32 MELD_GPU_DEFAULT_FOV    60 degree vertical FOV in radians
 * private  const f32 MELD_GPU_NEAR_PLANE     near clip plane (0.1)
 * private  const f32 MELD_GPU_FAR_PLANE      far clip plane (64.0)
 * private  const u32 MELD_GPU_MIN_DIM        minimum dimension (2 px)
 * private  const u32 MELD_GPU_MAX_DIM        maximum dimension (4096 px)
 * private  const u32 MELD_GPU_FENCE_TIMEOUT_MS bounded fence wait (100 ms)
 *
 * --FIELDS-------------------------------
 * private  MeldView           *view          borrows MeldView, 1:1
 * private  ImagePool          *pool          owns ImagePool, 1:1
 * private  ImageArena         *arena         owns ImageArena, 1:1
 * private  Graphics           *gfx           owns Graphics, 1:1
 * private  vthread             gpuLane       owns vthread command queue, 1:1
 * private  GraphicsCompute    *slotPass[3]   owns 1 GraphicsCompute per ring slot
 * private  MeldSlotCompleteCtx slotCtx[3]    per-slot async completion contexts
 * private  vpointer            uniformAddr[3] per-slot persistent uniform buffers
 * private  bool                slotInFlight[3] tracks in-flight ring slots
 * private  u32                 *ShaderId     compiled compute and mesh pipeline IDs
 * private  vpointer            vertex/index/sceneData/gbufferAddr
 * private  GraphicsImage       sceneDataImg  contiguous cluster bitmask + G-Buffer
 * private  u32                 width / height / frameCounter
 * private  u64                 latestPublishedVersion
 * private  SpinLock            ringLock      guards atomic ring handoff
 *
 * --CONSTRUCTORS-------------------------
 * public   MeldSceneParams_0 / _6 / _7       3D camera, wireframe, pipeline params
 * public   MeldSceneGpu_3                    allocates pool, lane, 3 passes, meshes
 *
 * --FUNCTIONS----------------------------
 * public   MeldSceneGpu_destroy              drains 3 fences, frees passes/arena/pool
 * public   MeldSceneGpu_render               records 1 vfn + submits async on free slot
 * public   MeldSceneGpu_acquireNewest        thread-safe non-blocking acquire
 * public   MeldSceneGpu_release              thread-safe slot release
 * private  meldOnSlotCompleted               async GPU completion publishes ring slot
 * private  meldGpuBuildStaticMesh            builds ground, cube, oct, 16 light orbs
 * private  meldGpuBuildUniform               populates 832B MeldSceneUniform
 * private  meldGpuSoftwareFallback           fallback gradient for software CI
 *
 * --GETTERS------------------------------
 * public   MeldSceneGpu_pool / width / height
 * private  sceneGpu*Field                    typed private struct accessors
 *
 * --SETTERS------------------------------
 * private  sceneGpuSetCore / SetSlotPass / SetShaders / SetBuffers / SetInFlight
 * ============================================================================
 */

static const f32 MELD_GPU_PI = 3.1415926535f;
static const f32 MELD_GPU_DEFAULT_FOV = 1.04719755f;
static const f32 MELD_GPU_NEAR_PLANE = 0.1f;
static const f32 MELD_GPU_FAR_PLANE = 64.0f;
static const u32 MELD_GPU_MIN_DIM = 2u;
static const u32 MELD_GPU_MAX_DIM = 4096u;
#define MELD_STATIC_MAX_VERTS   436u
#define MELD_STATIC_MAX_INDICES 450u
static const u32 MELD_GPU_FENCE_TIMEOUT_MS = 100u;

;;SETTER
static fn sceneParamsSetFields(MeldSceneParams *p, f32 yawDeg, f32 pitchDeg,
                               f32 distance, f32 spinAngleRad, f32 fovRad,
                               bool wireframe, MeldRenderPipeline pipeline)
{
    if (!p)
        return;

    (*p).yawDeg = yawDeg;
    (*p).pitchDeg = pitchDeg;
    (*p).distance = distance;
    (*p).spinAngleRad = spinAngleRad;
    (*p).fovRad = fovRad;
    (*p).wireframe = wireframe;
    (*p).pipeline = pipeline;
}

;;CONSTRUCTOR
MeldSceneParams MeldSceneParams_0()
{
    MeldSceneParams p;
    memset(&p, 0, sizeof(MeldSceneParams));
    sceneParamsSetFields(&p, 32.0f, 22.0f, 4.6f, 0.0f, MELD_GPU_DEFAULT_FOV,
                         false, MELD_PIPELINE_CLUSTERED_FORWARD);
    return p;
}

;;CONSTRUCTOR
MeldSceneParams MeldSceneParams_6(f32 yawDeg, f32 pitchDeg, f32 distance,
                                  f32 spinAngleRad, f32 fovRad, bool wireframe)
{
    return MeldSceneParams_7(yawDeg, pitchDeg, distance, spinAngleRad, fovRad,
                             wireframe, MELD_PIPELINE_CLUSTERED_FORWARD);
}

;;CONSTRUCTOR
MeldSceneParams MeldSceneParams_7(f32 yawDeg, f32 pitchDeg, f32 distance,
                                  f32 spinAngleRad, f32 fovRad, bool wireframe,
                                  MeldRenderPipeline pipeline)
{
    MeldSceneParams p;
    memset(&p, 0, sizeof(MeldSceneParams));
    f32 safeFov = (isfinite(fovRad) && fovRad > 0.1f && fovRad < 3.0f)
        ? fovRad : MELD_GPU_DEFAULT_FOV;
    MeldRenderPipeline safePipe = (pipeline == MELD_PIPELINE_CLUSTERED_DEFERRED)
        ? MELD_PIPELINE_CLUSTERED_DEFERRED
        : MELD_PIPELINE_CLUSTERED_FORWARD;
    sceneParamsSetFields(&p, yawDeg, pitchDeg, distance, spinAngleRad, safeFov,
                         wireframe, safePipe);
    return p;
}

;;GETTER
static MeldRenderPipeline sceneParamsPipelineField(const MeldSceneParams *p)
{
    if (!p)
        return MELD_PIPELINE_CLUSTERED_FORWARD;

    return (*p).pipeline;
}

;;GETTER
static bool sceneParamsWireframeField(const MeldSceneParams *p)
{
    if (!p)
        return false;

    return (*p).wireframe;
}

;;GETTER
private MeldSceneGpu slotCtxGpuField(const MeldSlotCompleteCtx *ctx)
{
    MeldSceneGpu empty;
    empty.id = 0u;
    empty.pointer = nullptr;

    if (!ctx)
        return empty;

    return (*ctx).gpu;
}

;;GETTER
private u32 slotCtxIndexField(const MeldSlotCompleteCtx *ctx)
{
    if (!ctx)
        return 0u;

    return (*ctx).slotIdx;
}

;;SETTER
private fn slotCtxSetFields(MeldSlotCompleteCtx *ctx, MeldSceneGpu gpu, u32 slotIdx)
{
    if (!ctx)
        return;

    (*ctx).gpu = gpu;
    (*ctx).slotIdx = slotIdx;
}

;;GETTER
private MeldView *sceneGpuViewField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return nullptr;

    return (*x).view;
}

;;GETTER
private ImagePool sceneGpuPoolMut(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED) {
        ImagePool empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).pool;
}

;;GETTER
private ImageArena sceneGpuArenaField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED) {
        ImageArena empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).arena;
}

;;GETTER
private Graphics sceneGpuGfxField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED) {
        Graphics empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).gfx;
}

;;GETTER
private vthread sceneGpuLaneField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED) {
        vthread empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).gpuLane;
}

;;GETTER
private GraphicsCompute sceneGpuSlotPassAt(MeldSceneGpu gpu, u32 idx)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS) {
        GraphicsCompute empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).slotPass[idx];
}

;;SETTER
private fn sceneGpuSetSlotPassAt(MeldSceneGpu gpu, u32 idx, GraphicsCompute gc)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return;

    (*x).slotPass[idx] = gc;
}

;;GETTER
private MeldSlotCompleteCtx *sceneGpuSlotCtxAt(MeldSceneGpu gpu, u32 idx)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return nullptr;

    return &(*x).slotCtx[idx];
}

;;GETTER
private vpointer sceneGpuUniformAddrAt(MeldSceneGpu gpu, u32 idx)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return 0u;

    return (*x).uniformAddr[idx];
}

;;SETTER
private fn sceneGpuSetUniformAddrAt(MeldSceneGpu gpu, u32 idx, vpointer addr)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return;

    (*x).uniformAddr[idx] = addr;
}

;;GETTER
private bool sceneGpuSlotInFlightAt(MeldSceneGpu gpu, u32 idx)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return false;

    return (*x).slotInFlight[idx];
}

;;SETTER
private fn sceneGpuSetSlotInFlightAt(MeldSceneGpu gpu, u32 idx, bool inFlight)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED || idx >= SCENE_IMAGE_RING_SLOTS)
        return;

    (*x).slotInFlight[idx] = inFlight;
}

;;GETTER
private u32 sceneGpuClusterShaderField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).clusterShaderId;
}

;;GETTER
private u32 sceneGpuForwardShaderField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).forwardShaderId;
}

;;GETTER
private u32 sceneGpuZPrepassShaderField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).zprepassShaderId;
}

;;GETTER
private u32 sceneGpuGBufferShaderField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).gbufferShaderId;
}

;;GETTER
private u32 sceneGpuDeferredShaderField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).deferredShaderId;
}

;;GETTER
private vpointer sceneGpuVertexAddrField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).vertexAddr;
}

;;GETTER
private vpointer sceneGpuIndexAddrField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).indexAddr;
}

;;GETTER
private vpointer sceneGpuSceneDataAddrField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).sceneDataAddr;
}

;;GETTER
private vpointer sceneGpuGBufferAddrField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).gbufferAddr;
}

;;GETTER
private bytes sceneGpuClusterBytesField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).clusterBytes;
}

;;GETTER
private bytes sceneGpuGBufferBytesField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).gbufferBytes;
}

;;GETTER
private GraphicsImage *sceneGpuSceneDataImgMut(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return nullptr;

    return &(*x).sceneDataImg;
}

;;GETTER
private u32 sceneGpuVertexCountField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).vertexCount;
}

;;GETTER
private u32 sceneGpuIndexCountField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).indexCount;
}

;;GETTER
private u32 sceneGpuFrameCounterField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).frameCounter;
}

;;SETTER
private fn sceneGpuSetFrameCounterField(MeldSceneGpu gpu, u32 counter)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return;

    (*x).frameCounter = counter;
}

;;GETTER
private u64 sceneGpuLatestVerField(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).latestPublishedVersion;
}

;;SETTER
private fn sceneGpuSetLatestVerField(MeldSceneGpu gpu, u64 ver)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return;

    (*x).latestPublishedVersion = ver;
}

;;GETTER
private SpinLock *sceneGpuRingLockPtr(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return nullptr;

    return &(*x).ringLock;
}

;;SETTER
private fn sceneGpuSetCore(MeldSceneGpu gpu, MeldView *view, ImagePool pool,
                           ImageArena arena, Graphics gfx, vthread lane,
                           u32 width, u32 height)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return;

    (*x).view = view;
    (*x).pool = pool;
    (*x).arena = arena;
    (*x).gfx = gfx;
    (*x).gpuLane = lane;
    (*x).width = width;
    (*x).height = height;
    (*x).frameCounter = 0u;
    (*x).latestPublishedVersion = 0u;
    memset(sceneGpuRingLockPtr(gpu), 0, sizeof(SpinLock));
}

;;SETTER
private fn sceneGpuSetShaders(MeldSceneGpu gpu, u32 clusterId, u32 forwardId,
                              u32 zprepassId, u32 gbufferId, u32 deferredId)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return;

    (*x).clusterShaderId = clusterId;
    (*x).forwardShaderId = forwardId;
    (*x).zprepassShaderId = zprepassId;
    (*x).gbufferShaderId = gbufferId;
    (*x).deferredShaderId = deferredId;
}

;;SETTER
private fn sceneGpuSetBuffers(MeldSceneGpu gpu,
                              vpointer vertexAddr, vpointer indexAddr,
                              vpointer sceneDataAddr, vpointer gbufferAddr,
                              bytes clusterBytes, bytes gbufferBytes,
                              GraphicsImage sceneDataImg,
                              u32 vertexCount, u32 indexCount)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return;

    (*x).vertexAddr = vertexAddr;
    (*x).indexAddr = indexAddr;
    (*x).sceneDataAddr = sceneDataAddr;
    (*x).gbufferAddr = gbufferAddr;
    (*x).clusterBytes = clusterBytes;
    (*x).gbufferBytes = gbufferBytes;
    (*x).sceneDataImg = sceneDataImg;
    (*x).vertexCount = vertexCount;
    (*x).indexCount = indexCount;
}

;;GETTER
ImagePool MeldSceneGpu_pool(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED) {
        ImagePool empty;
        empty.id = 0u;
        empty.pointer = nullptr;
        return empty;
    }

    return (*x).pool;
}

;;GETTER
u32 MeldSceneGpu_width(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).width;
}

;;GETTER
u32 MeldSceneGpu_height(MeldSceneGpu gpu)
{
    MeldSceneGpuData *x = gpu.pointer;

    if (!x || x == FREED)
        return 0u;

    return (*x).height;
}

private fn meldOnSlotCompleted([[maybe_unused]] GraphicsCompute gc, bool ok, any userdata)
{
    MeldSlotCompleteCtx *ctx = (MeldSlotCompleteCtx*) userdata;
    MeldSceneGpu gpu = slotCtxGpuField(ctx);
    u32 slotIdx = slotCtxIndexField(ctx);
    if (!gpu.pointer || gpu.pointer == FREED || slotIdx >= SCENE_IMAGE_RING_SLOTS)
        return;

    MeldView *view = sceneGpuViewField(gpu);
    SpinLock *lock = sceneGpuRingLockPtr(gpu);
    SpinLock_lock(lock);
    sceneGpuSetSlotInFlightAt(gpu, slotIdx, false);
    if (ok && view) {
        u64 ver = SceneImageRing_publishSlot(MeldView_ring(view), slotIdx);
        if (ver > sceneGpuLatestVerField(gpu))
            sceneGpuSetLatestVerField(gpu, ver);
    }
    SpinLock_unlock(lock);
}

private u32 meldGpuRegisterComputeEntry(Graphics gfx, string entryName)
{
    if (!gfx.pointer || gfx.pointer == FREED || !entryName)
        return 0u;

    static const string paths[4] = {
        "vex/graphvex/meld/shader/meld_scene3d.metal",
        "worktree/vex/graphvex/meld/shader/meld_scene3d.metal",
        "shader/meld_scene3d.metal",
        "/Users/vexgraph/~v/worktree/vex/graphvex/meld/shader/meld_scene3d.metal"
    };
    for (u32 i = 0u; i < 4u; i++) {
        u32 id = Graphics_registerCompute(gfx, paths[i], entryName);
        if (id != 0u)
            return id;
    }
    return 0u;
}

private u32 meldGpuRegisterMeshEntry(Graphics gfx, string entryPair)
{
    if (!gfx.pointer || gfx.pointer == FREED || !entryPair)
        return 0u;

    static const string paths[4] = {
        "vex/graphvex/meld/shader/meld_scene3d.metal",
        "worktree/vex/graphvex/meld/shader/meld_scene3d.metal",
        "shader/meld_scene3d.metal",
        "/Users/vexgraph/~v/worktree/vex/graphvex/meld/shader/meld_scene3d.metal"
    };
    for (u32 i = 0u; i < 4u; i++) {
        u32 id = Graphics_registerMeshRender(gfx, paths[i], entryPair);
        if (id != 0u)
            return id;
    }
    return 0u;
}

;;SETTER
static fn meldVertexSet(MeldVertex *v, f32 px, f32 py, f32 pz, f32 meshId,
                        f32 nx, f32 ny, f32 nz, f32 matKind,
                        f32 r, f32 g, f32 b, f32 rough)
{
    if (!v)
        return;

    (*v).posMesh[0] = px;
    (*v).posMesh[1] = py;
    (*v).posMesh[2] = pz;
    (*v).posMesh[3] = meshId;

    (*v).normalMat[0] = nx;
    (*v).normalMat[1] = ny;
    (*v).normalMat[2] = nz;
    (*v).normalMat[3] = matKind;

    (*v).colorRough[0] = r;
    (*v).colorRough[1] = g;
    (*v).colorRough[2] = b;
    (*v).colorRough[3] = rough;
}

static fn meldAppendQuad(MeldVertex *verts, u32 *vCount,
                         u32 *indices, u32 *iCount,
                         vec3f p0, vec3f p1, vec3f p2, vec3f p3,
                         vec3f n, f32 meshId, f32 matKind,
                         f32 r, f32 g, f32 b, f32 rough)
{
    u32 base = *vCount;
    meldVertexSet(&verts[base + 0u], vec3f_x(p0), vec3f_y(p0), vec3f_z(p0), meshId,
                  vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r, g, b, rough);
    meldVertexSet(&verts[base + 1u], vec3f_x(p1), vec3f_y(p1), vec3f_z(p1), meshId,
                  vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r, g, b, rough);
    meldVertexSet(&verts[base + 2u], vec3f_x(p2), vec3f_y(p2), vec3f_z(p2), meshId,
                  vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r, g, b, rough);
    meldVertexSet(&verts[base + 3u], vec3f_x(p3), vec3f_y(p3), vec3f_z(p3), meshId,
                  vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r, g, b, rough);
    *vCount = base + 4u;

    u32 ib = *iCount;
    indices[ib + 0u] = base + 0u;
    indices[ib + 1u] = base + 1u;
    indices[ib + 2u] = base + 2u;
    indices[ib + 3u] = base + 0u;
    indices[ib + 4u] = base + 2u;
    indices[ib + 5u] = base + 3u;
    *iCount = ib + 6u;
}

static fn meldAppendOctahedron(MeldVertex *verts, u32 *vCount,
                               u32 *indices, u32 *iCount,
                               f32 radius, f32 meshId, f32 matKind,
                               f32 r, f32 g, f32 b, f32 rough)
{
    static const f32 pts[6][3] = {
        {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
        {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
    };
    static const u32 faces[8][3] = {
        { 2u, 4u, 0u }, { 2u, 0u, 5u }, { 2u, 5u, 1u }, { 2u, 1u, 4u },
        { 3u, 0u, 4u }, { 3u, 5u, 0u }, { 3u, 1u, 5u }, { 3u, 4u, 1u }
    };

    for (u32 f = 0u; f < 8u; f++) {
        u32 a = faces[f][0];
        u32 bIdx = faces[f][1];
        u32 c = faces[f][2];
        vec3f p0 = vec3f_3(pts[a][0] * radius, pts[a][1] * radius, pts[a][2] * radius);
        vec3f p1 = vec3f_3(pts[bIdx][0] * radius, pts[bIdx][1] * radius, pts[bIdx][2] * radius);
        vec3f p2 = vec3f_3(pts[c][0] * radius, pts[c][1] * radius, pts[c][2] * radius);

        vec3f e1 = vec3f_sub(p1, p0);
        vec3f e2 = vec3f_sub(p2, p0);
        vec3f n = vec3f_normalize(vec3f_cross(e1, e2));
        vec3f centroid = vec3f_add(vec3f_add(p0, p1), p2);
        if (vec3f_dot(n, centroid) < 0.0f) {
            vec3f tmp = p1;
            p1 = p2;
            p2 = tmp;
            n = vec3f_3(-vec3f_x(n), -vec3f_y(n), -vec3f_z(n));
        }

        f32 shade = (f % 2u == 0u) ? 1.0f : 0.86f;
        u32 base = *vCount;
        meldVertexSet(&verts[base + 0u], vec3f_x(p0), vec3f_y(p0), vec3f_z(p0), meshId,
                      vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r * shade, g * shade, b * shade, rough);
        meldVertexSet(&verts[base + 1u], vec3f_x(p1), vec3f_y(p1), vec3f_z(p1), meshId,
                      vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r * shade, g * shade, b * shade, rough);
        meldVertexSet(&verts[base + 2u], vec3f_x(p2), vec3f_y(p2), vec3f_z(p2), meshId,
                      vec3f_x(n), vec3f_y(n), vec3f_z(n), matKind, r * shade, g * shade, b * shade, rough);
        *vCount = base + 3u;

        u32 ib = *iCount;
        indices[ib + 0u] = base + 0u;
        indices[ib + 1u] = base + 1u;
        indices[ib + 2u] = base + 2u;
        *iCount = ib + 3u;
    }
}

static fn meldGpuBuildStaticMesh(MeldVertex *verts, u32 *indices,
                                 u32 *outVertCount, u32 *outIndexCount)
{
    u32 vc = 0u;
    u32 ic = 0u;

    f32 gExtent = 14.0f;
    f32 gY = -1.35f;
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3(-gExtent, gY, -gExtent),
                   vec3f_3(-gExtent, gY,  gExtent),
                   vec3f_3( gExtent, gY,  gExtent),
                   vec3f_3( gExtent, gY, -gExtent),
                   vec3f_3(0.0f, 1.0f, 0.0f),
                   0.0f, 0.0f, 0.022f, 0.032f, 0.054f, 0.42f);

    f32 h = 0.75f;
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3(-h, -h,  h), vec3f_3( h, -h,  h),
                   vec3f_3( h,  h,  h), vec3f_3(-h,  h,  h),
                   vec3f_3(0.0f, 0.0f, 1.0f),
                   1.0f, 1.0f, 0.14f, 0.48f, 0.88f, 0.24f);
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3( h, -h, -h), vec3f_3(-h, -h, -h),
                   vec3f_3(-h,  h, -h), vec3f_3( h,  h, -h),
                   vec3f_3(0.0f, 0.0f, -1.0f),
                   1.0f, 1.0f, 0.72f, 0.22f, 0.56f, 0.24f);
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3( h, -h,  h), vec3f_3( h, -h, -h),
                   vec3f_3( h,  h, -h), vec3f_3( h,  h,  h),
                   vec3f_3(1.0f, 0.0f, 0.0f),
                   1.0f, 1.0f, 0.12f, 0.68f, 0.58f, 0.24f);
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3(-h, -h, -h), vec3f_3(-h, -h,  h),
                   vec3f_3(-h,  h,  h), vec3f_3(-h,  h, -h),
                   vec3f_3(-1.0f, 0.0f, 0.0f),
                   1.0f, 1.0f, 0.86f, 0.42f, 0.18f, 0.24f);
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3(-h,  h,  h), vec3f_3( h,  h,  h),
                   vec3f_3( h,  h, -h), vec3f_3(-h,  h, -h),
                   vec3f_3(0.0f, 1.0f, 0.0f),
                   1.0f, 1.0f, 0.28f, 0.64f, 0.96f, 0.20f);
    meldAppendQuad(verts, &vc, indices, &ic,
                   vec3f_3(-h, -h, -h), vec3f_3( h, -h, -h),
                   vec3f_3( h, -h,  h), vec3f_3(-h, -h,  h),
                   vec3f_3(0.0f, -1.0f, 0.0f),
                   1.0f, 1.0f, 0.20f, 0.26f, 0.42f, 0.32f);

    meldAppendOctahedron(verts, &vc, indices, &ic,
                         1.0f, 2.0f, 2.0f, 0.24f, 0.82f, 0.96f, 0.16f);

    for (u32 i = 0u; i < MELD_LIGHT_COUNT; i++) {
        meldAppendOctahedron(verts, &vc, indices, &ic,
                             0.085f, (f32) (16u + i), 3.0f, 1.0f, 1.0f, 1.0f, 0.1f);
    }

    *outVertCount = vc;
    *outIndexCount = ic;
}

static mat4f meldBuildLookAt(vec3f eye, vec3f right, vec3f up, vec3f forward)
{
    f32 tx = -vec3f_dot(right, eye);
    f32 ty = -vec3f_dot(up, eye);
    f32 tz = vec3f_dot(forward, eye);

    vec4f c0 = vec4f_4(vec3f_x(right), vec3f_x(up), -vec3f_x(forward), 0.0f);
    vec4f c1 = vec4f_4(vec3f_y(right), vec3f_y(up), -vec3f_y(forward), 0.0f);
    vec4f c2 = vec4f_4(vec3f_z(right), vec3f_z(up), -vec3f_z(forward), 0.0f);
    vec4f c3 = vec4f_4(tx, ty, tz, 1.0f);
    return mat4f_4(c0, c1, c2, c3);
}

static mat4f meldBuildPerspectiveMetal(f32 fovRad, f32 aspect, f32 nearP, f32 farP)
{
    f32 f = 1.0f / tanf(fovRad * 0.5f);
    f32 denom = nearP - farP;
    vec4f c0 = vec4f_4(f / aspect, 0.0f, 0.0f, 0.0f);
    vec4f c1 = vec4f_4(0.0f, f, 0.0f, 0.0f);
    vec4f c2 = vec4f_4(0.0f, 0.0f, farP / denom, -1.0f);
    vec4f c3 = vec4f_4(0.0f, 0.0f, (farP * nearP) / denom, 0.0f);
    return mat4f_4(c0, c1, c2, c3);
}

;;SETTER
static fn meldPointLightSet(MeldPointLight *lt, f32 x, f32 y, f32 z, f32 radius,
                            f32 r, f32 g, f32 b, f32 intensity)
{
    if (!lt)
        return;

    (*lt).posRadius[0] = x;
    (*lt).posRadius[1] = y;
    (*lt).posRadius[2] = z;
    (*lt).posRadius[3] = radius;
    (*lt).colorIntensity[0] = r;
    (*lt).colorIntensity[1] = g;
    (*lt).colorIntensity[2] = b;
    (*lt).colorIntensity[3] = intensity;
}

;;SETTER
static fn sceneUniformSetHeader(MeldSceneUniform *u, u32 width, u32 height,
                                u32 strideBytes, u32 flags, u32 frameId,
                                u32 lightCount, u32 gbufferOffsetBytes,
                                vec3f eye, f32 tanHalfFov, f32 aspect,
                                f32 spinRad, mat4f viewProj, mat4f viewMat,
                                mat4f cubeModel, mat4f octModel)
{
    if (!u)
        return;

    (*u).width = width;
    (*u).height = height;
    (*u).strideBytes = strideBytes;
    (*u).flags = flags;
    (*u).frameId = frameId;
    (*u).lightCount = lightCount;
    (*u).gbufferOffsetBytes = gbufferOffsetBytes;
    (*u).pad0 = 0u;

    (*u).camPos[0] = vec3f_x(eye);
    (*u).camPos[1] = vec3f_y(eye);
    (*u).camPos[2] = vec3f_z(eye);
    (*u).camPos[3] = MELD_GPU_NEAR_PLANE;

    (*u).camParams[0] = tanHalfFov;
    (*u).camParams[1] = aspect;
    (*u).camParams[2] = MELD_GPU_FAR_PLANE;
    (*u).camParams[3] = spinRad;

    f32 vpBuf[16];
    f32 vmBuf[16];
    f32 cmBuf[16];
    f32 omBuf[16];
    memcpy(vpBuf, &viewProj, sizeof(mat4f));
    memcpy(vmBuf, &viewMat, sizeof(mat4f));
    memcpy(cmBuf, &cubeModel, sizeof(mat4f));
    memcpy(omBuf, &octModel, sizeof(mat4f));
    for (u32 i = 0u; i < 16u; i++) {
        (*u).viewProj[i] = vpBuf[i];
        (*u).viewMat[i] = vmBuf[i];
        (*u).cubeModel[i] = cmBuf[i];
        (*u).octModel[i] = omBuf[i];
    }
}

;;GETTER
static MeldPointLight *sceneUniformLightAt(MeldSceneUniform *u, u32 idx)
{
    if (!u || idx >= MELD_LIGHT_COUNT)
        return nullptr;

    return &(*u).lights[idx];
}

static fn meldGpuBuildUniform(MeldSceneUniform *out, u32 width, u32 height,
                              u32 strideBytes, u32 frameId, u32 gbufferOffsetBytes,
                              const MeldSceneParams *params)
{
    if (!out)
        return;

    MeldSceneParams defP = MeldSceneParams();
    MeldSceneParams p = params ? *params : defP;

    f32 yawRad = p.yawDeg * (MELD_GPU_PI / 180.0f);
    f32 pitchRad = p.pitchDeg * (MELD_GPU_PI / 180.0f);
    f32 dist = (isfinite(p.distance) && p.distance >= 1.5f) ? p.distance : 4.6f;

    f32 cosP = cosf(pitchRad);
    vec3f eye = vec3f_3(dist * cosP * sinf(yawRad),
                        dist * sinf(pitchRad),
                        dist * cosP * cosf(yawRad));
    vec3f forward = vec3f_normalize(vec3f_3(-vec3f_x(eye), -vec3f_y(eye), -vec3f_z(eye)));
    vec3f worldUp = vec3f_3(0.0f, 1.0f, 0.0f);
    vec3f right = vec3f_normalize(vec3f_cross(forward, worldUp));
    vec3f up = vec3f_cross(right, forward);

    f32 fov = (isfinite(p.fovRad) && p.fovRad > 0.1f && p.fovRad < 3.0f)
        ? p.fovRad : MELD_GPU_DEFAULT_FOV;
    f32 tanHalfFov = tanf(fov * 0.5f);
    f32 aspect = height > 0u ? ((f32) width / (f32) height) : 1.0f;

    mat4f viewMat = meldBuildLookAt(eye, right, up, forward);
    mat4f projMat = meldBuildPerspectiveMetal(fov, aspect, MELD_GPU_NEAR_PLANE, MELD_GPU_FAR_PLANE);
    mat4f viewProj = mat4f_multiply(projMat, viewMat);

    vec3f cubeAxis = vec3f_normalize(vec3f_3(0.35f, 1.0f, 0.2f));
    Transform cubeXf = Transform_3(vec3f_0(), quat32_2(cubeAxis, p.spinAngleRad),
                                   vec3f_3(1.1f, 1.1f, 1.1f));
    mat4f cubeModel = Transform_toMat4(&cubeXf);

    vec3f octAxis = vec3f_normalize(vec3f_3(-0.4f, 0.85f, 0.6f));
    Transform octXf = Transform_3(vec3f_0(), quat32_2(octAxis, -p.spinAngleRad * 1.65f),
                                  vec3f_3(0.62f, 0.85f, 0.62f));
    mat4f octModel = Transform_toMat4(&octXf);

    u32 flags = (p.wireframe ? 1u : 0u) |
                ((p.pipeline == MELD_PIPELINE_CLUSTERED_DEFERRED) ? 2u : 0u);

    sceneUniformSetHeader(out, width, height, strideBytes, flags, frameId,
                          MELD_LIGHT_COUNT, gbufferOffsetBytes, eye,
                          tanHalfFov, aspect, p.spinAngleRad,
                          viewProj, viewMat, cubeModel, octModel);

    static const f32 palette[8][3] = {
        { 0.18f, 0.82f, 1.00f }, { 1.00f, 0.28f, 0.62f },
        { 0.25f, 0.95f, 0.58f }, { 1.00f, 0.68f, 0.18f },
        { 0.64f, 0.36f, 1.00f }, { 0.16f, 0.62f, 1.00f },
        { 1.00f, 0.32f, 0.28f }, { 0.92f, 0.94f, 0.32f }
    };

    for (u32 i = 0u; i < MELD_LIGHT_COUNT; i++) {
        f32 ring = (i < 8u) ? 2.45f : 3.85f;
        f32 speed = (i < 8u) ? 0.72f : -0.45f;
        f32 baseAngle = ((f32) (i % 8u) / 8.0f) * (MELD_GPU_PI * 2.0f);
        f32 angle = baseAngle + p.spinAngleRad * speed;
        f32 lx = ring * cosf(angle);
        f32 lz = ring * sinf(angle);
        f32 ly = ((i < 8u) ? 0.35f : -0.45f) + 0.65f * sinf(p.spinAngleRad * 1.25f + (f32) i * 0.8f);
        f32 radius = (i < 8u) ? 3.8f : 4.6f;
        u32 ci = i % 8u;
        meldPointLightSet(sceneUniformLightAt(out, i), lx, ly, lz, radius,
                          palette[ci][0], palette[ci][1], palette[ci][2], 3.2f);
    }
}

private fn meldGpuSoftwareFallback(ImagePool pool, const GraphicsImage *img)
{
    if (!pool.pointer || pool.pointer == FREED || !img || !GraphicsImage_isValid(img))
        return;

    u8 *px = (u8*) ImageMemory_map(pool, GraphicsImage_data(img));
    if (!px)
        return;

    u32 w = GraphicsImage_width(img);
    u32 h = GraphicsImage_height(img);
    u32 stride = GraphicsImage_strideBytes(img);
    for (u32 y = 0u; y < h; y++) {
        u8 *row = px + (bytes) y * (bytes) stride;
        u8 b = (u8) (28u + (y * 16u) / (h > 0u ? h : 1u));
        for (u32 x = 0u; x < w; x++) {
            row[x * 4u + 0u] = 12u;
            row[x * 4u + 1u] = 19u;
            row[x * 4u + 2u] = b;
            row[x * 4u + 3u] = 255u;
        }
    }
}

;;CONSTRUCTOR
MeldSceneGpu MeldSceneGpu_3(MeldView *view, u32 width, u32 height)
{
    MeldSceneGpu empty;
    empty.id = 0u;
    empty.pointer = nullptr;

    if (!view)
        return empty;

    u32 safeW = width;
    u32 safeH = height;
    if (safeW < MELD_GPU_MIN_DIM)
        safeW = MELD_GPU_MIN_DIM;

    if (safeH < MELD_GPU_MIN_DIM)
        safeH = MELD_GPU_MIN_DIM;

    if (safeW > MELD_GPU_MAX_DIM)
        safeW = MELD_GPU_MAX_DIM;

    if (safeH > MELD_GPU_MAX_DIM)
        safeH = MELD_GPU_MAX_DIM;

    bytes clusterBytes = (bytes) MELD_CLUSTER_ALIGNED_BYTES;
    bytes gbufferBytes = (bytes) safeW * (bytes) safeH * sizeof(MeldGBufferPixel);
    bytes sceneDataBytes = clusterBytes + gbufferBytes;
    u32 sceneDataRows = (u32) ((sceneDataBytes + 4095u) / 4096u);
    bytes allocSceneBytes = (bytes) sceneDataRows * 4096u;

    bytes slabBytes = allocSceneBytes + (2u * 1024u * 1024u);
    if (slabBytes < (8u * 1024u * 1024u))
        slabBytes = 8u * 1024u * 1024u;

    ImagePool pool = ImagePool(slabBytes);
    if (!pool.pointer || pool.pointer == FREED)
        return empty;

    ImageArena arena = ImageArena(pool, IMAGE_MEMORY_SHARED, 0u);
    if (!arena.pointer || arena.pointer == FREED) {
        ImagePool_destroy(&pool);
        return empty;
    }

    Graphics gfx = Graphics(pool);
    if (!gfx.pointer || gfx.pointer == FREED) {
        ImageArena_destroy(&arena);
        ImagePool_destroy(&pool);
        return empty;
    }

    vthread gpuLane = vthread(gfx, VTHREAD_ROLE_MELD, "meld.scene3d.gpu");
    if (!gpuLane.pointer || gpuLane.pointer == FREED) {
        Graphics_destroy(&gfx);
        ImageArena_destroy(&arena);
        ImagePool_destroy(&pool);
        return empty;
    }

    MeldSceneGpuData *data = (MeldSceneGpuData*) MemoryArena_alloc(
        Meld_arena(), TYPE_BYTE_ARRAY, sizeof(MeldSceneGpuData));
    if (!data) {
        vthread_destroy(&gpuLane);
        Graphics_destroy(&gfx);
        ImageArena_destroy(&arena);
        ImagePool_destroy(&pool);
        return empty;
    }
    memset(data, 0, sizeof(MeldSceneGpuData));
    MeldSceneGpu gpu;
    gpu.id = TYPE_BYTE_ARRAY;
    gpu.pointer = data;

    sceneGpuSetCore(gpu, view, pool, arena, gfx, gpuLane, safeW, safeH);

    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        slotCtxSetFields(sceneGpuSlotCtxAt(gpu, i), gpu, i);
        GraphicsCompute gc = GraphicsCompute(gpuLane, meldOnSlotCompleted,
                                             sceneGpuSlotCtxAt(gpu, i));
        vpointer uAddr = ImageArena_alloc(arena, sizeof(MeldSceneUniform), 32u);
        if (!gc.pointer || gc.pointer == FREED || uAddr == 0u) {
            if (uAddr != 0u)
                ImageArena_free(arena, uAddr);
            GraphicsCompute_destroy(&gc);
            MeldSceneGpu_destroy(&gpu);
            return empty;
        }
        sceneGpuSetSlotPassAt(gpu, i, gc);
        sceneGpuSetUniformAddrAt(gpu, i, uAddr);
        sceneGpuSetSlotInFlightAt(gpu, i, false);
    }

    MeldVertex verts[MELD_STATIC_MAX_VERTS];
    u32 indices[MELD_STATIC_MAX_INDICES];
    u32 vertCount = 0u;
    u32 indexCount = 0u;
    meldGpuBuildStaticMesh(verts, indices, &vertCount, &indexCount);

    bytes vertBytes = (bytes) vertCount * sizeof(MeldVertex);
    bytes idxBytes = (bytes) indexCount * sizeof(u32);
    vpointer vertexAddr = ImageArena_alloc(arena, vertBytes, 32u);
    vpointer indexAddr = ImageArena_alloc(arena, idxBytes, 32u);
    GraphicsImage sceneDataImg = GraphicsImage(gfx, arena, 1024u, sceneDataRows, PIXEL_FORMAT_RGBA8_UNORM);
    if (vertexAddr == 0u || indexAddr == 0u || !GraphicsImage_isValid(&sceneDataImg)) {
        if (GraphicsImage_isValid(&sceneDataImg))
            ImageArena_free(arena, GraphicsImage_data(&sceneDataImg));
        ImageArena_free(arena, indexAddr);
        ImageArena_free(arena, vertexAddr);
        MeldSceneGpu_destroy(&gpu);
        return empty;
    }

    (discard) ImageMemory_write(pool, vertexAddr, verts, vertBytes);
    (discard) ImageMemory_write(pool, indexAddr, indices, idxBytes);

    vpointer sceneDataAddr = GraphicsImage_data(&sceneDataImg);
    vpointer gbufferAddr = sceneDataAddr + (vpointer) clusterBytes;
    sceneGpuSetBuffers(gpu, vertexAddr, indexAddr, sceneDataAddr,
                       gbufferAddr, clusterBytes, gbufferBytes, sceneDataImg,
                       vertCount, indexCount);

    u32 clusterId = meldGpuRegisterComputeEntry(gfx, "meld_cluster_cull");
    u32 forwardId = meldGpuRegisterMeshEntry(gfx, "meld_forward_vert:meld_forward_frag");
    u32 zprepassId = meldGpuRegisterMeshEntry(gfx, "meld_zprepass_vert:meld_zprepass_frag");
    u32 gbufferId = meldGpuRegisterMeshEntry(gfx, "meld_gbuffer_vert:meld_gbuffer_frag");
    u32 deferredId = meldGpuRegisterComputeEntry(gfx, "meld_deferred_shade");
    sceneGpuSetShaders(gpu, clusterId, forwardId, zprepassId, gbufferId, deferredId);

    SceneImageRing *ring = MeldView_ring(view);
    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        GraphicsImage slotImg = GraphicsImage(gfx, arena, safeW, safeH, PIXEL_FORMAT_RGBA8_UNORM);
        if (!GraphicsImage_isValid(&slotImg)) {
            MeldSceneGpu_destroy(&gpu);
            return empty;
        }
        SceneImage_setImage(SceneImageRing_slot(ring, i), slotImg);
    }

    return gpu;
}

;;DECONSTRUCT
fn MeldSceneGpu_destroy(MeldSceneGpu *gpu)
{
    if (!gpu)
        return;

    MeldSceneGpu handle = *gpu;
    if (!handle.pointer || handle.pointer == FREED)
        return;

    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        GraphicsCompute gc = sceneGpuSlotPassAt(handle, i);
        if (gc.pointer && gc.pointer != FREED) {
            (discard) GraphicsCompute_waitFence(gc, MELD_GPU_FENCE_TIMEOUT_MS);
            GraphicsCompute_setHostFn(gc, nullptr, nullptr);
        }
    }

    MeldView *view = sceneGpuViewField(handle);
    ImageArena arena = sceneGpuArenaField(handle);
    Graphics gfx = sceneGpuGfxField(handle);
    ImagePool pool = sceneGpuPoolMut(handle);
    vthread gpuLane = sceneGpuLaneField(handle);

    GraphicsCompute emptyGc;
    emptyGc.id = 0u;
    emptyGc.pointer = nullptr;
    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        GraphicsCompute gc = sceneGpuSlotPassAt(handle, i);
        GraphicsCompute_destroy(&gc);
        sceneGpuSetSlotPassAt(handle, i, emptyGc);
    }
    vthread_destroy(&gpuLane);

    if (view && arena.pointer && arena.pointer != FREED) {
        SceneImageRing *ring = MeldView_ring(view);
        for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
            SceneImage *slot = SceneImageRing_slot(ring, i);
            const GraphicsImage *img = SceneImage_image(slot);
            if (img && GraphicsImage_isValid(img))
                ImageArena_free(arena, GraphicsImage_data(img));
            SceneImage_setImage(slot, GraphicsImage());
        }
    }

    if (arena.pointer && arena.pointer != FREED) {
        if (sceneGpuSceneDataAddrField(handle) != 0u)
            ImageArena_free(arena, sceneGpuSceneDataAddrField(handle));
        if (sceneGpuIndexAddrField(handle) != 0u)
            ImageArena_free(arena, sceneGpuIndexAddrField(handle));
        if (sceneGpuVertexAddrField(handle) != 0u)
            ImageArena_free(arena, sceneGpuVertexAddrField(handle));
        for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
            vpointer uAddr = sceneGpuUniformAddrAt(handle, i);
            if (uAddr != 0u)
                ImageArena_free(arena, uAddr);
        }
    }

    if (gfx.pointer && gfx.pointer != FREED)
        Graphics_destroy(&gfx);

    if (arena.pointer && arena.pointer != FREED)
        ImageArena_destroy(&arena);

    if (pool.pointer && pool.pointer != FREED)
        ImagePool_destroy(&pool);

    Object_free(*gpu);
}

;;GETTER
static u32 sceneSlotRefCountField(const SceneImage *s)
{
    if (!s)
        return 0u;

    return (*s).refCount;
}

;;GETTER
static u32 sceneRingNewestSlotField(const SceneImageRing *ring)
{
    if (!ring)
        return 0u;

    return (*ring).newestSlot;
}

private u32 meldGpuSelectSlotLocked(MeldSceneGpu gpu, SceneImageRing *ring)
{
    u32 preferred = SceneImageRing_selectWriteSlot(ring);
    if (!sceneGpuSlotInFlightAt(gpu, preferred))
        return preferred;

    u32 newest = sceneRingNewestSlotField(ring);
    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        SceneImage *s = SceneImageRing_slot(ring, i);
        if (s && sceneSlotRefCountField(s) == 0u && i != newest &&
            !sceneGpuSlotInFlightAt(gpu, i)) {
            return i;
        }
    }
    return preferred;
}

u64 MeldSceneGpu_render(MeldSceneGpu gpu, const MeldSceneParams *params)
{
    if (!gpu.pointer || gpu.pointer == FREED)
        return 0u;

    MeldView *view = sceneGpuViewField(gpu);
    Graphics gfx = sceneGpuGfxField(gpu);
    ImagePool pool = MeldSceneGpu_pool(gpu);
    if (!view || !gfx.pointer || gfx.pointer == FREED || !pool.pointer || pool.pointer == FREED)
        return 0u;

    SceneImageRing *ring = MeldView_ring(view);
    SpinLock *lock = sceneGpuRingLockPtr(gpu);

    SpinLock_lock(lock);
    u32 slotIdx = meldGpuSelectSlotLocked(gpu, ring);
    bool wasInFlight = sceneGpuSlotInFlightAt(gpu, slotIdx);
    SceneImage *slot = SceneImageRing_slot(ring, slotIdx);
    const GraphicsImage *slotImgPtr = SceneImage_image(slot);
    GraphicsImage targetImg = slotImgPtr ? *slotImgPtr : GraphicsImage();
    bool firstFrame = (sceneGpuLatestVerField(gpu) == 0u);
    SpinLock_unlock(lock);

    if (!GraphicsImage_isValid(&targetImg))
        return 0u;

    GraphicsCompute slotPass = sceneGpuSlotPassAt(gpu, slotIdx);
    vpointer uAddr = sceneGpuUniformAddrAt(gpu, slotIdx);
    if (!slotPass.pointer || slotPass.pointer == FREED || uAddr == 0u)
        return 0u;

    if (wasInFlight)
        (discard) GraphicsCompute_waitFence(slotPass, MELD_GPU_FENCE_TIMEOUT_MS);

    u32 w = GraphicsImage_width(&targetImg);
    u32 h = GraphicsImage_height(&targetImg);
    u32 stride = GraphicsImage_strideBytes(&targetImg);
    u32 clusterId = sceneGpuClusterShaderField(gpu);
    u32 forwardId = sceneGpuForwardShaderField(gpu);
    u32 zprepassId = sceneGpuZPrepassShaderField(gpu);
    u32 gbufferId = sceneGpuGBufferShaderField(gpu);
    u32 deferredId = sceneGpuDeferredShaderField(gpu);

    MeldRenderPipeline reqPipe = sceneParamsPipelineField(params);
    bool useDeferred = (reqPipe == MELD_PIPELINE_CLUSTERED_DEFERRED);
    bool forwardReady = (clusterId != 0u && forwardId != 0u);
    bool deferredReady = (clusterId != 0u && zprepassId != 0u && gbufferId != 0u &&
                          deferredId != 0u);

    if ((!useDeferred && forwardReady) || (useDeferred && deferredReady)) {
        u32 nextFrameId = sceneGpuFrameCounterField(gpu) + 1u;
        if (nextFrameId == 0u)
            nextFrameId = 1u;

        sceneGpuSetFrameCounterField(gpu, nextFrameId);

        MeldSceneUniform u;
        memset(&u, 0, sizeof(MeldSceneUniform));
        meldGpuBuildUniform(&u, w, h, stride, nextFrameId,
                            (u32) sceneGpuClusterBytesField(gpu), params);
        if (!ImageMemory_write(pool, uAddr, &u, sizeof(MeldSceneUniform)))
            return 0u;

        GraphicsImage *sceneDataImg = sceneGpuSceneDataImgMut(gpu);
        bool wireframe = sceneParamsWireframeField(params);
        u32 wireFlag = wireframe ? GRAPHICS_MESH_WIREFRAME : 0u;

        vfn frameVfn = GraphicsCompute_vfn(slotPass);
        vfn_reset(frameVfn);
        vfn_setTarget(frameVfn, GraphicsImage_image(sceneDataImg));
        if (!vfn_dispatch(frameVfn, clusterId, nullptr,
                          MELD_CLUSTER_X, MELD_CLUSTER_Y * MELD_CLUSTER_Z, 1u,
                          uAddr, sizeof(MeldSceneUniform))) {
            return 0u;
        }

        vfn_setTarget(frameVfn, GraphicsImage_image(&targetImg));
        if (!useDeferred) {
            if (!vfn_clear(frameVfn, ColorRGBA_pack(11u, 15u, 26u, 255u)))
                return 0u;

            u32 fwdFlags = GRAPHICS_MESH_CLEAR_DEPTH | GRAPHICS_MESH_DEPTH_TEST |
                           GRAPHICS_MESH_DEPTH_WRITE | GRAPHICS_MESH_CULL_BACK | wireFlag;
            if (!vfn_drawMesh(frameVfn, forwardId,
                              sceneGpuVertexAddrField(gpu), sceneGpuVertexCountField(gpu),
                              sceneGpuIndexAddrField(gpu), sceneGpuIndexCountField(gpu),
                              uAddr, sizeof(MeldSceneUniform),
                              sceneGpuSceneDataAddrField(gpu), sceneGpuClusterBytesField(gpu),
                              fwdFlags)) {
                return 0u;
            }
        } else {
            u32 zFlags = GRAPHICS_MESH_CLEAR_DEPTH | GRAPHICS_MESH_DEPTH_TEST |
                         GRAPHICS_MESH_DEPTH_WRITE | GRAPHICS_MESH_CULL_BACK |
                         GRAPHICS_MESH_NO_COLOR | wireFlag;
            u32 gFlags = GRAPHICS_MESH_DEPTH_TEST | GRAPHICS_MESH_CULL_BACK |
                         GRAPHICS_MESH_NO_COLOR | wireFlag;
            if (!vfn_drawMesh(frameVfn, zprepassId,
                              sceneGpuVertexAddrField(gpu), sceneGpuVertexCountField(gpu),
                              sceneGpuIndexAddrField(gpu), sceneGpuIndexCountField(gpu),
                              uAddr, sizeof(MeldSceneUniform),
                              0u, 0u, zFlags)) {
                return 0u;
            }
            if (!vfn_drawMesh(frameVfn, gbufferId,
                              sceneGpuVertexAddrField(gpu), sceneGpuVertexCountField(gpu),
                              sceneGpuIndexAddrField(gpu), sceneGpuIndexCountField(gpu),
                              uAddr, sizeof(MeldSceneUniform),
                              sceneGpuGBufferAddrField(gpu), sceneGpuGBufferBytesField(gpu),
                              gFlags)) {
                return 0u;
            }
            if (!vfn_dispatch(frameVfn, deferredId, GraphicsImage_image(sceneDataImg),
                              w, h, 1u, uAddr, sizeof(MeldSceneUniform))) {
                return 0u;
            }
        }

        SpinLock_lock(lock);
        sceneGpuSetSlotInFlightAt(gpu, slotIdx, true);
        SpinLock_unlock(lock);

        if (GraphicsCompute_execute(slotPass) == 0u) {
            SpinLock_lock(lock);
            sceneGpuSetSlotInFlightAt(gpu, slotIdx, false);
            SpinLock_unlock(lock);
            return 0u;
        }

        if (firstFrame)
            (discard) GraphicsCompute_waitFence(slotPass, MELD_GPU_FENCE_TIMEOUT_MS);

        SpinLock_lock(lock);
        u64 ver = sceneGpuLatestVerField(gpu);
        SpinLock_unlock(lock);
        return ver > 0u ? ver : 1u;
    }

    meldGpuSoftwareFallback(pool, &targetImg);
    SpinLock_lock(lock);
    u64 ver = SceneImageRing_publishSlot(ring, slotIdx);
    if (ver > sceneGpuLatestVerField(gpu))
        sceneGpuSetLatestVerField(gpu, ver);
    SpinLock_unlock(lock);
    return ver;
}

const SceneImage *MeldSceneGpu_acquireNewest(MeldSceneGpu gpu)
{
    if (!gpu.pointer || gpu.pointer == FREED)
        return nullptr;

    MeldView *view = sceneGpuViewField(gpu);
    if (!view)
        return nullptr;

    SpinLock *lock = sceneGpuRingLockPtr(gpu);
    SpinLock_lock(lock);
    const SceneImage *newest = SceneImageRing_acquireNewest(MeldView_ring(view));
    SpinLock_unlock(lock);
    return newest;
}

fn MeldSceneGpu_release(MeldSceneGpu gpu, const SceneImage *acquired)
{
    if (!gpu.pointer || gpu.pointer == FREED || !acquired)
        return;

    MeldView *view = sceneGpuViewField(gpu);
    if (!view)
        return;

    SpinLock *lock = sceneGpuRingLockPtr(gpu);
    SpinLock_lock(lock);
    SceneImageRing_release(MeldView_ring(view), acquired);
    SpinLock_unlock(lock);
}

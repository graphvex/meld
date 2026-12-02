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
 * Hardware-accelerated GPU 3D scene renderer owned by meld. Allocates its own
 * isolated ImagePool (ScenePool), ImageArena (SceneArena), dedicated Graphics
 * context (independent GPU command queue), and 3 pre-allocated SceneImageRing
 * textures at fixed full monitor glass resolution so resize never reallocates
 * GPU buffers and Thread 0 never runs CPU triangle rasterization.
 *
 * Consumers attach MeldSceneGpu_pool() once via Graphics_attachPool and sample
 * the newest published SceneImage zero-copy via middle-center scissoring.
 * ============================================================================
 */

;;OVERVIEW
/**
 * ============================================================================
 * CLASS: MeldSceneGpu (render/scene_gpu.c)
 * ============================================================================
 * Dedicated GPU compute 3D renderer over meld's 3-slot SceneImageRing.
 *
 * --CONSTANTS----------------------------
 * private  const f32 MELD_GPU_PI             pi constant
 * private  const f32 MELD_GPU_DEFAULT_FOV    60 degree vertical FOV in radians
 * private  const u32 MELD_GPU_MIN_DIM        minimum dimension (2 px)
 * private  const u32 MELD_GPU_MAX_DIM        maximum dimension (4096 px)
 *
 * --FIELDS-------------------------------
 * private  MeldView   *view                  borrows MeldView, 1:1
 * private  ImagePool  *pool                  owns ImagePool, 1:1
 * private  ImageArena *arena                 owns ImageArena, 1:1
 * private  Graphics   *gfx                   owns dedicated Graphics, 1:1
 * private  u32         shaderId              compiled meld_scene3d_render ID
 * private  vpointer    uniformAddr           persistent MeldSceneUniform buffer
 * private  u32         width / height        fixed render dimensions in pixels
 * private  SpinLock    ringLock              guards atomic ring handoff
 *
 * --CONSTRUCTORS-------------------------
 * public   MeldSceneParams_0 / _6            3D camera and spin parameter values
 * public   MeldSceneGpu_3                    allocates pool, queue, 3 slots, shader
 *
 * --FUNCTIONS----------------------------
 * public   MeldSceneGpu_destroy              releases slots, Graphics, arena, pool
 * public   MeldSceneGpu_render               dispatches GPU 3D pass + publishes slot
 * public   MeldSceneGpu_acquireNewest        thread-safe non-blocking consumer acquire
 * public   MeldSceneGpu_release              thread-safe consumer slot release
 * private  meldGpuRegisterShader             loads shader/meld_scene3d.metal
 * private  meldGpuBuildUniform               populates 304B MeldSceneUniform
 * private  meldGpuSoftwareFallback           fallback gradient for software driver CI
 *
 * --GETTERS------------------------------
 * public   MeldSceneGpu_pool / width / height
 * private  sceneGpuViewField / poolField / arenaField / gfxField / shaderIdField
 * private  sceneGpuUniformAddrField / ringLockPtr
 *
 * --SETTERS------------------------------
 * private  sceneGpuSetFields / sceneParamsSetFields
 * ============================================================================
 */

static const f32 MELD_GPU_PI = 3.1415926535f;
static const f32 MELD_GPU_DEFAULT_FOV = 1.04719755f;
static const u32 MELD_GPU_MIN_DIM = 2u;
static const u32 MELD_GPU_MAX_DIM = 4096u;

;;SETTER
static fn sceneParamsSetFields(MeldSceneParams *p, f32 yawDeg, f32 pitchDeg,
                               f32 distance, f32 spinAngleRad, f32 fovRad,
                               bool wireframe)
{
    if (!p)
        return;

    (*p).yawDeg = yawDeg;
    (*p).pitchDeg = pitchDeg;
    (*p).distance = distance;
    (*p).spinAngleRad = spinAngleRad;
    (*p).fovRad = fovRad;
    (*p).wireframe = wireframe;
}

;;CONSTRUCTOR
MeldSceneParams MeldSceneParams_0()
{
    MeldSceneParams p;
    memset(&p, 0, sizeof(MeldSceneParams));
    sceneParamsSetFields(&p, 32.0f, 22.0f, 4.6f, 0.0f, MELD_GPU_DEFAULT_FOV, false);
    return p;
}

;;CONSTRUCTOR
MeldSceneParams MeldSceneParams_6(f32 yawDeg, f32 pitchDeg, f32 distance,
                                  f32 spinAngleRad, f32 fovRad, bool wireframe)
{
    MeldSceneParams p;
    memset(&p, 0, sizeof(MeldSceneParams));
    f32 safeFov = (isfinite(fovRad) && fovRad > 0.1f && fovRad < 3.0f)
        ? fovRad : MELD_GPU_DEFAULT_FOV;
    sceneParamsSetFields(&p, yawDeg, pitchDeg, distance, spinAngleRad, safeFov, wireframe);
    return p;
}

;;GETTER
static MeldView *sceneGpuViewField(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return (*gpu).view;
}

;;GETTER
static ImagePool *sceneGpuPoolMut(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return (*gpu).pool;
}

;;GETTER
static ImageArena *sceneGpuArenaField(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return (*gpu).arena;
}

;;GETTER
static Graphics *sceneGpuGfxField(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return (*gpu).gfx;
}

;;GETTER
static u32 sceneGpuShaderIdField(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return 0u;

    return (*gpu).shaderId;
}

;;GETTER
static vpointer sceneGpuUniformAddrField(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return 0u;

    return (*gpu).uniformAddr;
}

;;GETTER
static SpinLock *sceneGpuRingLockPtr(MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return &(*gpu).ringLock;
}

;;SETTER
static fn sceneGpuSetFields(MeldSceneGpu *gpu, MeldView *view, ImagePool *pool,
                            ImageArena *arena, Graphics *gfx, u32 shaderId,
                            vpointer uniformAddr, u32 width, u32 height)
{
    if (!gpu)
        return;

    (*gpu).view = view;
    (*gpu).pool = pool;
    (*gpu).arena = arena;
    (*gpu).gfx = gfx;
    (*gpu).shaderId = shaderId;
    (*gpu).uniformAddr = uniformAddr;
    (*gpu).width = width;
    (*gpu).height = height;
    memset(sceneGpuRingLockPtr(gpu), 0, sizeof(SpinLock));
}

;;GETTER
const ImagePool *MeldSceneGpu_pool(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return nullptr;

    return (*gpu).pool;
}

;;GETTER
u32 MeldSceneGpu_width(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return 0u;

    return (*gpu).width;
}

;;GETTER
u32 MeldSceneGpu_height(const MeldSceneGpu *gpu)
{
    if (!gpu)
        return 0u;

    return (*gpu).height;
}

static u32 meldGpuRegisterShader(Graphics *gfx)
{
    if (!gfx)
        return 0u;

    static const string paths[4] = {
        "vex/graphvex/meld/shader/meld_scene3d.metal",
        "worktree/vex/graphvex/meld/shader/meld_scene3d.metal",
        "shader/meld_scene3d.metal",
        "/Users/vexgraph/~v/worktree/vex/graphvex/meld/shader/meld_scene3d.metal"
    };
    for (u32 i = 0u; i < 4u; i++) {
        u32 id = Graphics_registerCompute(gfx, paths[i], "meld_scene3d_render");
        if (id != 0u)
            return id;
    }
    return 0u;
}

;;SETTER
static fn sceneUniformSet(MeldSceneUniform *u, u32 width, u32 height,
                          u32 strideBytes, u32 flags,
                          vec3f eye, vec3f right, vec3f up, vec3f forward,
                          f32 tanHalfFov, f32 aspect, f32 spinRad,
                          const vec3f cubeWorld[8], const vec3f octWorld[6])
{
    if (!u)
        return;

    (*u).width = width;
    (*u).height = height;
    (*u).strideBytes = strideBytes;
    (*u).flags = flags;

    (*u).camPos[0] = vec3f_x(eye);
    (*u).camPos[1] = vec3f_y(eye);
    (*u).camPos[2] = vec3f_z(eye);
    (*u).camPos[3] = tanHalfFov;

    (*u).camRight[0] = vec3f_x(right);
    (*u).camRight[1] = vec3f_y(right);
    (*u).camRight[2] = vec3f_z(right);
    (*u).camRight[3] = aspect;

    (*u).camUp[0] = vec3f_x(up);
    (*u).camUp[1] = vec3f_y(up);
    (*u).camUp[2] = vec3f_z(up);
    (*u).camUp[3] = -1.35f;

    (*u).camForward[0] = vec3f_x(forward);
    (*u).camForward[1] = vec3f_y(forward);
    (*u).camForward[2] = vec3f_z(forward);
    (*u).camForward[3] = spinRad;

    for (u32 i = 0u; i < 8u; i++) {
        (*u).cubeVerts[i][0] = vec3f_x(cubeWorld[i]);
        (*u).cubeVerts[i][1] = vec3f_y(cubeWorld[i]);
        (*u).cubeVerts[i][2] = vec3f_z(cubeWorld[i]);
        (*u).cubeVerts[i][3] = 2.25f;
    }

    for (u32 i = 0u; i < 6u; i++) {
        (*u).octVerts[i][0] = vec3f_x(octWorld[i]);
        (*u).octVerts[i][1] = vec3f_y(octWorld[i]);
        (*u).octVerts[i][2] = vec3f_z(octWorld[i]);
        (*u).octVerts[i][3] = 1.25f;
    }
}

static fn meldGpuBuildUniform(MeldSceneUniform *out, u32 width, u32 height,
                              u32 strideBytes, const MeldSceneParams *params)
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

    vec3f cubeAxis = vec3f_normalize(vec3f_3(0.35f, 1.0f, 0.2f));
    Transform cubeXf = Transform_3(vec3f_0(), quat32_2(cubeAxis, p.spinAngleRad),
                                   vec3f_3(1.1f, 1.1f, 1.1f));
    mat4f cubeMat = Transform_toMat4(&cubeXf);

    vec3f octAxis = vec3f_normalize(vec3f_3(-0.4f, 0.85f, 0.6f));
    Transform octXf = Transform_3(vec3f_0(), quat32_2(octAxis, -p.spinAngleRad * 1.65f),
                                  vec3f_3(0.62f, 0.85f, 0.62f));
    mat4f octMat = Transform_toMat4(&octXf);

    static const f32 cubeLocal[8][3] = {
        { -0.75f, -0.75f, -0.75f }, {  0.75f, -0.75f, -0.75f },
        {  0.75f,  0.75f, -0.75f }, { -0.75f,  0.75f, -0.75f },
        { -0.75f, -0.75f,  0.75f }, {  0.75f, -0.75f,  0.75f },
        {  0.75f,  0.75f,  0.75f }, { -0.75f,  0.75f,  0.75f }
    };
    vec3f cubeWorld[8];
    for (u32 i = 0u; i < 8u; i++) {
        vec4f wp = mat4f_multiplyVec(cubeMat, vec4f_4(cubeLocal[i][0], cubeLocal[i][1], cubeLocal[i][2], 1.0f));
        cubeWorld[i] = vec3f_3(vec4f_x(wp), vec4f_y(wp), vec4f_z(wp));
    }

    static const f32 octLocal[6][3] = {
        {  1.0f,  0.0f,  0.0f }, { -1.0f,  0.0f,  0.0f },
        {  0.0f,  1.0f,  0.0f }, {  0.0f, -1.0f,  0.0f },
        {  0.0f,  0.0f,  1.0f }, {  0.0f,  0.0f, -1.0f }
    };
    vec3f octWorld[6];
    for (u32 i = 0u; i < 6u; i++) {
        vec4f wp = mat4f_multiplyVec(octMat, vec4f_4(octLocal[i][0], octLocal[i][1], octLocal[i][2], 1.0f));
        octWorld[i] = vec3f_3(vec4f_x(wp), vec4f_y(wp), vec4f_z(wp));
    }

    u32 flags = p.wireframe ? 1u : 0u;
    sceneUniformSet(out, width, height, strideBytes, flags,
                    eye, right, up, forward, tanHalfFov, aspect,
                    p.spinAngleRad, cubeWorld, octWorld);
}

static fn meldGpuSoftwareFallback(const ImagePool *pool, const GraphicsImage *img)
{
    if (!pool || !img || !GraphicsImage_isValid(img))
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
MeldSceneGpu *MeldSceneGpu_3(MeldView *view, u32 width, u32 height)
{
    if (!view)
        return nullptr;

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

    bytes slotBytes = (bytes) safeW * (bytes) safeH * 4u;
    bytes slabBytes = slotBytes + (1024u * 1024u);
    if (slabBytes < (4u * 1024u * 1024u))
        slabBytes = 4u * 1024u * 1024u;

    ImagePool *pool = ImagePool(slabBytes);
    if (!pool)
        return nullptr;

    ImageArena *arena = ImageArena(pool, IMAGE_MEMORY_SHARED, 0u);
    if (!arena) {
        ImagePool_destroy(pool);
        return nullptr;
    }

    Graphics *gfx = Graphics(pool);
    if (!gfx) {
        ImageArena_destroy(arena);
        ImagePool_destroy(pool);
        return nullptr;
    }

    vpointer uniformAddr = ImageArena_alloc(arena, sizeof(MeldSceneUniform), 32u);
    if (uniformAddr == 0u) {
        Graphics_destroy(gfx);
        ImageArena_destroy(arena);
        ImagePool_destroy(pool);
        return nullptr;
    }

    u32 shaderId = meldGpuRegisterShader(gfx);
    SceneImageRing *ring = MeldView_ring(view);
    for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
        GraphicsImage slotImg = GraphicsImage(gfx, arena, safeW, safeH, PIXEL_FORMAT_RGBA8_UNORM);
        if (!GraphicsImage_isValid(&slotImg)) {
            for (u32 k = 0u; k < i; k++) {
                SceneImage *prevSlot = SceneImageRing_slot(ring, k);
                const GraphicsImage *prevImg = SceneImage_image(prevSlot);
                if (prevImg && GraphicsImage_isValid(prevImg))
                    ImageArena_free(arena, GraphicsImage_data(prevImg));
                SceneImage_setImage(prevSlot, GraphicsImage());
            }
            ImageArena_free(arena, uniformAddr);
            Graphics_destroy(gfx);
            ImageArena_destroy(arena);
            ImagePool_destroy(pool);
            return nullptr;
        }
        SceneImage_setImage(SceneImageRing_slot(ring, i), slotImg);
    }

    MeldSceneGpu *gpu = (MeldSceneGpu*) MemoryArena_alloc(
        Meld_arena(), 0u, sizeof(MeldSceneGpu));
    if (!gpu) {
        for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
            SceneImage *slot = SceneImageRing_slot(ring, i);
            const GraphicsImage *img = SceneImage_image(slot);
            if (img && GraphicsImage_isValid(img))
                ImageArena_free(arena, GraphicsImage_data(img));
            SceneImage_setImage(slot, GraphicsImage());
        }
        ImageArena_free(arena, uniformAddr);
        Graphics_destroy(gfx);
        ImageArena_destroy(arena);
        ImagePool_destroy(pool);
        return nullptr;
    }

    memset(gpu, 0, sizeof(MeldSceneGpu));
    sceneGpuSetFields(gpu, view, pool, arena, gfx, shaderId, uniformAddr, safeW, safeH);
    return gpu;
}

;;DECONSTRUCT
fn MeldSceneGpu_destroy(MeldSceneGpu *gpu)
{
    if (!gpu)
        return;

    MeldView *view = sceneGpuViewField(gpu);
    ImageArena *arena = sceneGpuArenaField(gpu);
    Graphics *gfx = sceneGpuGfxField(gpu);
    ImagePool *pool = sceneGpuPoolMut(gpu);
    vpointer uAddr = sceneGpuUniformAddrField(gpu);

    if (view && arena) {
        SceneImageRing *ring = MeldView_ring(view);
        for (u32 i = 0u; i < SCENE_IMAGE_RING_SLOTS; i++) {
            SceneImage *slot = SceneImageRing_slot(ring, i);
            const GraphicsImage *img = SceneImage_image(slot);
            if (img && GraphicsImage_isValid(img))
                ImageArena_free(arena, GraphicsImage_data(img));
            SceneImage_setImage(slot, GraphicsImage());
        }
    }

    if (arena && uAddr != 0u)
        ImageArena_free(arena, uAddr);

    if (gfx)
        Graphics_destroy(gfx);

    if (arena)
        ImageArena_destroy(arena);

    if (pool)
        ImagePool_destroy(pool);

    MemoryArena_free(Meld_arena(), gpu);
}

u64 MeldSceneGpu_render(MeldSceneGpu *gpu, const MeldSceneParams *params)
{
    if (!gpu)
        return 0u;

    MeldView *view = sceneGpuViewField(gpu);
    Graphics *gfx = sceneGpuGfxField(gpu);
    const ImagePool *pool = MeldSceneGpu_pool(gpu);
    if (!view || !gfx || !pool)
        return 0u;

    SceneImageRing *ring = MeldView_ring(view);
    SpinLock *lock = sceneGpuRingLockPtr(gpu);

    SpinLock_lock(lock);
    u32 slotIdx = SceneImageRing_selectWriteSlot(ring);
    SceneImage *slot = SceneImageRing_slot(ring, slotIdx);
    const GraphicsImage *slotImgPtr = SceneImage_image(slot);
    GraphicsImage targetImg = slotImgPtr ? *slotImgPtr : GraphicsImage();
    SpinLock_unlock(lock);

    if (!GraphicsImage_isValid(&targetImg))
        return 0u;

    u32 w = GraphicsImage_width(&targetImg);
    u32 h = GraphicsImage_height(&targetImg);
    u32 stride = GraphicsImage_strideBytes(&targetImg);
    u32 shaderId = sceneGpuShaderIdField(gpu);
    vpointer uAddr = sceneGpuUniformAddrField(gpu);

    if (shaderId != 0u && uAddr != 0u) {
        MeldSceneUniform u;
        memset(&u, 0, sizeof(MeldSceneUniform));
        meldGpuBuildUniform(&u, w, h, stride, params);

        if (!ImageMemory_write(pool, uAddr, &u, sizeof(MeldSceneUniform)))
            return 0u;

        Graphics_discard(gfx);
        Graphics_setTarget(gfx, GraphicsImage_image(&targetImg));
        if (!Graphics_dispatch(gfx, shaderId, w, h, 1u, uAddr, sizeof(MeldSceneUniform))) {
            Graphics_discard(gfx);
            return 0u;
        }
        if (!Graphics_submit(gfx))
            return 0u;
    } else {
        meldGpuSoftwareFallback(pool, &targetImg);
    }

    SpinLock_lock(lock);
    u64 ver = SceneImageRing_publishSlot(ring, slotIdx);
    SpinLock_unlock(lock);
    return ver;
}

const SceneImage *MeldSceneGpu_acquireNewest(MeldSceneGpu *gpu)
{
    if (!gpu)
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

fn MeldSceneGpu_release(MeldSceneGpu *gpu, const SceneImage *acquired)
{
    if (!gpu || !acquired)
        return;

    MeldView *view = sceneGpuViewField(gpu);
    if (!view)
        return;

    SpinLock *lock = sceneGpuRingLockPtr(gpu);
    SpinLock_lock(lock);
    SceneImageRing_release(MeldView_ring(view), acquired);
    SpinLock_unlock(lock);
}

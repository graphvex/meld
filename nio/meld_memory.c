#include "vex.h"
#include "nio/meld_memory.h"

;;DEFINITION
/**
 * ============================================================================
 * DEFINITION: MeldMemory (graphvex/meld/nio/meld_memory.c)
 * ============================================================================
 * Per-library MemoryArena owner for Meld, backed by Relational Engine's
 * MemoryPool. Starts at zero OS pages and grows on demand until OS OOM.
 * ============================================================================
 */

;;OVERVIEW
/**
 * ============================================================================
 * MODULE: MeldMemory (nio/meld_memory)
 * ============================================================================
 * Lazily creates and shuts down Meld's dedicated MemoryArena.
 * ============================================================================
 */

static constexpr bytes MELD_SCENE_POOL_BYTES = 32u * 1024u * 1024u;

static MemoryArena *s_meldArena = nullptr;
static VideoPool *s_meldScenePool = nullptr;
static VideoArena *s_meldSceneArena = nullptr;

/** Lazily create and return Meld's page-pooled CPU MemoryArena. */
MemoryArena *Meld_arena() {
    if (s_meldArena == nullptr)
        s_meldArena = MemoryArena();
    return s_meldArena;
}

/** Lazily create and return Meld's standalone guard-paged 3D scene VideoPool. */
VideoPool *Meld_scenePool() {
    if (s_meldScenePool == nullptr)
        s_meldScenePool = VideoPool(MELD_SCENE_POOL_BYTES);
    return s_meldScenePool;
}

/** Lazily create and return Meld's standalone 3D scene VideoArena. */
VideoArena *Meld_sceneArena() {
    if (s_meldSceneArena == nullptr) {
        VideoPool *pool = Meld_scenePool();
        if (pool != nullptr)
            s_meldSceneArena = VideoArena(pool, VIDEO_MEMORY_SHARED, 0u);
    }
    return s_meldSceneArena;
}

/** Destroy Meld's scene pool, scene arena, and CPU MemoryArena. */
fn Meld_arenaShutdown() {
    if (s_meldSceneArena != nullptr) {
        VideoArena_destroy(s_meldSceneArena);
        s_meldSceneArena = nullptr;
    }
    if (s_meldScenePool != nullptr) {
        VideoPool_destroy(s_meldScenePool);
        s_meldScenePool = nullptr;
    }
    if (s_meldArena != nullptr) {
        MemoryArena_destroy(s_meldArena);
        s_meldArena = nullptr;
    }
}

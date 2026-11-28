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
static ScenePool *s_meldScenePool = nullptr;
static SceneArena *s_meldSceneArena = nullptr;
static Graphics *s_meldBoundGraphics = nullptr;

/**
 * Lazily creates and returns Meld's page-pooled CPU MemoryArena.
 * @return borrowed process-wide MemoryArena for Meld
 */
MemoryArena *Meld_arena()
{
    if (!s_meldArena)
        s_meldArena = MemoryArena();

    return s_meldArena;
}

/**
 * Lazily creates and returns Meld's standalone guard-paged 3D ScenePool.
 * @return borrowed process-wide ScenePool for 3D scene targets
 */
ScenePool *Meld_scenePool()
{
    if (!s_meldScenePool)
        s_meldScenePool = ImagePool(MELD_SCENE_POOL_BYTES);

    return s_meldScenePool;
}

/**
 * Lazily creates and returns Meld's standalone 3D SceneArena.
 * @return borrowed process-wide SceneArena drawn from Meld_scenePool
 */
SceneArena *Meld_sceneArena()
{
    if (!s_meldSceneArena) {
        ScenePool *pool = Meld_scenePool();
        if (pool)
            s_meldSceneArena = ImageArena(pool, IMAGE_MEMORY_SHARED, 0u);
    }

    return s_meldSceneArena;
}

/**
 * Attaches Meld's standalone ScenePool to a Graphics context so shaders and
 * GPU copies can resolve ScenePool addresses with zero copies.
 * @param g active Graphics context
 * @return true if bound
 */
bool Meld_bindGraphics(Graphics *g)
{
    if (!g)
        return false;

    ScenePool *pool = Meld_scenePool();
    if (!pool)
        return false;

    if (!Graphics_attachPool(g, pool))
        return false;

    s_meldBoundGraphics = g;
    return true;
}

/**
 * Detaches and destroys Meld's ScenePool, SceneArena, and CPU MemoryArena.
 */
fn Meld_arenaShutdown()
{
    if (s_meldBoundGraphics && s_meldScenePool) {
        Graphics_detachPool(s_meldBoundGraphics, s_meldScenePool);
        s_meldBoundGraphics = nullptr;
    }

    if (s_meldSceneArena) {
        ImageArena_destroy(s_meldSceneArena);
        s_meldSceneArena = nullptr;
    }

    if (s_meldScenePool) {
        ImagePool_destroy(s_meldScenePool);
        s_meldScenePool = nullptr;
    }

    if (s_meldArena) {
        MemoryArena_destroy(s_meldArena);
        s_meldArena = nullptr;
    }
}

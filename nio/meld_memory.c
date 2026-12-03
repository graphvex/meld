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

private final bytes MELD_SCENE_POOL_BYTES = 32u * 1024u * 1024u;

private MemoryArena *s_meldArena = nullptr;
private ScenePool s_meldScenePool = { 0u, nullptr };
private SceneArena s_meldSceneArena = { 0u, nullptr };
private Graphics s_meldBoundGraphics = { 0u, nullptr };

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
ScenePool Meld_scenePool()
{
    if (!s_meldScenePool.pointer || s_meldScenePool.pointer == FREED)
        s_meldScenePool = ImagePool(MELD_SCENE_POOL_BYTES);

    return s_meldScenePool;
}

/**
 * Lazily creates and returns Meld's standalone 3D SceneArena.
 * @return borrowed process-wide SceneArena drawn from Meld_scenePool
 */
SceneArena Meld_sceneArena()
{
    if (!s_meldSceneArena.pointer || s_meldSceneArena.pointer == FREED) {
        ScenePool pool = Meld_scenePool();
        if (pool.pointer && pool.pointer != FREED)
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
bool Meld_bindGraphics(Graphics g)
{
    if (!g.pointer || g.pointer == FREED)
        return false;

    ScenePool pool = Meld_scenePool();
    if (!pool.pointer || pool.pointer == FREED)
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
    if (s_meldBoundGraphics.pointer && s_meldBoundGraphics.pointer != FREED &&
        s_meldScenePool.pointer && s_meldScenePool.pointer != FREED) {
        Graphics_detachPool(s_meldBoundGraphics, s_meldScenePool);
        s_meldBoundGraphics.id = 0u;
        s_meldBoundGraphics.pointer = nullptr;
    }

    if (s_meldSceneArena.pointer && s_meldSceneArena.pointer != FREED)
        ImageArena_destroy(&s_meldSceneArena);

    if (s_meldScenePool.pointer && s_meldScenePool.pointer != FREED)
        ImagePool_destroy(&s_meldScenePool);

    if (s_meldArena) {
        MemoryArena_destroy(s_meldArena);
        s_meldArena = nullptr;
    }
}

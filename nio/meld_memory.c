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

static MemoryArena *s_meldArena = nullptr;

/** Lazily create and return Meld's page-pooled MemoryArena. */
MemoryArena *Meld_arena() {
    if (s_meldArena == nullptr)
        s_meldArena = MemoryArena();
    return s_meldArena;
}

/** Destroy Meld's MemoryArena and return all pages to MemoryPool. */
fn Meld_arenaShutdown() {
    if (s_meldArena != nullptr) {
        MemoryArena_destroy(s_meldArena);
        s_meldArena = nullptr;
    }
}

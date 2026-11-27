#ifndef NIO_MELD_MEMORY_H
#define NIO_MELD_MEMORY_H

#include "vex.h"
#include "nio/mem.h"
#include "vio/vio.h"

MemoryArena *Meld_arena();
VideoPool *Meld_scenePool();
VideoArena *Meld_sceneArena();
fn Meld_arenaShutdown();

#endif

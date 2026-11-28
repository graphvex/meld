#ifndef NIO_MELD_MEMORY_H
#define NIO_MELD_MEMORY_H

#include "vex.h"
#include "nio/mem.h"
#include "vio/vio.h"
#include "core/graphics.h"

;;CLASSNAME("ScenePool")
typedef ImagePool ScenePool;

;;CLASSNAME("SceneArena")
typedef ImageArena SceneArena;

MemoryArena *Meld_arena();
ScenePool *Meld_scenePool();
SceneArena *Meld_sceneArena();
bool Meld_bindGraphics(Graphics *g);
fn Meld_arenaShutdown();

#endif

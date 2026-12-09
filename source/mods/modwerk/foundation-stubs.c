/* SPDX-License-Identifier: GPL-2.0-or-later */
/* NOT BUILT.  These stubs were for a storage-only build without the engine.
 * seq-playhead-engine.c now provides stop, play, transport_tick and gc_locks;
 * compiling this file too would duplicate them.  Kept only as history. */
#include <stdint.h>

#include "mk2/seq-playhead.h"

void core_playhead_stop(void) { }
void core_playhead_transport_tick(void) { }
void core_playhead_gc_locks(void) { }

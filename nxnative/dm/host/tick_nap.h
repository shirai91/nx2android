// A thread that waits for a moment by reading the system counter over and over (LUNAR 2's frame limiter, main+0x6d440: `bl limiter; tbnz w0, #0, <self>`, 85 % of the game's CPU cycles in clock_gettime).
// On the Switch that costs the game's own core; here it keeps a big core at full load. With DM_TICK_NAP=<µs> such a thread sleeps that long before each further read, once it has read at the same gate for
// TICK_RUN_NS without doing anything between. Off by default: a thread that polls the clock and a queue would take new work up to a nap later. Pure logic here, for tests/test_tick_nap.py; the caller is
// gate_dispatch (hle.c).
#pragma once
#include <stdint.h>
#define TICK_GAP_NS 5000u       // reads further apart than this have work between them: a new run
#define TICK_RUN_NS 200000u     // short precise waits stay exact
typedef struct { uint64_t from, start, last; } tick_run_t;
// a read at gate `from` at time now: 1 = sleep first. After the sleep the caller sets last to the new time, so the run goes on
static inline int tick_nap_due(tick_run_t *r, uint64_t from, uint64_t now) {
    if (r->from != from || now - r->last > TICK_GAP_NS) { r->from = from; r->start = now; }
    r->last = now;
    return now - r->start >= TICK_RUN_NS;
}

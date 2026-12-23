// Main loops that poll the clock between frames (OBS_TICK_LOOP, set by a profile's patches.py OBS table).
// Hades' main loop (main+0x2496fc) reads GetSystemTick, converts it to whole milliseconds, calls update(dt) and render, and loops at once. When less than a millisecond has
// passed, dt is 0: update and render do almost nothing and the loop reads the clock again. On the Switch that costs only the game's own core; on the host every pass goes
// through the cntpct gate (clock_gettime), and the main thread kept a big core at 100% (80-88% of its samples in __kernel_clock_gettime) while the GPU was 30% busy.
// The gate sits after the clock read (x0 = the time in nanoseconds, w22 = the previous pass's milliseconds). When the millisecond has not changed, the pass would see dt 0;
// the thread sleeps until the next millisecond instead. Every pass the game does run sees the same clock values it would have seen, so its timing does not change.
#include "hle.h"
#include <time.h>

static void tick_loop_pass(const uint64_t *regs) {
    uint64_t ms = regs[0] / 1000000u;
    if ((uint32_t)ms != (uint32_t)regs[22]) return;   // a new millisecond: this pass does work
    uint64_t now = guest_ns(), next = (ms + 1) * 1000000u;
    if (now >= next || next - now > 1000000u) return;   // the clock moved on already
    struct timespec ts = {0, (long)(next - now)}; nanosleep(&ts, 0);
    static int once; if (!once++) LOG("tick loop: the main loop sleeps until the next millisecond instead of polling the clock (OBS_TICK_LOOP)");
}

__attribute__((constructor)) static void tick_loop_gate(void) { gate_obs_set(OBS_TICK_LOOP, tick_loop_pass); }

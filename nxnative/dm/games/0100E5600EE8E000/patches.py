# Atelier Escha & Logy: Alchemists of the Dusk Sky DX (0100E5600EE8E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and
# applies those of a module's NSO build ID; CUTS as described there ("Registered patches")
CUTS = {
  # 1.0.0 (v0) main. The thread that draws the loading screen (entry main+0x441640, its loop main+0x42ae20) lives for the whole session: each pass looks at its two flags
  # (a load under way at +8, a loading screen shown at +0xc) and at the time the load has taken, and sleeps 1 ms (w21 = 1,000,000 ns, main+0x42b05c, nn::os::SleepThread).
  # A host sleep of 1 ms is 2 to 3 nanosleeps (host/hle_thread.c sleep_precise), so the idle thread woke about 2,200 times a second, more than all of the game's other threads
  # together. It now sleeps 4 ms. The screen appears once a load has taken a second, so it comes, and goes, at most 3 ms later. w21 has no other use in the loop
  '4bbb3b3455d306c691e29821e2999583': [
    (0x42ae74, '15488852f501a072', '15208152b507a072',
     'loading screen thread, idle poll: mov w21,#0x4240; movk w21,#0xf,lsl #16 (1 ms) → mov w21,#0x900; movk w21,#0x3d,lsl #16 (4 ms)'),
  ],
}

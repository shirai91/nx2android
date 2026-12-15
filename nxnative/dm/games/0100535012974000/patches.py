# Hades (0100535012974000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
OBS = {
  # Hades 1.0.0 (v589824) main: the main loop (main+0x2496fc..0x249774) reads GetSystemTick (bl 0x623410), converts it to nanoseconds (bl 0x623420) and then to whole milliseconds,
  # calls update(dt) (vtable +0x20) and render (vtable +0x28) and loops while [x19+0x22] is 0. Between frames dt is 0 and the loop polls the clock: one big core at 100%.
  # The gate is on the first instruction after the conversion; the host sleeps until the next millisecond when the pass would see dt 0 (hle_tickloop.c)
  'd41357a3da356b09fa400b90f303b564': [
    (0x249704, 22, '92407c08', 'main loop clock read (x0 = ns, w22 = previous ms): sleep until the next ms instead of polling; orig and x8, x0, #0xffffffff'),
  ],
}

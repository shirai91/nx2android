# Rune Factory 5 (01002F7013224000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Rune Factory 5 1.0.2 (v131072) main: every shown frame gets the same number of fixed steps.
  # The camera turns in FixedUpdate (Fixed Timestep 0.0167 s) and the game shows 30 frames a second, so a frame normally gets 2 steps. TimeManager::Update (main+0x6f0830) takes the frame's time from
  # the clock when the main thread gets there, which varies by some ms around an even 33.5 ms: whenever the sum crosses a step a frame gets 1 or 3 steps, and the camera turns half or one and a half
  # times as far in it although the frames are shown evenly. AYN Odin 3, a steady turn: 7 of 1,014 frames had 1 step and 8 had 3.
  # The patch is at the end of Update's branch for a plain frame (timeScale 1, neither very short nor over the maximum). It moves the game time (curTime, +0x60) to half a step past a whole number of
  # steps after fixedTime (+0x30) and leaves the rest of the real time in the clock offset (+0xe0), from which 1/64 of each frame's time is worked off, so the game time keeps following the clock.
  # The number of steps is the nearest one, with a preference for 2, from 0.75 of a step under it up to 0.75 over it. Up to 2.25 over it still counts as 2 in two cases: the frame itself took no more than
  # 2.25 steps of real time (what is over is left from an earlier frame), or the frame before (deltaTime, +0x78) had 2 or fewer and at most half a step was left over. So one late frame of 58 ms and the
  # short one after it get 2 and 2 steps (nearest alone: 4 and 0), a steady 20 fps still gets 3 every frame, and a stall of some frames is caught up at once. Real time, unscaled time and audio are not
  # touched.
  # Registers there: d0 = clock, d1 = curTime, d2 = clock - offset (the new curTime), d3 = d2 - d1, x19 = this. The code takes the place of set_timeScale's error message for a negative scale
  # (main+0x6f0c58..0x6f0ce4), such a call still changes nothing, without the message, and of the unused words
  # between two functions at main+0x6f0a34.
  '54de72afb1afcc43a0f47e831bbfbf1f': [
    (0x6f09e4, 'a9000054', '89020054', 'TimeManager::Update, plain frame: b.ls 0x6f09f8 → b.ls 0x6f0a34 (whole fixed steps)'),
    (0x6f0a34, '000000000000000000000000', '654a40bd73524f2d88000014',
     'ldr s5, [x19, 0x48]; ldp s19, s20, [x19, 0x78]; b 0x6f0c5c (step length, game time of the frame before, real time of this one)'),
    (0x6f0c58,
     'ff8302d1f34300f9fd7b09a9fd430291e003679e40fb01d000601b91e8230091f3230091e967f497e92102b0201dc13d88f701f008691191e083853c000d084ee8030032e8e30139'
     'e80740f969220091e0c30091e083833c1f0100f12801889ae81b00f9e083843cff6b00b9ff3b00f9bef4f297e0230091e4f5f297fd7b49a9f34340f9ff830291c0035fd6',
     'c0035fd6'   # ret (set_timeScale(negative): return)
     '661a40fd4738661ee440621e'   # ldr d6, [x19, 0x30]; fsub d7, d2, d6; fcvt s4, d7 (time since fixedTime)
     '8418251e731a251e941a251e'   # fdiv s4, s4, s5; fdiv s19, s19, s5; fdiv s20, s20, s5 (all three in steps)
     '89f4191e6af6191e8bf6191e2c010b4b'   # fcvtzu w9, s4, 3; fcvtzu w10, s19, 3; fcvtzu w11, s20, 3; sub w12, w9, w11 (in eighths of a step; w12 = left over + 0.5)
     '5f51007180b9487a64c9517ae8c79f1a'   # cmp w10, 20; ccmp w12, 8, 0, lt; ccmp w11, 17, 4, gt; cset w8, le (1: a late frame, or what one left)
     '2a3900514a25c81a5f2d0071880280520991891a'   # sub w10, w9, 14; lsr w10, w10, w8; cmp w10, 11; mov w8, 20; csel w9, w8, w9, ls (1.75 to 3.25, or to 4.75, counts as 2.5)
     '29711d72a001005429011e32'   # ands w9, w9, -8; b.eq 0x6f0ce0; orr w9, w9, 4 (whole number + 0.5; no step: as before)
     '31f5431ea5c0221e309e451f221a451f'   # ucvtf d17, w9, 3; fcvt d5, s5; fmsub d16, d17, d5, d7; fmadd d2, d17, d5, d6 (d16 = the rest, d2 = the new curTime)
     '31dd431e310a651e'   # ucvtf d17, w9, 9; fmul d17, d17, d5 (1/64 of it)
     '127a711e3142611e526a711e103a721e'   # fminnm d18, d16, d17; fneg d17, d17; fmaxnm d18, d18, d17; fsub d16, d16, d18 (worked off towards 0)
     '0038701e46ffff17',   # fsub d0, d0, d16; b 0x6f09f8 (offset = d0 - d2 grows by what is left)
     'game time in whole fixed steps, 2 a frame at 30 fps'),
  ],
}
# With `porter port --fps60` only: the world, its pause and the preference update run at 60 fps with one vsync a frame, as the game's own menus and loading screens do, instead of 30 with two.
# MainScene::SetApplicationPreference(priority, frame rate, vsync count) is the one place that sets both; its three callers for the world pass 30 and 2. It returns early when the frame rate is the
# one it set last, and that starts at 60, so without a change to 30 first the vsync count would stay at the engine's own 2: the early return goes too. The world is timed by delta time and
# fixed steps, so its speed stays. The rest makes the whole fixed steps above prefer 1 a frame instead of 2: the same limits, each one step lower.
FPS60 = {
  '54de72afb1afcc43a0f47e831bbfbf1f': [
    (0x1d0d1ec, 'a1000054', '05000014', 'MainScene::SetApplicationPreference: b.ne 0x1d0d200 → b 0x1d0d200 (set both every time)'),
    (0x1d0d2b8, 'e10f1f32e2031f32', '8107805222008052', 'MainScene::GamePause: mov w1, 30; mov w2, 2 → mov w1, 60; mov w2, 1'),
    (0x1d0d328, 'e10f1f32e2031f32', '8107805222008052', 'MainScene::Playable: mov w1, 30; mov w2, 2 → mov w1, 60; mov w2, 1'),
    (0x1d0d680, 'e10f1f32e2031f32', '8107805222008052', 'MainScene::UpdateApplicationPreference: mov w1, 30; mov w2, 2 → mov w1, 60; mov w2, 1'),
    (0x6f0c84, '5f510071', '5f310071', 'cmp w10, 20 → cmp w10, 12 (whole fixed steps, 1 a frame at 60 fps)'),
    (0x6f0c8c, '64c9517a', '64c9497a', 'ccmp w11, 17 → ccmp w11, 9'),
    (0x6f0c94, '2a390051', '2a190051', 'sub w10, w9, 14 → sub w10, w9, 6'),
    (0x6f0ca0, '88028052', '88018052', 'mov w8, 20 → mov w8, 12'),
  ],
}

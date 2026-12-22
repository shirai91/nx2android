# LEGO Harry Potter Collection (010052A00B5D2000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a
# module's build ID, wherever it comes from (here an NRO); CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in
# dm/tools/sdk_patches.py
CUTS = {
  # 1.0.2 (v131072) libharry2.nro (Years 5-7, nro0): the function at nro0+0x1517e0 reads a flag (byte +0x274 of the object at GOT 0xe156f8) and, when it is set, hands the frame's
  # update to a worker thread (a counter at +0x98 of the block at 0x1153da0 and a wake) instead of running it inline (nro0+0x151848). With the threaded update Years 5-7 crashed
  # a few seconds after it was picked in the launcher: SIGSEGV reading +0x18 of a null player record at nro0+0xd3a2c (called from nro0+0x156a30), the record not yet made by the
  # other thread. Always the inline update: Years 5-7 boots, its title and menus, and plays (Galaxy S23 Ultra, 2026-12-13)
  '7e19fa8490f09d9d2a71f74f5903211d': [
    (0x1517f8, '88020034', '14000014', 'threaded render update flag check: cbz w8 → b (always the inline update)'),
  ],
}

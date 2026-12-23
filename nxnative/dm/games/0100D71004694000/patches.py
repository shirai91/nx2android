# Minecraft (0100D71004694000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Minecraft 1.26.45 main: the world start refuses (result 12, HasNotConfirmedPlatformLockedContent) a multiplayer world while the player's skin is not valid for other platforms. On a first
  # run the skin becomes valid only after the press on "Play Minecraft": 22 s in that menu left it invalid, then it was valid 162 ms after the press (AYN Thor, read from the menu's script).
  # The world's save in between is done after 36 ms here, so the start came too early, and that menu shows no error: it stayed on "Ready to play". Two seconds later the same start worked.
  # The world list asks about such a skin itself before it starts a world, so only these two late checks go
  'b44bfa847bc73690beed7a35bad260ea': [
    (0x48b60d8, '48e80034', '1f2003d5', 'startLocalWorld, skin not valid yet and not confirmed: cbz w8,0x48b7de0 (result 12) → nop (start all the same)'),
    (0x67b0a8c, '68070034', '1f2003d5', 'the same check again in the world starter: cbz w8,0x67b0b78 (result 12) → nop'),
  ],
}

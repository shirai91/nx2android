# Hogwarts Legacy (0100F7E00C70E000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS as described there ("Registered patches").
CUTS = {
  # Hogwarts Legacy 1.0.5 (v327680) main, UE 4.27.2. The texture streamer's pool update (main+0x11e788c) returns when r.Streaming.UseFixedPoolSize (cvar value pointer at main+0xa45e810)
  # is not 0, then reads r.Streaming.PoolSize (int32 MB, cvar value pointer at main+0xa45e870, the cvar registered at main+0x71b0da0) and, when it is not -1, stores PoolSize << 20 to
  # GTexturePoolSize (int64 at main+0xa2a23c8) whenever the two differ. The game's Switch device profile (Phoenix/Platforms/Switch/Config/SwitchDeviceProfiles.ini in pakchunk0) gives
  # PoolSize 600 and UseFixedPoolSize 0. The same pool filled up in DRAGON QUEST XI S (dm/games/01006C300E9F0000/patches.py): over a long session the resident textures crowded the
  # streamed mips out and nearby walls stayed blurry. This cut loads 800 in place of the cvar, as that game's does, so the pool is 800 MB whatever the ini says; the streamer only fills
  # it as far as the scene wants. Not yet measured in this game
  '0c00fc37b0610fbdb2cf73aed0cc73e7': [
    (0x11e78c4, '140180b9', '146480d2', 'texture streaming pool: ldrsw x20,[x8] (r.Streaming.PoolSize) → mov x20,#800 (MB)'),
    # The streamer's budget (main+0x192d000 on) keeps the mips a texture has loaded but no longer wants, as long as the budget has room, in two inlined keep loops (textures at
    # main+0x192e5e8, meshes at main+0x192e704; the asset entries are 0xd0 bytes). Each pass raises an entry's budgeted mips (+0x88) by one and reads what that mip adds from the cumulative
    # sizes at +0x14; an addition below 1 byte takes the entry off the list, the mip kept but none above it. As in Romancing SaGa 2 (dm/games/010045301B86C000/patches.py), the small mips
    # add nothing to those sizes (that game's cause, sparse textures counted in whole 64 KB tiles, was not checked in this one). While the map menu covers the world, a texture
    # wants only its minimum mips, keeps one more and stops there with the pool far from full (measured: 961 MB pool, about 500 MB in use; a 1.6 GB pool changed nothing), and its big
    # mips are streamed out and read back about a second after the map closes, the castle floors and stairs blurred until then. The addition is taken as at least 1 byte, so the loop
    # goes on to the mips that do add size
    (0x192e678, '8b010054', '52a69f1a', 'texture keep loop: b.lt (mip adds < 1 byte: off the list) → csinc w18,w18,wzr,ge (count it as 1 byte)'),
    (0x192e794, '8b010054', '52a69f1a', 'mesh keep loop: b.lt (LOD adds < 1 byte: off the list) → csinc w18,w18,wzr,ge (count it as 1 byte)'),
  ],
}

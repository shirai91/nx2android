# DRAGON QUEST XI S (01006C300E9F0000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS as described there ("Registered patches").
CUTS = {
  # DQXI S 1.0.4 (v262144) main, UE4.18. FStreamingManagerTexture::UpdateResourceStreaming (main+0x327b460) reads r.Streaming.UseFixedPoolSize (0) and then r.Streaming.PoolSize
  # (int32 MB, cvar value pointer at main+0x84ff820): when it is not -1 and (PoolSize << 20) differs from GTexturePoolSize (int64 at main+0x840f0c0), it stores the new size, every
  # streaming update. The game's Switch config gives 436 MB. RHIGetTextureMemoryStats (main+0x3738a10) counts every non render target texture against that pool
  # (GCurrentTextureMemorySize, int32 KB at main+0x840f0b8), so the resident non streaming textures that pile up over a long session crowd the streamed mips out: after 20+ min across
  # many maps it read 405 MB of 436 and walls next to the camera stayed at low mips, while a fresh launch was sharp. Raising PoolSize to 800 live (same session) let the streamer
  # take 36 MB more within seconds and settle at 441 MB. The cut loads 800 in place of the cvar, so the pool is 800 MB whatever the ini says; the streamer only fills it as far as
  # the scene wants
  '1719aabfa5eae42b132b65770b871288': [
    (0x327b4a4, '080180b9', '086480d2', 'texture streaming pool: ldrsw x8,[x8] (r.Streaming.PoolSize) → mov x8,#800 (MB)'),
  ],
}

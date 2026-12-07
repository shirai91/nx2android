# Mortal Kombat 11 (0100F2200C984000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Mortal Kombat 11 1.0.26 (v1703936) main (guarded by build ID and CUTS original bytes):
  # What: in RHICreateTexture2DFromDecompressedImage (main+0xa9c514), route 1280x1080 to the uncompressed path (main+0xa9c540).
  # Why: 1280x1080 static preview textures render corrupted via the >511 compressed path (main+0xa9c5f4); A/B proved main+0xa9c540 fixes them.
  # How: branch from main+0xa9c538 (`cmp w0,#0x1ff`) to a 32-byte stub in the zero-filled text→ro gap at 0x5e6a2b0
  # (mapped RX via 16 KiB roundup of TEXT_END=0x5e6a2b0 to 0x5e6c000; both targets immediately overwrite w1).
  # Match on w0==1280 and [x20,#0xc]==1080 jumps to 0xa9c540; all other inputs replay `cmp w0,#0x1ff` and branch to `b.hi` at 0xa9c53c.
  '4f7ab1a3eefc7eb20413936e8e37c2e9': [
    (0xa9c538, '1ffc0771', '5e374f15',
     'RHICreateTexture2DFromDecompressedImage: branch to 1280x1080 uncompressed-path stub at 0x5e6a2b0'),
    (0x5e6a2b0, '0000000000000000000000000000000000000000000000000000000000000000',
                '1f001471a1000054810e40b93fe01071410000549fc8b0161ffc07719cc8b016',
     'RHICreateTexture2DFromDecompressedImage: 1280x1080 uncompressed-path stub in text→ro gap'),
  ],
}

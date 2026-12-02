# Xenoblade Chronicles X: Definitive Edition (0100453019AA8000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies
# those of a module's NSO build ID; CUTS and OBS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Xenoblade Chronicles X: Definitive Edition 1.0.1 (v65536) main: Monolith's allocator directly reserves 60 GB of address space and then a 4 GB + 128 KB first arena; neither fits
  # the iPhone/Android layout. The SDK StandardAllocator gate cannot adapt these nn::os calls and disabling virtual memory has no fallback (nninitStartup discards the setting's
  # result). Every cut must apply together: the bump size, the subtraction and the stored capacity stay consistent when the first arena becomes 512 MB + 128 KB inside a 4 GB
  # outer region. This is a platform-limit workaround: later allocation peaks remain open. Ported from upstream's Mac profile (same build, same six cuts); upstream also matches the
  # two functions by fingerprint for a forged build ID, which this fork's rewriter does not support, so only the build-ID row below is registered
  '3f2425864cf226844511065f77aa3e36': [
    (0x13f3cf0, 'e001c0d2', '2000c0d2', 'malloc address region: 60 GB to 4 GB'),
    (0xbabe70, 'e98340b2', 'e9ff9fd2', 'first arena bump size, low part: mov x9,#0xffff'),
    (0xbabe80, '4900a0f2', '4900a4f2', 'first arena bump size: 512 MB + 128 KB + 64 KB - 1'),
    (0xbabf04, 'ea7b5fb2', 'ea8361b2', 'first arena subtraction, sign extension'),
    (0xbabf0c, 'caffbff2', 'caffbbf2', 'first arena subtraction: -(512 MB + 128 KB)'),
    (0xbabf1c, '2800c0f2', '4800a4f2', 'first arena stored capacity: 512 MB + 128 KB'),
  ],
}
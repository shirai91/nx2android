# Digimon Story: Time Stranger (010062E01FE0C000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # Digimon Story: Time Stranger 1.2.2 (v262144) main: 20:9 ultrawide for a 2400x1080 screen. The cuts change the output size from 1920x1080 to 2400x1080 (the 0x780 and 0x960 rows), the 3D target width from
  # 1280 to 1600 (main+0xb651a8), the preset table entries 16 and 18 (main+0xf29110 ...) and the fade overlay quad width (main+0xa16258, the black box during transitions).
  # Every reason says "ultrawide": the profile (android.tsv) sets DM_CUTS_OFF=ultrawide, so a port runs the original bytes and a player with a 20:9 screen deletes that env.txt line to turn the cuts on.
  # They are plain mov/ldp/cmp/ldrh/movk instructions and data, as DM_CUTS_OFF needs (the rewriter ran over the new bytes, not the original ones)
  '135c83cdea06aec2d858e1bc7d53d72f': [
    (0xbb4b48, '08844029', '01878052', 'ultrawide: ldp w8, w1, [x0, #4] -> mov w1, #0x438'),
    (0xbb4b4c, 'e003082a', '002c8152', 'ultrawide: mov w0, w8 -> mov w0, #0x960'),
    (0xbb95e4, '1f001e71', '1f802571', 'ultrawide: cmp w0, #0x780 -> cmp w0, #0x960'),
    (0xbb95ec, '08f08052', '082c8152', 'ultrawide: mov w8, #0x780 -> mov w8, #0x960'),
    (0xbb8b50, '01f08052', '012c8152', 'ultrawide: mov w1, #0x780 -> mov w1, #0x960'),
    (0xbb8b74, '08f080d2', '082c81d2', 'ultrawide: mov x8, #0x780 -> mov x8, #0x960'),
    (0xbb8c2c, '01f08052', '012c8152', 'ultrawide: mov w1, #0x780 -> mov w1, #0x960'),
    (0xca6ba8, 'e2134079', '022c8152', 'ultrawide: ldrh w2, [sp, #8] -> mov w2, #0x960'),
    (0xb651c0, '08f08052', '082c8152', 'ultrawide: mov w8, #0x780 -> mov w8, #0x960'),
    (0xb651c8, '089ea8d2', 'c8a2a8d2', 'ultrawide: mov x8, #0x44f00000 -> mov x8, #0x45160000'),
    (0xbbea78, '08f080d2', '082c81d2', 'ultrawide: mov x8, #0x780 -> mov x8, #0x960'),
    (0x7d3cb4, '01f08052', '012c8152', 'ultrawide: mov w1, #0x780 -> mov w1, #0x960'),
    (0xb651a8, '08a0c0f2', '08c8c0f2', 'ultrawide: movk x8, #0x500, lsl #32 -> movk x8, #0x640, lsl #32'),
    (0xf29120, '80070000', '60090000', 'ultrawide: preset table entry 18 width 1920 -> 2400'),
    (0xf29110, '00050000', '60090000', 'ultrawide: preset table entry 16 width 1280 -> 2400'),
    (0xf29114, 'd0020000', '38040000', 'ultrawide: preset table entry 16 height 720 -> 1080'),
    (0xa16258, '089ea852', 'c8a2a852', 'ultrawide: fade overlay quad width 1920.0 -> 2400.0 (the black box during transitions)'),
  ],
}

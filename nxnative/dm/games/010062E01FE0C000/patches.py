# LOCAL ONLY (ultrawide branch): do not push. Output size 2400x1080 for Digimon Story Time Stranger 1.2.2.
CUTS = {
  '135c83cdea06aec2d858e1bc7d53d72f': [
    (0xbb4b48, '08844029', '01878052', 'ultrawide probe v2: ldp w8, w1, [x0, #4] -> mov w1, #0x438'),
    (0xbb4b4c, 'e003082a', '002c8152', 'ultrawide probe v2: mov w0, w8 -> mov w0, #0x960'),
    (0xbb95e4, '1f001e71', '1f802571', 'ultrawide probe v2: cmp w0, #0x780 -> cmp w0, #0x960'),
    (0xbb95ec, '08f08052', '082c8152', 'ultrawide probe v2: mov w8, #0x780 -> mov w8, #0x960'),
    (0xbb8b50, '01f08052', '012c8152', 'ultrawide probe v2: mov w1, #0x780 -> mov w1, #0x960'),
    (0xbb8b74, '08f080d2', '082c81d2', 'ultrawide probe v2: mov x8, #0x780 -> mov x8, #0x960'),
    (0xbb8c2c, '01f08052', '012c8152', 'ultrawide probe v2: mov w1, #0x780 -> mov w1, #0x960'),
    (0xca6ba8, 'e2134079', '022c8152', 'ultrawide probe v2: ldrh w2, [sp, #8] -> mov w2, #0x960'),
    (0xb651c0, '08f08052', '082c8152', 'ultrawide probe v2: mov w8, #0x780 -> mov w8, #0x960'),
    (0xb651c8, '089ea8d2', 'c8a2a8d2', 'ultrawide probe v2: mov x8, #0x44f00000 -> mov x8, #0x45160000'),
    (0xbbea78, '08f080d2', '082c81d2', 'ultrawide probe v2: mov x8, #0x780 -> mov x8, #0x960'),
    (0x7d3cb4, '01f08052', '012c8152', 'ultrawide probe v2: mov w1, #0x780 -> mov w1, #0x960'),
    (0xb651a8, '08a0c0f2', '08c8c0f2', 'ultrawide probe v2: movk x8, #0x500, lsl #32 -> movk x8, #0x640, lsl #32'),
    (0xf29120, '80070000', '60090000', 'ultrawide v11: preset table entry 18 width 1920 -> 2400'),
    (0xf29110, '00050000', '60090000', 'ultrawide v12: preset table entry 16 width 1280 -> 2400'),
    (0xf29114, 'd0020000', '38040000', 'ultrawide v12: preset table entry 16 height 720 -> 1080'),
    (0xa16258, '089ea852', 'c8a2a852', 'ultrawide v14: fade overlay quad width 1920.0 -> 2400.0 (the black box during transitions)'),
  ],
}

# Atelier Resleriana: The Red Alchemist & the White Guardian (01000F9020CD4000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's
# patches.py and applies those of a module's NSO build ID; CUTS as described there ("Registered patches"). Patches of Nintendo SDK module builds are in dm/tools/sdk_patches.py
CUTS = {
  # 1.4b (v524288) main, Unity 2022.3.56f1 IL2CPP: the field camera jumped when the player character stopped, most visibly after running sideways (the Switch does it too).
  # ShotSystemThirdPersonRPG.CalculatePositions (main+0x3a9e2f0) moves the point the camera looks at towards the character. With d the distance left, m = m_FollowMargin (0.15 m,
  # 0.05 m zoomed in) and T = m_FollowTime (0.15 s): while d > m it goes by d*(d - 0.999*m) and then by dt/T of the rest, which leaves it some 0.2 m behind a running character;
  # as soon as d <= m it is put on the character at once. So a stop ended with one step of up to 0.15 m after steps that had shrunk to about 0.04 m.
  # Now the second case eases in as well: the branch to the snap is gone and the first term is d*max(d - m, 0), 0 within the margin, so dt/T of the rest is made up each frame.
  # The distance behind a running character at 30 fps stays the same (0.227 m against 0.226 m); a warp of over 100 m and m_doResetPivotPosition still move it at once
  '5e6f9d0c5161586bcd32dd7ddc5e9db0': [
    (0x3a9e878, 'ad120054', '1f2003d5', 'b.le 0x3a9eacc → nop: no snap onto the character within the follow margin'),
    (0x3a9e9b8, 'e9ce9752', '01e4002f', 'mov w9,#0xbe77 → movi d1,#0: the lower bound of the catch-up'),
    (0x3a9e9bc, 'e9efb772', '1f2003d5', 'movk w9,#0xbf7f,lsl #16 → nop'),
    (0x3a9e9c0, '2001271e', '00103e1e', 'fmov s0,w9 (-0.999) → fmov s0,#-1.0'),
    (0x3a9e9cc, '8009201e', '8039001f', 'fmul s0,s12,s0 → fmadd s0,s12,s0,s14: d - m'),
    (0x3a9e9d0, 'c029201e', '0068211e', 'fadd s0,s14,s0 → fmaxnm s0,s0,s1: not below 0'),
    # Hair and clothes (MagicaCloth2) flipped about at 60 fps. The game sets the cloth to 35 steps per second (60 with its finer setting) and at most one step per frame, which
    # only suits the Switch's 30 fps: at 60 a step falls in only some of the frames, and the cloth on screen jerked by up to 0.2 m from frame to frame while she ran.
    # TimeManager.FrameUpdate, inlined in ClothManager.StartClothUpdate, sets the length of a step from that frequency. Now it is min(1/frequency, max(0.90625*Time.deltaTime, 1/90 s)):
    # one step in every frame at any frame rate. At 30 fps and below it is the game's own 1/35 s, bit for bit; at 60 fps 1/66 s. The rest is the function's own work, written
    # shorter to make room: clamp the frequency (30-600) and the steps per frame (1-5), SimulationDeltaTime, MaxDeltaTime and SimulationPower (60*step to the 1, 0.5, 0.3, 1.8)
    (0x44fc7c8,
     'a8e700d0800a40fd017140fda8e700d0006ca10e028141fd0064a20e02102e1e0900261e083c0c0e800a00fd2101221e094ea8522001271e0818211e802240bd4318211e0020221e41cc201e0820201e'
     '00e4002f004c211e0101221e0021221e0941201e0a41201e800e042d6108211e812a00bd6d01005401102c1e0041201e96d062974833935228d3a7720940201e0101271e0041201e90d062970a40201e'
     'c8cc8c52c8fca7720041201e0101271e8ad0629788a6052d8a82062d',
     '42125d94a8e700d0840a40fd017140fd028141fd846ca10e8464a20e840a00fd02102e1e05b02d1e84d8210e4318241e0508251ec886a7520601271ea568261e6378251e094ea8522001271e0808231e'
     '802240bd06e4002f0078221e0068261e800e042d6190a45f812a00bd0021221e0941201e0a41201e0d01005409c1211e4833935228d3a7720041201e0101271e92d062970a40201ec8cc8c52c8fca772'
     '0041201e0101271e8cd0629788a6052d8a82062d1f2003d51f2003d5',
     'TimeManager.FrameUpdate: the cloth step follows the frame time'),
  ],
}

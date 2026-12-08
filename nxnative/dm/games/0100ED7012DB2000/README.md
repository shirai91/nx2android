# ROMANCE OF THE THREE KINGDOMS XIV: Diplomacy and Strategy Expansion Pack on Android

Status: **experimental** — the title, menus, campaign and pause menu play on Xiaomi 24091RPADG and
Vivo I2212 (202/202 compute pipelines, 0 crashes, campaign sessions without an ACCERR). The
repository's full `playable` checklist (save/reload and a recorded 20–30 min endurance run) was not
documented, so `playable` is not claimed. The engine, host fixes and shader layout are the Japanese
release's, which is playable ([0100CD4012DCA000](../0100CD4012DCA000/README.md)); the same sdk build
`d9add76fc264` carries its [memory note](../0100CD4012DCA000/README.md#memory). The porting log is in
the comment header of [`android.tsv`](android.tsv).

## Game version

- Update 1.0.10 (`v458752`), title ID `0100ED7012DB2000`; the same game and memory layout as the
  Japanese profile (cross-checked against its `game.tsv` and this build's extracted files). Other
  versions untested.

## Frame rate

- Not a paced 30/60 fps claim: the device runs reported ~51 ms frames on Xiaomi and 31–48 ms on
  Vivo (PR #763), in the copied-pool diagnostic configuration.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi 24091RPADG (SM8635) | Adreno 735 | Qualcomm V@0762.36.1 | 1.0.10 (`v458752`) | `step3-shader-inline` `e6b7030` + #762's `49a0dc3` | boots past the title, campaign, 202/202 compute pipelines, 0 crashes |
| Vivo I2212 | Adreno 740 | 512.676.1 | 1.0.10 (`v458752`) | same | title, menus, officer select, campaign and pause menu; 202/202, 0 crashes |

## Options

- An arm64 device with BC texture support (`requires bcn`; Adreno / Xclipse).
- The port needs `android_shader_inline_helpers on` (game.tsv): without it Qualcomm's compiler
  SIGSEGVs at ~10 s on the Adreno 735 (issue #756).
- Starts docked, with the on-screen gamepad visible and rumble on. The device-side `DM_*` switches
  used by the runs are named in the [`android.tsv`](android.tsv) header.

## Quirks and known issues

- Requires the dirty-page fix of #762 (`nvn_dirty.c`): without it the game hits the sdk memcpy
  SEGV_ACCERR fault shown in #762 on Xiaomi at ~90 s; a run of this head without that fix is untested.
- Engine, audio, memory, shader and remaining open-issue notes are in the Japanese page's
  [Porting notes](../0100CD4012DCA000/README.md#porting-notes).

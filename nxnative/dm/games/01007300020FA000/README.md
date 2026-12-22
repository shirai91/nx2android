<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ASTRAL CHAIN

![ASTRAL CHAIN](../../../../docs/images/astral-chain.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01007300020FA000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | 1.0.1 AYN Odin 2 (Adreno 740, Android 13, Turnip); AYN Odin 3 (Adreno 830, Android 15, MrPurple T30 Turnip) |
| App package | `org.nx2a.astralchain` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `overlay=0` | pause menu default on first launch: on-screen gamepad shown (1) or hidden (0) |
| `docked=0` | pause menu default on first launch: docked mode (1) or handheld mode (0) |
| `pacing game` | frame pacing preset: DM_FPS_TARGET=0, DM_ADAPTIVE_FPS=0 |
| `DM_VK_CUBE_ATT_1LAYER=1` | 1 = a cube render target is drawn through its first face only, not all six layers |
| `DM_VK_CROSS_BRIDGE=1` | 1 = bridge cross-chunk vertex, index and indirect buffers across pool chunks (gfx_vk_core.c vk_cross_buf); 0 = off |
| `DM_VK_ALPHA_TEST=1` | 1 = apply NVN's alpha test (SetAlphaTest / SetAlphaRef): fragments whose colour-0 alpha fails the comparison are discarded |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1. Other updates are not tested.

## Frame rate

- 30 fps (as on Switch).
- On the AYN Odin 2 it holds 30 in the first mission's battles and cutscenes. GPU time is 25 to 27 ms a frame at 1600x900 (docked), with spikes to 29 ms, under the 33 ms a frame at 30 fps allows.
- The game starts in handheld mode (1280x720). In docked mode (1600x900), the in-engine cutscenes after the boss battle hold the GPU at 99% usage. They drop to 23 or 24 fps, and the sound drifts from the picture.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | Turnip (KIMCHI turnip v26.0.0_R8, Mesa 26.0.0-devel; packed by default) | 1.0.1 | `v0.5.0` | plays: the opening, the first mission's dialogue, cutscenes and battles |
| AYN Odin 3 (Android 15) | Adreno 830 | MrPurple T30 Turnip (`mrpurple_t30.so`: PurpleVK 26.3.0-devel, git-62ac221a33; packed with `--vulkan-driver`) | 1.0.1 | `v0.5.0-184` (main, 2026-12-22) | plays: the opening bicycle section and the floor after it, with `DM_VK_CROSS_BRIDGE=1` |

## Options

- The profile packs Turnip by default (`vulkan_driver turnip`; tested with KIMCHI turnip v26.0.0_R8). The AYN Odin 3 was tested with MrPurple T30 Turnip (`--vulkan-driver` pointing at `mrpurple_t30.so`). `--vulkan-driver system` keeps the device's own Qualcomm driver, which was not tested.
- Lower render resolution (opt-in): the profile does not set it, because the picture looks noticeably softer. To turn it on, add the line `DM_RENDER_SCALE=0.75` to the data pack's `env.txt`, or the row `env	DM_RENDER_SCALE=0.75` to [`android.tsv`](android.tsv) before porting. Then restart the game. At 0.75, handheld renders at 960x540 and docked at 1152x648. This lowers the GPU load, for example to play docked.
- Keep the profile's env rows. Without them the game loses the GPU in the first mission, the floor is missing after its cutscenes, and black streaks cover the truck "Shoot" section (see the comment header of [`android.tsv`](android.tsv)).

## Quirks and known issues

- After the first mission's cutscenes the floor is not drawn. A 4.6 MB vertex range crosses the end of a 256 MB pool chunk, and the GPU reads zeros past it. The profile sets `DM_VK_CROSS_BRIDGE=1` (#646), which bridges such ranges across the chunks. Ports made before this row was added lack it: add the line `DM_VK_CROSS_BRIDGE=1` to the data pack's `env.txt` and restart the game.

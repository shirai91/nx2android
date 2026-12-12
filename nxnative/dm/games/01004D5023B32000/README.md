<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Ryza 2: Lost Legends & the Secret Fairy DX

![Atelier Ryza 2: Lost Legends & the Secret Fairy DX](../../../../docs/images/atelier-ryza-2-dx.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01004D5023B32000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v65536 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13; Mesa Turnip KIMCHI v26.0.0_R8) |
| App package | `org.nx2a.atelierryza2dx` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_FS_RO_DIRCOUNT_ONCE=1` | 1 = GetDirectoryEntryCount counts a directory handle of a read-only mount once and keeps the answer (a game that asks before every entry it reads: Atelier Ryza … |
| `DM_FS_RO_DIRFD=1` | 1 = on a read-only mount, OpenFile (read-only) and OpenDirectory open the name relative to its directory kept open, GetEntryType answers from the name index's … |
| `DM_VK_CROSS_BRIDGE=1` | 1 = bridge cross-chunk vertex, index and indirect buffers across pool chunks (gfx_vk_core.c vk_cross_buf); 0 = off |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0 (v65536, main build `77ba4bbaf3564f33da84d3c8ad351d0c`). The base game alone was not tested.

## Frame rate

- 30 fps, as on the Switch. The game itself asks for 30 fps in the field. Its title, loading and menu screens ask for 60, and the profile holds them at 30 (`fps_ceiling 30`).
- In the field the GPU needs 24-26 ms a frame and is about 72% busy at its top clock, so 60 fps is out of reach.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | Mesa Turnip KIMCHI v26.0.0_R8 (`--vulkan-driver`) | 1.1.0 (v65536) | `v0.5.0` | plays: the title, a new game's opening, Load Game, the field; no graphical or audio glitches |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with KIMCHI turnip v26.0.0_R8). The device's own Qualcomm Vulkan driver was not tested.
- The profile sets these for you:

| Setting | What it does |
|---|---|
| `fps_ceiling 30` (game.tsv) | Holds the title, loading and menu screens at 30 fps. Porter's `--fps60` lifts it. |
| `pacing fixed30` | A steady 30 fps target with the adaptive frame rate off. |
| `android_fetch1d buffer`, `android_tbuf_2d_row on` (game.tsv) | Read the texture buffers the game's skinning shaders fetch from. Without them the characters draw wrong. |

- Tried and left out: `TU_DEBUG=sysmem` (the field drew more battery current with it) and dynamic resolution. Lowering the engine's own 3D resolution (1920x1080 down to 1440x810) gave no GPU gain, and `DM_DYN_SCALE` changes nothing in this game.

## Quirks and known issues

- On a first launch, the shaders of a place build behind its loading screen.
- 8 shaders print a `[RED]` "reads texture slot N as a texel buffer but a texture of target 1 is bound" line in the log (`269f64bd2d41279f` slots 0 and 1, `786729fa8e95596d` slots 16-18 and 20, `d9d6d8a8e907d78f`, and slot 20 of `61214045037cfe52`, `0442cee8af5b7903`, `4c4527d6b21ececc`, `3440f5a75b174028`, `e64ee125c53ad81c`). The game binds a compressed 512x512 or 4x4 texture there, not a buffer. The characters draw right, so these look like stale or placeholder bindings. No visible effect was found.
- The log has a `yield watchdog` red line once a run, about a minute after launch: the main thread yields about 60,000 times a second for 30 s. Frames stay at 30 fps and nothing looks wrong.
- In one scene Patricia's hair was drawn pink. It went back to normal after a restart of the game, and it did not come back after a clean reinstall. The cause is unknown.
- Experimental: played for a bit over an hour (title, a new game, Load Game, the first ruins, battles and synthesis).
- Not tested: the later story and the DLC.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Ryza: Ever Darkness & the Secret Hideout DX

![Atelier Ryza: Ever Darkness & the Secret Hideout DX](../../../../docs/images/atelier-ryza-1-dx.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100199023B2E000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v65536 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13; Mesa Turnip KIMCHI v26.0.0_R8) |
| App package | `org.nx2a.atelierryza1dx` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `TU_DEBUG=sysmem` | - |
| `DM_FS_RO_DIRCOUNT_ONCE=1` | 1 = GetDirectoryEntryCount counts a directory handle of a read-only mount once and keeps the answer (a game that asks before every entry it reads: Atelier Ryza … |
| `DM_FS_RO_DIRFD=1` | 1 = on a read-only mount, OpenFile (read-only) and OpenDirectory open the name relative to its directory kept open, GetEntryType answers from the name index's … |
| `DM_VK_CROSS_BRIDGE=1` | 1 = bridge cross-chunk vertex, index and indirect buffers across pool chunks (gfx_vk_core.c vk_cross_buf); 0 = off |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.2.0 (v65536, main build `b1c897c145e684a16c0be1a9b96c4dcd`). The base game alone was not tested.

## Frame rate

- 30 fps, as on the Switch. The game itself asks for 30 fps in the field. Its title, loading and menu screens ask for 60, and the profile holds them at 30 (`fps_ceiling 30`). The menus run on real time, so their animations keep their speed. With the main menu open, this saves about 15% battery current (657 mA against 770 mA on the Odin 2).
- In Kurken Island's town the GPU is about 75% busy at its top clock, and the battery current is about 1.5 A on average, with short peaks near 2 A. 60 fps is out of reach: a forced 60 fps test did not get there.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | Mesa Turnip KIMCHI v26.0.0_R8 (`--vulkan-driver`) | 1.2.0 (v65536) | `v0.5.0` | plays: the title, the prologue, saving and loading, battles, Kurken Island's town, the main menu; no graphical or audio glitches |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with KIMCHI turnip v26.0.0_R8). The device's own Qualcomm Vulkan driver was not tested.
- The profile sets these for you:

| Setting | What it does |
|---|---|
| `TU_DEBUG=sysmem` | Turnip only. Draws straight to memory instead of in tiles (GMEM). The game splits its G-buffer work into six render passes in a row on the same targets, and tiling loads and stores them for each pass. In the town this costs about 4% less battery current (1.50 A against 1.56 A) and 2 points less GPU time, with the same picture. |
| `fps_ceiling 30` (game.tsv) | Holds the title, loading and menu screens at 30 fps. Porter's `--fps60` lifts it. |
| `pacing fixed30` | A steady 30 fps target with the adaptive frame rate off. |

## Quirks and known issues

- On a first launch, the shaders of a place build behind its loading screen. With fresh caches, the town showed no stutters while playing.
- No graphical or audio glitches were seen in the tested scope (saving and battles included).
- 3 shaders read slots that the port fills with zeros (a `[RED]` "reads zeros" line in the log). No visible effect was found.
- Not tested: the later story, synthesis in depth, and the DLC.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Escha & Logy: Alchemists of the Dusk Sky DX

![Atelier Escha & Logy: Alchemists of the Dusk Sky DX](../../../../docs/images/atelier-escha-logy-dx.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100E5600EE8E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v0 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13; MrPurple Turnip T30) |
| App package | `org.nx2a.ateliereschalogy` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 (v0, main build `4bbb3b3455d306c691e29821e2999583`). No update was tested.

## Frame rate

- 30 fps, as on the Switch. The game runs at the same speed at 30 and at 60.
- 60 fps works on the Odin 2: port with `--fps60`, or put `DM_FPS_CEILING=0` in the data pack's `env.txt`. It held 60 in the town and in the atelier, for about a third more battery current (about 850 mA instead of 640 mA in the atelier).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 (`--vulkan-driver`) | 1.0.0 (v0) | `v0.5.1` | plays: the title, the prologue, saving and loading, the town, the atelier, synthesis, the first gathering area, battles; no graphical or audio glitches |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with MrPurple Turnip T30). The device's own Qualcomm Vulkan driver was not tested.
- `--fps60` for 60 fps (see above).
- The profile sets these for you:

| Setting | What it does |
|---|---|
| `pacing fixed30`, `fps_ceiling 30` (game.tsv) | A steady 30 fps target with the adaptive frame rate off. |
| `DM_VK_ASYNC_PIPE=0` | New pipelines are built at once, so nothing is missing from the picture on a first visit. Without it, the atelier first faded in as Escha alone in a black room. |

## Quirks and known issues

- The first visit to a place, or the first use of an effect, can hold the picture for a moment (about 0.1 s, up to a second behind a loading screen) while its pipelines are built. They are kept for the next time.
- Not tested: the later story, the DLC, and the RomFS on an SD card.

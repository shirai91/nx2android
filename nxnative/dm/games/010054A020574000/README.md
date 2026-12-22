<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Yumia: The Alchemist of Memories & the Envisioned Land

![Atelier Yumia: The Alchemist of Memories & the Envisioned Land](../../../../docs/images/atelier-yumia.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010054A020574000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.t010054a020574000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_AUDREN_CATCHUP_FRAMES=200` | catch-up frames (a frame rendered on the updating thread when nothing was rendered since the last update) only while fewer than this many frames have been … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (`v65536`, main build `8e04dbb4c7bdcffd56b61efd5d0ce23f`). The base game alone was not tested.

## Frame rate

- 30 fps in the field, the game's own pacing (as on the Switch). The title, menus and loading screens hold at 30 too. Frame work is about 33 ms a frame on the Y700.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB322FC (Android 16) | Adreno 830 | system Qualcomm 512.800.72 | 1.0.1 (v65536) | `v0.5.0` | plays: cold boot, Simplified Chinese first-run settings and the autosave notice, the opening, the first battle tutorial and skill use, loading a save, the field, the pause menu and the options screen |

## Options

- None: the default options work (the system Qualcomm Vulkan driver; Turnip is not needed). The profile sets `DM_AUDREN_CATCHUP_FRAMES=200` (see the top of this page).

## Quirks and known issues

- Keyguide hints are drawn from the `001_keyguide_nx` atlas as on the Switch (the `A` of the autosave notice's close button, the option hints such as `R`/`B`/`+`/`Y`): the profile's `tex_flush_upload` and `tex_dirty_upload` upload the atlas, which the game fills from the CPU in a CPU-uncached pool without a flush.
- On main the log shows a few `[RED] ... reads a dummy` lines for texture buffers bound in slots the keyguide vertex shaders `d383f5ed4a9f79d9` and `b9cddf2137cc9b62` read as 2D rows (and a few other shaders); no visible effect was seen in the tested scenes.
- Not tested: the later story, battles in depth, DLC and 60 fps.

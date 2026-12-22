<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Yumia: The Alchemist of Memories & the Envisioned Land

![Atelier Yumia: The Alchemist of Memories & the Envisioned Land](../../../../docs/images/atelier-yumia-western.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100544020572000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v917504 (1.7.0) AYN Odin 3 (Adreno 830, Android 15); system driver; AYN Thor (Adreno 740, Android 13), Turnip Gen8 V39 |
| App package | `org.nx2a.atelieryumia` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_AUDREN_CATCHUP_FRAMES=200` | catch-up frames (a frame rendered on the updating thread when nothing was rendered since the last update) only while fewer than this many frames have been … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.7.0 (`v917504`) with the DLC packs beside it. Other updates were not tested.

## Frame rate

- 30 fps (as on Switch) in the field, the battles and the menus, held on the AYN Odin 3.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 3 (Snapdragon 8 Elite, Android 15) | Adreno 830 | system | 1.7.0 | `v0.5.1` | plays: the first-launch options, the prologue, the first field and the tutorial battle, the autosave, loading it after a restart (about 25 minutes) |
| AYN Thor (Snapdragon 8 Gen 2, Android 13), underclocked: GPU at most 680 MHz | Adreno 740 | Turnip Gen8 V39 | 1.7.0 | `v0.5.1` | plays at 30 fps: the first-launch options and the opening cutscene; short hitches in the cutscene |

## Options

- Port with the language you want to read (`--language`, e.g. `de`): the game starts in it. The text language can also be changed later in the game's options (Text Language).

## Quirks and known issues

- Only the prologue was tested; later areas, synthesis and the DLC content were not.

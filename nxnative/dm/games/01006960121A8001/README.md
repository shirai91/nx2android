<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Piczle Lines DX

![Piczle Lines DX](../../../../docs/images/piczle-lines-dx.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01006960121A8001` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v0 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.piczlelinesdx` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_CPU_TEX2D_FIRST_USE=1` | 1 = 2D textures the CPU writes are uploaded at their first use, not at creation |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 of the Piczle Lines DX Bundle (Piczle Lines DX shows v1.5 in its menu). Other updates are not tested.

## Frame rate

- 60 fps, as on the Switch.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.0 | `v0.5.1` | plays: the main menu, Puzzle Mode, the tutorial puzzle solved by touch |

## Options

- Port program 1 of the bundle: `python -m porter port <game folder> --program 1`. The bundle's other game is program 2.
- Lines are drawn by dragging a finger on the touch screen, or with the stick and ZL / ZR.

## Quirks and known issues

- None known.

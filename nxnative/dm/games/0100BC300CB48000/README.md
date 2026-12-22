<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# FINAL FANTASY X/X-2 HD Remaster

![FINAL FANTASY X/X-2 HD Remaster](../../../../docs/images/final-fantasy-x-x-2-hd-remaster.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100BC300CB48000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.0 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.finalfantasyx` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_CPU_TEX2D_FIRST_USE=1` | 1 = 2D textures the CPU writes are uploaded at their first use, not at creation |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 with both add-ons (1 and 2). FINAL FANTASY X-2's data is in add-on 1.

## Frame rate

- 30 fps, as the game asks for; the naming screen runs at 60. There is no 60 fps choice.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.0 | `v0.5.1` | The collection menu, FINAL FANTASY X's opening scene to its end, a new game up to the first walk in Zanarkand, with German text. Saving, battles, FINAL FANTASY X-2, Eternal Calm and Last Mission were not played |

## Options

- None: the default options work.

## Quirks and known issues

- The data pack is 29 GB.

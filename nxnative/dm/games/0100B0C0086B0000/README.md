<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Mega Man 11

![Mega Man 11](../../../../docs/images/mega-man-11.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100B0C0086B0000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.megaman11` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_ALPHA_TEST=1` | 1 = apply NVN's alpha test (SetAlphaTest / SetAlphaRef): fragments whose colour-0 alpha fails the comparison are discarded |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (`v65536`). Port the base game together with this update.
- The DLC (the Wily Numbers instrumental stage tracks, `0100B0C0086B1001`) is found: the game says so at start, and the music is chosen in the options menu.

## Frame rate

- 60 fps, as on the Switch, in the menus and in the start of all eight Robot Master stages: frame time p50 16.6 ms, GPU about 4 ms a frame on a Legion Y700 (2025) with Turnip.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (2025, TB322FC) | Adreno 830 | Turnip | 1.0.1 (v65536) | `v0.5.1` | playable: intro, title, options, new game, story, stage select, the start of all eight stages, Dr. Light's Lab, save and load, 30-minute soak; sound checked with a recording of the output (no repeats, gaps or clicks) |

## Options

- None: the default options work. The profile packs Mesa's Turnip driver (`vulkan_driver turnip`); keep it. With Qualcomm's own driver the start of Bounce Man's stage shows black blocks for about 3 seconds.

## Quirks and known issues

- None known. The bosses were not fought to the end and the Wily stages were not reached in the test.

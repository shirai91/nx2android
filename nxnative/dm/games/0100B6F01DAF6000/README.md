<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Cardfight!! Vanguard Dear Days 2

![Cardfight!! Vanguard Dear Days 2](../../../../docs/images/cardfight-vanguard-dear-days-2.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100B6F01DAF6000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v1441792 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.vanguarddeardays2` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_FMT_4444=1` | 1 = NVN RGBA4 textures (format 0x39) get VK_FORMAT_A4B4G4R4_UNORM_PACK16 where the device samples it, not the 16-bit table value (64033, not a format); Star … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.7.2.
- The profile was checked with `v1441792` (the `tested` row of android.tsv).

## Frame rate

- 30 fps, 60 with the 60 fps box.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) | Adreno 740 | Turnip | 1.7.2 (v1441792) | `v0.4.0` | playable |
| AYN Odin 3 (Snapdragon 8 Elite, Adreno 830, Android 15) | Adreno 830 | MrPurple T30 (Turnip) | 1.7.2 (v1441792) | `v0.5.0-162` (`a4b132f`) with `DM_VK_FMT_4444=1` | playable: tutorial battle field draws in full |

Tested on the AYN Odin 2 with a Turnip driver, and on the AYN Odin 3 with the MrPurple T30 Turnip driver.

## Options

- Tested with the Turnip Vulkan driver: port with it (`--vulkan-driver`).

## Quirks and known issues

- Before `DM_VK_FMT_4444=1`, the tutorial battle field lost its gray zone frames, R circles and damage/trigger/deck boxes on the AYN Odin 3 (MrPurple T30). The tutorial's first frame uploads an RGBA4 texture (format 0x39) whose image was made in an invalid VkFormat, and the GPU dropped that whole submission, with the copies of the board's object records.

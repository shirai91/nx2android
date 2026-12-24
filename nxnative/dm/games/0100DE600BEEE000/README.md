<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Saints Row: The Third - The Full Package

![Saints Row: The Third - The Full Package](../../../../docs/images/saints-row-the-third.jpg)

| | |
|---|---|
| Status | **wip** |
| Title ID | `0100DE600BEEE000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.6.1 Lenovo Legion Tab TB390FU (Snapdragon 8s Gen 4, Adreno 825, Android 17) |
| App package | `org.nx2a.t0100de600beee000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_LIN_COPY_BACK=1` | 1 = a texture copy into a LINEAR (or 1x1) texture in CPU-visible memory also copies the region back to its storage, so the CPU reads what the GPU copied … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.6.1 (v458752). The base game alone was not tested.

## Frame rate

- About 40 fps in the first mission on the Legion Tab, 60 fps in the menus. The open city was not tested.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Tab TB390FU (Android 17) | Adreno 825 | system (Qualcomm 512.800.75) | 1.6.1 | `v0.5.1` | plays: the intro, the menus, the first mission up to "GO UPSTAIRS" (over 6 minutes) |

## Options

- None: the default options work. English was tested.

## Quirks and known issues

- Not tested: saving and loading a campaign, the open city, vehicles, co-op, docked mode, a controller and Turnip. Save early and check that the save loads.

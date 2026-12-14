<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Moving Out

![Moving Out](../../../../docs/images/moving-out.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100C4C00E73E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v393216 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.movingout` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_AUDREN_EVENT_DIRECT=1` | the renderer handle's second word is the event itself, not a slot that points to it: the host's event check runs on SDK 10 and older too (Refunct's SDK 6.4.0 … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.6 (shown in game as v1.3.4833.60), with the DLC.
- The profile was checked with `v393216` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch, docked and handheld. Loading a level can drop the frame rate for a few seconds.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.6 (v393216) | `v0.5.1` | plays: the menus, a new game, the DLC coworkers, the training video, the first tutorial level, continuing the save after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- The Team17 logo and the training video do not end by themselves: they stop on their last frame. Press A to go on.
- Black bars at the sides of the training video are normal: the video is 4:3.
- Black bars above and below the picture are normal: the game is 16:9.

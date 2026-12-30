<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Rune Factory 5

![Rune Factory 5](../../../../docs/images/rune-factory-5.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01002F7013224000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v131072 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.runefactory5` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_CPU_TEX2D_FIRST_USE=1` | 1 = 2D textures the CPU writes are uploaded at their first use, not at creation |
| `DM_VK_PACE_MEASURE=1` | 1 = the panel's vsync is measured from the frames' actual present times, and the game and the display cadence are paced on it instead of 1/60 s |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (`v131072`). Other updates are untested.

## Frame rate

- 30 fps in the world, as on the Switch; menus and loading screens run at 60.
- 60 fps with porter's `--fps60` (60 fps toggle). The game's speed stays normal: game time follows real time, and a run forward shows the same picture at the same moment as at 30. In a run to the side the camera
  swings round about 0.1 s later than at 30. On the AYN Odin 3 the town held 60 while running and turning the camera, with the GPU busy for 5 to 11 ms of each 16.7 ms frame. Fights and story scenes are
  unchecked at 60, and slower devices may not hold it.
- Every shown frame gets the same number of the game's fixed steps (`patches.py`): 2 at 30 fps, 1 at 60. Without that the camera jumps a little about once a second in a steady turn.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 | Adreno 740 | system | 1.0.2 | `v0.4.0` | plays: the title, a loaded save, the town outdoors |
| AYN Odin 3 | Adreno 830 | MrPurple Turnip T30 | 1.0.2 | `v0.5.1` | plays: a loaded save, the town, at 30 and at 60 fps |

## Options

- None needed. `--fps60` is optional, see [Frame rate](#frame-rate).

## Quirks and known issues

- Experimental: tested only up to a loaded save and the town; longer play is unchecked.
- The first run after install hitches (frames up to about 200 ms) while it builds its pipelines; this stops once the cache is warm.
- Grass and ground textures can look soft; not yet compared with the Switch.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Voxelgram

![Voxelgram](../../../../docs/images/voxelgram.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100082010A4E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v458752 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.voxelgram` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 2.1.11.
- The profile was checked with `v458752` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 2.1.11 (v458752) | `v0.5.1` | plays: the title, a puzzle solved with buttons, the save loaded after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- The game saves on its own auto-save timer, not when you solve a puzzle. If you close the app less than about a minute after you solve a puzzle, the game does not keep that puzzle. The timer is in the game's own code (AUTO_SAVE_INTERVAL), not in the port.

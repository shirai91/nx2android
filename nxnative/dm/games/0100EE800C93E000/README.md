<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# BlazBlue Centralfiction Special Edition

![BlazBlue Centralfiction Special Edition](../../../../docs/images/blazblue-centralfiction-special-edition.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100EE800C93E000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.blazbluecentralfiction` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (`v65536`), the base game with its update NSP. Other updates were not tested.

## Frame rate

- 60 fps, as on the Switch: menus, movies and battles hold 60 fps with no dropped frames on the tested device.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.1 | `v0.5.0` | plays: the opening movie, the title, the menus, Tutorial Mode, Training Mode, 30 minutes of Arcade Mode and its story scenes |

## Options

- None: the default options work.

## Quirks and known issues

- The game draws at 1280x720 in docked and handheld mode, as on the Switch; the app scales it to the screen.
- Online play (Network) was not tested.

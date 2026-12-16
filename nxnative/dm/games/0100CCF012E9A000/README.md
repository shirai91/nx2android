<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ENDER LILIES: Quietus of the Knights

![ENDER LILIES: Quietus of the Knights](../../../../docs/images/ender-lilies.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100CCF012E9A000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v458752 1.1.5c AYN Odin 2 (Adreno 740, Turnip) |
| App package | `org.nx2a.enderlilies` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Tested with update v458752 (1.1.5c) on top of the base game. Other updates were not tried.

## Frame rate

- 60 fps, the game's own rate, on the tested device. The profile locks it there whatever the 60 fps option says. The game steps by the time that really passed, so it also runs at normal speed at 30 fps, but 60 fps is how it was made and it is light enough on the Odin 2 (about 0.95 A drawn from the battery in play, GPU about 40 to 55 %).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 | Adreno 740 | KIMCHI turnip v26.0.0_R8 | 1.1.5c | `v0.4.0` | plays: the title, a new save, the opening areas |

## Options

- Port with `--vulkan-driver` set to KIMCHI turnip v26.0.0_R8 (`vulkan.ad07xx.so`). No other option is needed.

## Quirks and known issues

- None known. A fresh install (no captured shaders, no pipeline cache) played the opening with no graphical glitches.

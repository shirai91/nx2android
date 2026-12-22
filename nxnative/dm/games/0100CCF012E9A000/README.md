<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ENDER LILIES: Quietus of the Knights

![ENDER LILIES: Quietus of the Knights](../../../../docs/images/ender-lilies.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100CCF012E9A000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v458752 1.1.5c AYN Odin 2 (Adreno 740, Turnip) |
| App package | `org.nx2a.enderlilies` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Tested with update v458752 (1.1.5c) on top of the base game. Other updates were not tried.

## Frame rate

- The game runs at its own rate, with no lock: the profile has no `fps_ceiling` or `DM_FPS_PIN` row, so the game presents at its own interval. That was 60 fps on the tested device. The game steps by the time that really passed, so it also runs at normal speed at 30 fps. It is light on the Odin 2 (about 0.95 A drawn from the battery in play, GPU about 40 to 55 %).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 | Adreno 740 | KIMCHI turnip v26.0.0_R8 | 1.1.5c | `v0.5.0` | plays: the title, a new save, the first hour of the game |

## Options

- Port with `--vulkan-driver` set to KIMCHI turnip v26.0.0_R8 (`vulkan.ad07xx.so`). No other option is needed.

## Quirks and known issues

- Experimental for now: only about the first hour of the game was played. Later areas, bosses and effects were not tested, so they may show graphical glitches, missing shaders or crashes.
- In that first hour no issue was seen. A fresh install (no captured shaders, no pipeline cache) played the opening with no graphical glitches.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Freddy Fazbear's Pizzeria Simulator

![Freddy Fazbear's Pizzeria Simulator](../../../../docs/images/freddy-fazbears-pizzeria-simulator.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01009C000E442000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.fnafps` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_GL_ZERO_TEX=1` | a 2D texture made with no data (glTexStorage2D, glTexImage2D with no pixels) is cleared to 0, as the Switch's driver gives it; Adreno hands out old memory |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (v65536). Other updates are not tested.

## Frame rate

- 60 fps, as on Switch.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.1 (v65536) | `v0.5.1` | plays: the title, the main menu, Design Pizza, the Pizzeria arcade mini-game |

## Options

- None: the default options work.

## Quirks and known issues

- The night part (the office, salvage) and the saves are not checked: they come after the arcade mini-game.
- The game draws a 16:9 picture: on a 16:10 screen there are black bars above and below it.

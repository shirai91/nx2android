<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Graveyard Keeper

![Graveyard Keeper](../../../../docs/images/graveyard-keeper.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100B6800B5C8000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v393216 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.graveyardkeeper` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.3.10 (shown in game as ver. 1.310).
- The profile was checked with `v393216` (the `tested` row of android.tsv).

## Frame rate

- 60 fps (30 on Switch), at the right game speed. Steady in the village, docked and handheld.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.3.10 (v393216) | `v0.5.1` | plays: the title, a new game, the intro, the house, the village, the first tutorial tasks |

## Options

- None: the default options work.

## Quirks and known issues

- Black bars above and below the picture are normal: the game is 16:9, and its cutscenes add wider bars of their own.
- Rooms are drawn on black, as on the Switch.
- The HUD comes in step by step during the tutorial; an empty screen corner at the start is not a bug.
- The game saves when you sleep in your bed. In the first tutorial steps the bed answers "Can't do that right now.", so there is no save slot yet; a save slot was not tested.

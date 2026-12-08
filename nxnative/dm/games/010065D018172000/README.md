<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Moving Out 2

![Moving Out 2](../../../../docs/images/moving-out-2.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010065D018172000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v327680 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.movingout2` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.3.315 (shown in game), with the DLC.
- The profile was checked with `v327680` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch, docked and handheld.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.3.315 (v327680) | `v0.5.1` | plays: the intro, the menus, a new game, the first level, loading the save after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- At each start the game shows Team17's licence agreement (EULA). Choosing Decline still lets you play offline; online play was not tested.
- Black bars above and below the picture are normal: the game is 16:9.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# HARVESTELLA

![HARVESTELLA](../../../../docs/images/harvestella.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100521017B2A000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 (1.0.2) AYN Thor and Odin 2 Mini (Adreno 740), AYN Odin 3 (Adreno 830); Turnip StevenMX V39 (patched) |
| App package | `org.nx2a.harvestella` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (`v131072`). Other updates were not tested.

## Frame rate

- 30 fps and 60 fps in all areas played so far, with dips in some scenes.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Snapdragon 8 Gen 2, Android 13) | Adreno 740 | Turnip (StevenMX V39, patched) | 1.0.2 | `v0.5.1` | plays: about 3 to 4 hours from a new save; the map sometimes misses its outlines |
| AYN Odin 2 Mini (Snapdragon 8 Gen 2) | Adreno 740 | Turnip (StevenMX V39, patched) | 1.0.2 | `v0.5.1` | plays: the title, a new save, the first area |
| AYN Odin 3 (Snapdragon 8 Elite) | Adreno 830 | Turnip (StevenMX V39, patched) | 1.0.2 | `v0.5.1` | plays: the title, a new save, the first area |

## Options

- None: the default options work.

## Quirks and known issues

- The map sometimes renders incompletely: its markers show, but the outlines of the land are missing. Not fixed yet.

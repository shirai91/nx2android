<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Tales of Berseria Remastered (Western release)

![Tales of Berseria Remastered (Western release)](../../../../docs/images/tales-of-berseria-remastered.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100C2801F22C000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v262144 (1.0.5) AYN Thor and Odin 2 Mini (Adreno 740), AYN Odin 3 (Adreno 830); Turnip StevenMX V39 (patched) |
| App package | `org.nx2a.talesofberseriaremastered` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.5 (`v262144`). Its main module is the same build as the Asia release's (`01003FD01F22E000`), so the Asia profile's `patches.py` fix for the opening white-screen freeze applies to it too (patches go by module build). Other updates were not tested.

## Frame rate

- 60 fps on AYN Odin 3; 30 fps on AYN Odin 2 Mini and AYN Thor.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Snapdragon 8 Gen 2, Android 13) | Adreno 740 | Turnip (StevenMX V39, patched) | 1.0.5 | `v0.5.1` | plays: the title, a new save, the first area (about 1 hour in all) |
| AYN Odin 2 Mini (Snapdragon 8 Gen 2) | Adreno 740 | Turnip (StevenMX V39, patched) | 1.0.5 | `v0.5.1` | plays: the title, a new save, the first area |
| AYN Odin 3 (Snapdragon 8 Elite) | Adreno 830 | Turnip (StevenMX V39, patched) | 1.0.5 | `v0.5.1` | plays: the title, a new save, the first area |

## Options

- None: the default options work.

## Quirks and known issues

- None known.

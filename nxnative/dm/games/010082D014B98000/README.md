<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Wife Quest

![Wife Quest](../../../../docs/images/wife-quest.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010082D014B98000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.2 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.wifequest` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v131072). The base game alone was not tested.

## Frame rate

- 60 fps on the AYN Thor, with single late frames. The GPU is about 20% busy at its lowest clock and the game takes about one CPU core.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.2 | `v0.5.1` | plays: the opening, a new game, the first two areas up to the first enemies, save and load |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with Turnip Gen8 V39-patched). The device's own Vulkan driver was not tested.
- The game follows the port's `--language`; German was tested. Its own settings menu changes the language too.

## Quirks and known issues

- None known.
- Not tested: the later areas, the bosses, the magic mode, docked mode and the on-screen gamepad.

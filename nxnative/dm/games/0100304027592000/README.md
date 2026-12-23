<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Urban Jungle

![Urban Jungle](../../../../docs/images/urban-jungle.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100304027592000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.1 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.urbanjungle` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (v65536) with the Brother's Wedding Story DLC. The base game alone was not tested.

## Frame rate

- 60 fps on the AYN Thor. The GPU needs about 8 ms a frame and the game takes about one CPU core.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.1 | `v0.5.1` | plays: the opening, the whole first chapter, the start of the second, save and load |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with Turnip Gen8 V39-patched). The device's own Vulkan driver was not tested.
- The game follows the port's `--language`; German was tested. Its own settings menu changes the language too.

## Quirks and known issues

- The DLC is in the game's menu from the start and opens after chapter 3, as the game itself says.
- The symbols with an L or R below a small arrow mean pressing the stick (L3: new plants, R3: next chapter).
- The game saves by itself at certain points. A coin earned just before the app was killed was gone after the restart.
- Not tested: the second chapter past its start, the later ones, the DLC's story, the creative mode, docked mode and the on-screen gamepad.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Village in the Shade

![Village in the Shade](../../../../docs/images/village-in-the-shade.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100254027E50000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16; Mesa Turnip) |
| App package | `org.nx2a.villageintheshade` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.3.0 (shown in game as Ver. 1.30).
- The profile was checked with `v65536` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch. Steady in the village and the forest, docked and handheld.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | Turnip (packed by default) | 1.3.0 (v65536) | `v0.5.1` | plays: the first settings, character creation, the mode choice, the intro, the forest, map changes, saving and loading after a restart |
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.3.0 (v65536) | `v0.5.1` | plays, but a checkerboard covers much of the picture for about a second while walking across a map |

## Options

- None: the port packs the Turnip driver by itself (`vulkan_driver turnip`).

## Quirks and known issues

- With the device's own Qualcomm driver, a coarse checkerboard flashes over the picture while walking across a map. Turnip, which the port packs by default, does not show it.
- Black bars above and below the picture are normal: the game is 16:9. The intro adds its own cinematic bars.
- The village is dim in the evening: this is the game's own lighting, as on the Switch.

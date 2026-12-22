<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# PowerWash Simulator

![PowerWash Simulator](../../../../docs/images/powerwash-simulator.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100926016012000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.11.0 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.powerwashsimulator` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.11.0 (v1245184) with the three add-ons whose files are only licences. The base game alone was not tested.

## Frame rate

- 30 fps, held (GPU about 4 ms a frame on the tested device). This is the game's own limit. `porter port --fps60` was not tested.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.11.0 | `v0.5.1` | Playable: the menus, the first career job (the van), its save and the save's return after a restart. Later jobs, the add-ons' content and online play were not tried |

## Options

- None: the default options work. The game has German text.

## Quirks and known issues

- The first launch shows the licence agreement: scroll to its end, then the button to accept works.

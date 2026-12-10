<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Monster Hunter Rise

![Monster Hunter Rise](../../../../docs/images/monster-hunter-rise.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100B04011742000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v2228224 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.mhrise` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 with update 16.0.2 (Sunbreak included in the update data). Other updates are not tested.

## Frame rate

- 40 fps in Kamura village and 60 fps in the Shrine Ruins (the adaptive limiter; 30 fps on the Switch).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 16.0.2 | `v0.5.1` | runs: the title, character creation, saving, the opening, Kamura village, loading the save; the first quest's field (Shrine Ruins); village ground has holes; large-monster hunts not checked |

## Options

- None: the default options work.
- The hunter's name is typed on the on-screen keyboard: tap the keys on the touch screen.

## Quirks and known issues

- Parts of the ground in Kamura village are not drawn: the sky shows through. The places are the same each time. You can still walk over them. The cause is not found yet.
- Large-monster hunts are not tested yet, so the game stays experimental.
- The game needs much memory: the GPU heap gives up to 2 GB to the game's mapped memory (`DM_VK_SPARSE_HOME_MB`).

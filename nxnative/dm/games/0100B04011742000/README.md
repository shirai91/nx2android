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

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_MDI=0` | indirect multi-draws with a GPU count (nvnCommandBufferMultiDrawElementsIndirectCount): 1 = only the records below the count the game's GPU culling wrote are … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 with update 16.0.2 (Sunbreak included in the update data). Other updates are not tested.

## Frame rate

- 40 fps in Kamura village (the adaptive limiter; 30 fps on the Switch).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 16.0.2 | `v0.5.1` | runs: the title, character creation, saving, the opening, Kamura village, loading the save; hunts not checked yet |

## Options

- None: the default options work.
- The hunter's name is typed on the on-screen keyboard: tap the keys on the touch screen.

## Quirks and known issues

- Hunts are not tested yet, so the game stays experimental.
- The profile draws every terrain record that the game's GPU culling lists (`DM_VK_MDI=0`). Without it, parts of the ground in Kamura village were not drawn and the sky showed through.
- The game needs much memory: the GPU heap gives up to 2 GB to the game's mapped memory (`DM_VK_SPARSE_HOME_MB`).

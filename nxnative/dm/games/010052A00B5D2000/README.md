<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# LEGO® Harry Potter™ Collection

![LEGO® Harry Potter™ Collection](../../../../docs/images/lego-harry-potter-collection.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010052A00B5D2000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 Samsung Galaxy S23 Ultra SM-S918B (Snapdragon 8 Gen 2, Adreno 740, Android 17) |
| App package | `org.nx2a.t010052a00b5d2000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v131072), the base game with its update. Both games of the collection run: pick LEGO Harry Potter: Years 1-4 or Years 5-7 in the launcher.

## Frame rate

- 30 fps in play, as on the Switch; 60 fps in the launcher and the menus.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Samsung Galaxy S23 Ultra (SM-S918B) | Adreno 740 | system | 1.0.2 | `v0.6.0` | plays: the launcher, Years 1-4 (Diagon Alley, a save from the Switch) and Years 5-7 (the playground level) |

## Options

- None: the default options work. The port reads the game's shaders from its archives on the PC (about 1.5 minutes and 26 GB decoded, no device needed), so every shader is in the app from the first start.

## Quirks and known issues

- The first time a new area or effect appears, the game can stop for a moment while its pipelines are built; the app remembers them, and later starts build them ahead.

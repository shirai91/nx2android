<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Persona 4 Golden

![Persona 4 Golden](../../../../docs/images/persona-4-golden.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010062B01525C000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13), AYN Odin 3 (Adreno 830, Android 15); PurpleVK 26.3 |
| App package | `org.nx2a.persona4golden` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_BIND_SYNC=1` | 1 = a bottom-of-pipe timestamp (Turnip waits for idle to write it) before every graphics pipeline bind, where the bind_sync quirk is on: Turnip (Mesa, … |
| `TU_DEBUG=sysmem` | - |
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v131072). The base game alone was not tested.

## Frame rate

- 30 fps by default, 60 fps with the porter's `--fps60`. The game runs at the same speed at both. On the AYN Odin 2 it holds 60: 56 of 508,500 frames were dropped in 2 h 21 min of play, and 26 of 167,400 in a later 46 minutes.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | PurpleVK 26.3 (`mrpurple_t30.so`, with `--vulkan-driver`) | 1.0.2 (v131072) | `v0.5.1` | plays at 60 fps: the title, a new game's opening, the Velvet Room, about 3 hours by hand up to the start of Yukiko's Castle, with battles and the town, then 46 minutes more, past the start of the castle and in free roam. No graphical glitch seen |
| AYN Odin 3 (Android 15) | Adreno 830 | PurpleVK 26.3 (`mrpurple_t30.so`, with `--vulkan-driver`) | 1.0.2 (v131072) | `v0.5.1` | plays at 60 fps: a session of about 16 minutes with a loaded save, and no coloured squares seen |

## Options

- `--fps60`: 60 fps instead of 30.
- Vulkan driver: port with PurpleVK 26.3 (`--vulkan-driver mrpurple_t30.so`), the driver this page was tested with.

## Quirks and known issues

- The main story was not played through: play reached April 18 of the game's year, in Yukiko's Castle and the free roam after it.
- Mesa's Turnip drivers, PurpleVK among them, can flash small coloured squares on roads and shop windows on the Adreno 740. The profile prevents them (`DM_VK_BIND_SYNC=1`), for about 13 % more GPU work there. Other GPUs and drivers skip it: on the Adreno 830 no squares were seen without it.

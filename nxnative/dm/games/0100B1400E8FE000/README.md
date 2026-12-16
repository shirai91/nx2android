<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Sakuna: Of Rice and Ruin

![Sakuna: Of Rice and Ruin](../../../../docs/images/sakuna-of-rice-and-ruin.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100B1400E8FE000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | 1.0.9 AYN Odin 2 (Adreno 740, Android 13, Turnip) |
| App package | `org.nx2a.sakunaofriceruin` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_ADAPTIVE_FPS=0` | the adaptive frame-rate governor (perf_android.c); 0 = off, the game runs at its own rate |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.9 (v589824). Other updates are not tested.

## Frame rate

- The game's own rates: 60 fps in dungeons and combat, 30 fps in its other scenes (the farm, the village and the cutscenes), as on the Switch. The port follows the game and sets no cap.
- When a dungeon frame runs long, the game drops itself to 30 fps for a moment and goes back to 60. On the AYN Odin 2 this shows as short 25 ms frames in busy combat.
- Combat on the AYN Odin 2 (docked 1080p): about 5.5 W, GPU 77% busy.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | Turnip (KIMCHI turnip v26.0.0_R8, Mesa 26.0.0-devel), packed by default | 1.0.9 | `v0.5.0` | plays: 4 hours, the intro cutscenes, the farm, every map after the postgame and the Amagaeshi Shrine endgame dungeon, with no glitches |

## Options

- The profile packs Turnip by default (`vulkan_driver turnip`; tested with KIMCHI turnip v26.0.0_R8). Without a Turnip driver for the porter, pass `--vulkan-driver <path to the .so>`. `--vulkan-driver system` keeps the device's Qualcomm driver, which also ran the cave.
- Keep the profile's `DM_ADAPTIVE_FPS=0` row. With the governor on, it fought the game's own 60/30 switch and settled at 40 fps.

## Quirks and known issues

- The first launch can stutter while the Vulkan pipeline cache fills (the log says "ignored incompatible or corrupt pipeline cache" after a reinstall).
- The purple fog over the water at the bottom of the cave screen is the game's art, the same on both drivers.

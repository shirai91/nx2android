<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Trials of Mana

![Trials of Mana](../../../../docs/images/trials-of-mana.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100E2D00FE90000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | 1.1.1 Lenovo Legion Y700 TB321FU (Snapdragon 8 Gen 3, Adreno 750, Android 16, Turnip 26.2.3) |
| App package | `org.nx2a.trialsofmana` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- **update 1.1.1** (v196608) of the Korean release (성검전설3), with the game's 1 DLC. Other updates were not tried.

## Frame rate

- 60 fps in play on the tested device: frame work p50 16.7 ms, GPU busy 3–8 ms a frame, and the on-screen counter holds 60.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB321FU) | Adreno 750 | Turnip 26.2.3 | 1.1.1 | `v0.5.0` | plays: the logos, the prologue, the title, a new game with the character select, battles, a save |

## Options

- Game language: **Chinese (Simplified)** (`--language zh-Hans`). The paks carry ZH_CN text; without it the game starts in Korean.
- Vulkan driver: **Turnip** (the profile packs it). On the device's own Adreno driver the first pipelines crash in its shader compiler.
- The in-game settings need nothing special.

## Quirks and known issues

- The DLC content, handheld mode and the chapters after the opening were not tested.
- The first screens take about 30 seconds from launch to the prologue.
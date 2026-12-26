<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Dōkyūsei: Bangin' Summer - Home Edition

![Dōkyūsei: Bangin' Summer - Home Edition](../../../../docs/images/dokyusei-bangin-summer-home-edition.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01008DB0202DA000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.1 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.dokyuseibanginsummer` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.1 (v65536). The base game alone was not tested.

## Frame rate

- 30 fps by default, which saves about a quarter of the CPU's work. The pause menu's Game tab has a **Frame rate** row for 60 fps, the Switch's rate. The game runs at the same speed at both, and both hold on the AYN Thor. The movies are 60 fps files and look smoother at 60.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.1 | `v0.5.1` | plays: the opening movie, the first scenes, save and load, an imported console save |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with Turnip Gen8 V39-patched). It only shows the finished frames: the game draws with the device's own OpenGL ES driver.
- The game has English and Chinese text only; another `--language` gives English.

## Quirks and known issues

- The menu takes about 28 seconds to appear after a start, as the logo, the notice and the title animation play first.
- The name entry's keyboard has a Japanese title: that is the game's own text.
- Not tested: the story past the first choice, the ending movies, the extras, docked mode, touch input and the on-screen gamepad.

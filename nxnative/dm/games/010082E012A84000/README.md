<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# STORY OF SEASONS: Pioneers of Olive Town

![STORY OF SEASONS: Pioneers of Olive Town](../../../../docs/images/story-of-seasons-olive-town.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010082E012A84000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v589824 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13), AYN Odin 3 (Adreno 830, Android 15); MrPurple Turnip T30 |
| App package | `org.nx2a.sosolivetown` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_NGC_CONTENT_VERSION=1` | nn::ngc::ProfanityFilter::GetContentVersion result; unset: 0 |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0 (v589824). Other versions were not tested with this profile.

## Frame rate

- 30 fps by default. For 60 fps, the Switch's rate, port with `--fps60` (the 60 fps option in the porter's window), or change the **Frame rate** row in the pause menu's Game tab. The row switches between 30 and 60 in either port, and the app keeps the last choice made there. The game runs at the same speed at both: 25 minutes on the farm's clock take 24.6 s at 30 fps and 25.0 s at 60.
- On the AYN Odin 2, on a farm full of makers, 30 fps takes about 3.7 W from the battery and 60 fps about 6.2 W (the home screen: 1.9 W). Both hold there.
- On the AYN Odin 3, 60 fps takes about 4 W on the same farm, with the GPU at 55%.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 (`--vulkan-driver`) | 1.1.0 | `v0.5.1` | plays: a new game with the name entry, the farm in Year 2, save and load; then two hours by hand with every location visited and no glitch seen |
| AYN Odin 3 (Android 15) | Adreno 830 | MrPurple Turnip T30 (`--vulkan-driver`) | 1.1.0 | `v0.5.1` | plays: 35 minutes by hand in one session at 60 fps with `--fps60`, 34 of them in handheld mode, with every button of the on-screen gamepad tried and no glitch seen; the Frame rate row switches to 30 and back |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with MrPurple Turnip T30). The device's own Vulkan driver was not tested.
- `--fps60` starts the game at 60 fps (see [Frame rate](#frame-rate)).
- The game follows the port's `--language`; US English was tested.

## Quirks and known issues

- While a new pipeline is built in the background, its draws are left out for a few frames: 118 of 3.6 million in a 7-minute run. Nothing was seen missing in play.
- In that run the sound output stopped once for about 0.2 s and restarted by itself.
- Memory rises from about 1.2 to 2.0 GB in the first 20 minutes and then stays there (35 minutes on the AYN Odin 3).
- Only the MrPurple Turnip T30 driver was tested.
- The main story, more than 40 hours long, was not played through.

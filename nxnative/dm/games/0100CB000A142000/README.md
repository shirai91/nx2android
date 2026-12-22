<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Phoenix Wright: Ace Attorney Trilogy

![Phoenix Wright: Ace Attorney Trilogy](../../../../docs/images/phoenix-wright-ace-attorney-trilogy.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100CB000A142000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.1.0 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.phoenixwright` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed60` | frame pacing preset: DM_FPS_TARGET=60, DM_ADAPTIVE_FPS=0 |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0 (v196608). The base game alone was not tested.

## Frame rate

- 60 fps, fixed (as on Switch). The game moves one step per frame: held at 30 fps it runs at half speed, so there is no 30 fps choice.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.1.0 | `v0.5.1` | Playable: the logos, the menus, the first case from its intro to the courtroom lobby, a save and its load after a restart. Later cases were not played |

## Options

- None: the default options work. The game has German text.

## Quirks and known issues

- On the first launch, the privacy notice offers **Details**, which needs the Switch's web browser: choose **Back**.
- The question before a save is loaded has **No** selected.

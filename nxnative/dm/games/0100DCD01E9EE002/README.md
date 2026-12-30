<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# LUNAR 2: Eternal Blue Complete (Remastered Collection)

![LUNAR 2: Eternal Blue Complete (Remastered Collection)](../../../../docs/images/lunar-2-eternal-blue.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100DCD01E9EE002` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.3 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.lunar2` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed60` | frame pacing preset: DM_FPS_TARGET=60, DM_ADAPTIVE_FPS=0 |
| `DM_LAUNCH_PARAMS=-R\|-O` | the launch parameters a multi-program application's launcher would start this program with, separated by `\|`, the first by default (LUNAR: -R or -O, remastered … |
| `DM_VK_UBO_COMPONENT=1` | 1 = fragment shaders' uniform buffer loads that pick a vector component at a non-constant index load the whole vector and take the component with … |
| `DM_TICK_NAP=100` | a thread that waits by reading the system counter over and over sleeps this many µs (at most 1000) between its reads, after 200 µs of nothing else; 0 = it spins |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.3 (v196608) of LUNAR Remastered Collection. The base game alone was not tested.

## Frame rate

- 60 fps, fixed. The first game of the collection runs at half speed at 30 fps; this one was not measured and keeps 60.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.3 | `v0.5.1` | Playable. Both versions: films, picture and sound are right |

## Options

- Port program 2 of the collection, with a name of its own: `python -m porter port <game folder> --program 2 --app-name "LUNAR 2: Eternal Blue" --icon <picture>` (without the two every game of the collection has the same name and icon). The collection's other game, Silver Star Story, is program 1: an app of its own.
- **Remastered or original version:** the app starts with the remastered one. Press − and + together in the title menu and answer Yes to "return to the start menu": the app starts again with the other version and keeps it for the next starts.

## Quirks and known issues

- The collection's own start menu is not part of the app.

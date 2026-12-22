<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Hatsune Miku: Project DIVA Mega Mix

![Hatsune Miku: Project DIVA Mega Mix](../../../../docs/images/diva-mega-mix.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01001CC00FA1A000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v0 and v393216 Xiaomi 15 Ultra (Snapdragon 8 Elite, Adreno 830, Android 17, Qualcomm 512.800.75) |
| App package | `org.nx2a.divamegamix` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `docked=1` | pause menu default on first launch: docked mode (1) or handheld mode (0) |
| `display=0` | pause menu default on first launch: display |
| `sr=1` | pause menu default on first launch: sr |
| `sharpness=25` | pause menu default on first launch: sharpness |
| `pacing fixed60` | frame pacing preset: DM_FPS_TARGET=60, DM_ADAPTIVE_FPS=0 |
| `DM_VK_WINDOW_GAME_RATE=1` | 1 = the display rate vote follows the game's rate |
| `DM_NVN_ASYNC=1` | asynchronous replay: submissions and presents run on a replay thread, syncs wait for the job's replay and then its GPU fence |
| `DM_YIELD_BACKOFF=100:250` | back off after this many ms of repeated yields (ms[:start ms]); 0 = plain spin |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- US base game (`v0`). Arcade Mode and three complete music videos were tested.
- US update 1.0.6 (`v393216`). The device run used the updated program with base
  resources and 26 add-ons. The update's own merged resources were unavailable.
  The game mounted all 20 song packs. Arcade Mode showed 250 songs on Hard
  and 243 on Normal. Two arrangements of Requiem for the Phantasma share
  one entry. Use **Change Video** to switch between them.

## Frame rate

The game targets 60 fps. On the Xiaomi 15 Ultra, ACUTE, Catch the Wave and
Decorator each averaged about 60 fps over 200 to 205 seconds of base-game
music video playback. These samples exclude loading screens. In ACUTE,
asynchronous replay reduced late or discarded presents from 90 to 3 in a
12,300-frame sample.

On the updated program, Dear averaged 59.94 fps over 190 seconds and
A Song of Wastelands, Forests, and Magic averaged 59.96 fps over 160 seconds.
These figures use submitted frames and elapsed time. Other devices and songs
can differ.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi 15 Ultra, Android 17 | Adreno 830 | Qualcomm system 512.800.75 | Base | `f600f8e` + profile | Opening movie, Arcade Mode, touch input and music videos |
| Xiaomi 15 Ultra, Android 17 | Adreno 830 | Qualcomm system 512.800.75 | 1.0.6 program with base assets | `f600f8e` + profile | Loaded an existing save and finished two DLC music videos |

## Options

The device build used a separate package name, a local launcher icon and an
auto-hiding touch layout. This profile uses the standard Android controls.

Use **Rhythm Game → Arcade Mode**. Select a song with **A**, press **Right**
to choose **Start Music Video**, then press **A** again to watch the performance.
Choose **Hard** to find songs that have no Normal chart. Difficulty selection
does not require playing the chart in Music Video mode.

## Quirks and known issues

- The profile selects the engine's 2560 × 1440 display preset. That increases
  GPU load. Prerecorded video and some effects keep their original resolution.
- Startup screens take about 40 seconds on the tested device. Wait for the
  opening movie before skipping to the title screen.
- Mix Mode motion controls, controller latency, other regions and the complete
  song catalog have not been tested.
- A yield watchdog warning appeared during playback without stopping the video.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Nine Sols

![Nine Sols](../../../../docs/images/nine-sols.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100D810170D0000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v327680 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.ninesols` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_LOW_LATENCY=1` | 1 = low input lag for a game that starts its frames on `nn::vi`'s vsync event: the event is timed so that each frame's GPU work ends just before the display … |
| `DM_ADAPTIVE_FPS=0` | the adaptive frame-rate governor (perf_android.c); 0 = off, the game runs at its own rate |
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.5 (`v327680`). Other updates were not tried.

## Frame rate

- 60 fps at 1080p, as on Switch: 0-1 of 300 frames dropped in play on the AYN Odin 2. A few frames are late while an area loads.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13, 60 Hz) | Adreno 740 | MrPurple Turnip T30 (`mrpurple_t30.so`, PurpleVK 26.3.0-devel) | 1.5 (v327680) | `v0.5.1` | plays: the title, a new game, the opening, the first caves (jumps, ropes, grappling hook, sword), a save, Continue after a restart; then two long sessions by hand, 68 and 91 minutes, as far as the middle of the Radiant Pagoda, with no crash and no graphical or audio glitch seen |

## Options

- Vulkan driver: port with MrPurple Turnip T30 (`--vulkan-driver mrpurple_t30.so`), the driver this page was tested with. The system driver was not tried.

## Quirks and known issues

- Input lag: the profile times the game's frames to the display (`DM_VK_LOW_LATENCY=1`), for the parries. On the Odin 2 a button press showed on screen after about 60 ms, against about 73 ms without it.
- Memory grows at new areas and stays level inside them: 0.77 to 2.67 GB over a session of 91 minutes on the Odin 2. Most of the growth is in the first 15 minutes, and it slows after that: about 30 MB in the last 15. A slow leak is not ruled out.
- In each of the two long sessions the sound output stopped once for about a second and restarted by itself.
- Only the MrPurple Turnip T30 driver was tested.
- The story was not played through to its end.
- The first load after the opening cutscene needs this profile's memory sizes: an experimental port made with nx2android v0.5.0 or older closes there.

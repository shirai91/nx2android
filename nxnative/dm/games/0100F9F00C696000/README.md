<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Crash™ Team Racing Nitro-Fueled

![Crash™ Team Racing Nitro-Fueled](../../../../docs/images/crash-team-racing-nitro-fueled.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100F9F00C696000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v983040 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.crashteamracing` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing game` | frame pacing preset: DM_FPS_TARGET=0, DM_ADAPTIVE_FPS=0 |
| `DM_AUDREN_SECOND=1` | a second renderer the game opens while the first is running is driven by the same render thread, one frame after each of the first, its DeviceSink output mixed … |
| `DM_VK_INT_ATTR_FLOAT_FETCH=1` | an integer-declared vertex input whose attribute format is not a 32-bit float or an integer format (UNORM, SNORM, half float) keeps that format, and the vertex … |
| `DM_VK_UBO_CONST_COMPONENT=1` | 1 = uniform buffer chains whose component index is a constant hidden behind the translator's shifts and single-store function variables get that constant, and … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.15 (v983040).

## Frame rate

- 30 fps, as on the Switch: the game sets this rate itself. In a race on Crash Cove, 300 frames in a row were shown with none dropped (p99 33.33 ms). 60 fps is not available: no FPS patch exists for this title.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) | Adreno 740 | Turnip (Mesa 26.0.0-devel) | 1.0.15 (v983040) | `v0.4.0` | playable: movies, menus, a race on Crash Cove |

What was tested:

- **Movies:** the Activision logo and the opening movie play and render.
- **Menus and track select** render, text and icons included.
- **A race on Crash Cove:** Crash's body and the whole track render. Before the shader-split fix, Crash's body and almost all of Crash Cove did not render.
- No shader was missing from the bundle in the session.

## Options

- Tested with the Turnip Vulkan driver: port with it (`--vulkan-driver`).
- Accelerate is **B** (the Switch's bottom face button), not A.

## Quirks and known issues

- Only Crash Cove was raced. Other tracks, Adventure mode and kart customizing are not tested yet.

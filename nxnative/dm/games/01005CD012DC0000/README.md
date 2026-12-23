<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Perky Little Things

![Perky Little Things](../../../../docs/images/perky-little-things.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01005CD012DC0000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.0 AYN Odin 3 (Snapdragon 8 Elite, Adreno 830, Android 15; Mesa Turnip Gen8 V39) |
| App package | `org.nx2a.perkylittlethings` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `docked=0` | pause menu default on first launch: docked mode (1) or handheld mode (0) |
| `overlay=0` | pause menu default on first launch: on-screen gamepad shown (1) or hidden (0) |
| `DM_OPMODE_LOCK=1` | the operation mode stays as env.txt and the profile give it (DM_OPMODE, op_mode): settings.txt docked= is not taken over it and the pause menu has no Mode row; … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 (no update).

## Frame rate

- 60 fps on the AYN Odin 3 (0 late frames in 1200), no audio underruns.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 3 | Adreno 830 | Mesa Turnip 27.0.0-devel | 1.0.0 | `v0.5.1` | boots: the title, the first scenes by touch, saves |
| AYN Odin 3 | Adreno 830 | Mesa Turnip Gen8 V39 (patched) | 1.0.0 | `v0.5.1` (dev) | plays: options, the first level by touch, save and load after a restart; no audio gaps measured |

## Options

- None: the default options work. The profile keeps the app in handheld mode (the pause menu has no Mode row for this game) with the on-screen gamepad hidden, as the game is played by touch only.
- The game starts in English whatever language you port it with: pick yours in its own **Settings** (the arrows beside the language). It keeps the choice.

## Quirks and known issues

- The game is a Defold game that draws with Vulkan, not NVN: the port hands its Vulkan calls to the device's driver, so the driver matters more than in other games (tested with Mesa's Turnip only).
- Handheld only: docked, the touch panel stays 1280x720 while the window is 1920x1080, and taps land at two thirds of where they are made. The profile locks the mode, so docked cannot be picked.
- A level you leave before it is finished starts again from the beginning; the game keeps finished levels only.
- Audio dropouts were reported once; a 2 minute measurement on the Odin 3 found none (no gap in the game's sound, no underrun on the device). If you hear them, say where (music, a sound effect, a scene change).
- Only the start was tested; a whole play-through and Qualcomm's own driver were not.

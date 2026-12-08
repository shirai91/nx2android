<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Super Smash Bros. Ultimate

![Super Smash Bros. Ultimate](../../../../docs/images/super-smash-bros-ultimate.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01006A800016E000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v2031616 Google Pixel 10 Pro (PowerVR D-Series DXT-48-1536, Android 17) |
| App package | `org.nx2a.smash` |
| Needs | your console's firmware dump (`--firmware`, the GUI's Firmware field) for shared font (standard), shared font (Nintendo extension) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_FPS_PIN=60` | pin the governor at 60, 40 or 30 fps; 0 = no pin |
| `DM_VK_CB_DRAWS=32` | split the frame into command buffers every N draws (128), only before passes with a new depth image; `0` = never |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 13.0.5 (`v2031616`) with the DLC fighters. The base game alone and earlier updates were not tried.

## Frame rate

- 60 fps (as on Switch). The profile holds the frame rate at 60 (`DM_FPS_PIN=60`): the game advances one step per frame, and when the frame-rate governor stepped down to 40 fps the whole game ran at two thirds of its speed.
- The profile also splits each frame's GPU work into smaller command buffers (`DM_VK_CB_DRAWS=32`). On the Pixel 10 Pro this took the frames late on screen from 4.9% to 0.2% in a battle. It was tuned on PowerVR and is not tested on Adreno.
- On the Pixel 10 Pro: 60 fps in 1-on-1 battles, with 44 of 35,686 frames late on screen over 10 minutes.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Google Pixel 10 Pro | PowerVR D-Series DXT-48-1536 | system (1.662.3024) | 13.0.5 | `v0.5.0` | plays without a crash from a new save: the opening movie, every DLC fighter unlocked, the Challenges board, rulesets, 1-on-1 battles against the CPU, including 12-minute ones |
| Google Pixel 11 Pro | PowerVR | system | 13.0.5 | `v0.5.0` | plays without a crash: How to Play, 1-on-1 battles against the CPU on six stages, saved replays |

## Options

- Needs your console's firmware for its fonts (`--firmware`, with keys new enough to decrypt it): without them the game crashes at start.
- The game's data is 17 GB with the update and the DLC. Installing needs about twice that free on the phone: the porter sends the 16 GB `data.arc` in pieces and joins them on the phone.

## Quirks and known issues

- The phone warms up in long battles: after 35 minutes of play while charging, the skin reached 39.3 °C and the thermal status 1 (light), without a drop in the frame rate.
- Four players with items, touch in the menus and changing the game's language are not tested yet.

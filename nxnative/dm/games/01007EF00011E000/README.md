<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# The Legend of Zelda: Breath of the Wild

![The Legend of Zelda: Breath of the Wild](../../../../docs/images/the-legend-of-zelda-breath-of-the-wild.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01007EF00011E000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v1114112 Samsung Galaxy S25 Ultra (Snapdragon 8 Elite for Galaxy, Adreno 830); Turnip 26.2.3 |
| App package | `org.nx2a.zeldabreathofthewild` |
| Needs | a GPU that reads BC-compressed textures (Adreno, Xclipse; not Mali or PowerVR) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_FDZ=0` | no fragment-depth variants: draws that test a depth buffer a fragment shader wrote through `gl_FragDepth` (in the last two presents) normally get a variant of … |
| `DM_NVN_ASYNC=1` | asynchronous replay: submissions and presents run on a replay thread, syncs wait for the job's replay and then its GPU fence |
| `DM_PIN_REPLAY=need` | pin the replay thread to fast cores: 0 = no, "prime" = the fastest core, "need" = the fastest core only while the replay is slow, other values = the big cores |
| `DM_VK_X_CUTANY=1` | 1 = command buffers may be cut before any pass (not only passes with a new depth image) |
| `DM_VK_CB_DRAWS=128` | split the frame into command buffers every N draws (128), only before passes with a new depth image; `0` = never |
| `DM_VK_WINDOW_GAME_RATE=1` | 1 = the display rate vote follows the game's rate |
| `DM_VK_BC_DRAW=1` | BC texture stand-in mode for drivers without BC: 0 = off |
| `DM_GPU_TURBO=need` | "auto" or 1: ask the GPU for its high clocks while the game is GPU-bound; "need": only while the game is held below its target; unset or 0 = no |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.9.0.
- The profile was checked with `v1114112` (the `tested` row of android.tsv). The testers' runs below are on the same update.

## Frame rate

- Galaxy S25 Ultra: 60 fps in the open world and shrines; about 30 in the busiest villages, which hold 60 while the phone is cool (30 on Switch).
- AYN Odin 3: 60 fps in most places at 1920x1080. In the heaviest spots (about 3,900 draws a frame) the GPU takes 11-12.5 ms a frame, and the frame rate switches between 60 and 30 every few seconds.
- Snapdragon 7s Gen 3 (Adreno 810): about 20 fps in the open world, 60 in the menus. The GPU takes 33-34 ms a frame, just over the 33.3 ms that 30 fps allows, and the CPU's replay takes 28-29 ms, so the frame step holds 20.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Samsung Galaxy S25 Ultra (Snapdragon 8 Elite for Galaxy, Adreno 830); Turnip 26.2.3 | Adreno 830 | Turnip | 1.9.0 (v1114112) | `v0.4.0` | experimental |
| AYN Odin 3 (Snapdragon 8 Elite) | Adreno 830 | Turnip 26.2.3 | 1.9.0 (v1114112) | main after `v0.4.0` | plays: 60 fps, 60 / 30 in the heaviest spots |
| Snapdragon 7s Gen 3 device | Adreno 810 | Turnip (Drnas-Turnip A810 S Ultimate v1.0, Mesa 26.3.0-devel) | 1.9.0 (v1114112) | main after `v0.4.0` | plays: about 20 fps in the open world |

Tested on the Galaxy S25 Ultra (Adreno 830) with Turnip (Stable Turnip v2, Mesa 26.2.3).
**work in progress**: tested on the Great Plateau, in shrines, villages and teleports. Testers ran the AYN Odin 3 for 14 minutes and the Snapdragon 7s Gen 3 device in the open world.

## Options

- Tested with the Turnip Vulkan driver: port with it (`--vulkan-driver`).
- The profile sets `DM_GPU_TURBO=need`: the GPU goes to its highest clock only while the game is held below 60 fps (the phone runs hot at it, 67-76 °C). `DM_GPU_TURBO=1` in env.txt keeps it on all the time, `DM_GPU_TURBO=0` turns it off.
- The profile sets `DM_PIN_REPLAY=need`: the replay thread moves to the fastest cores only while it takes over 9 ms a frame. `DM_PIN_REPLAY=prime` in env.txt keeps it there.
- Snapdragon 7-series devices (Adreno 810 and similar): leave the porter's 60 fps option unticked, and turn super resolution off. `DM_RENDER_SCALE=0.75` in env.txt draws the 3D view at three quarters of its size, which takes load off the GPU.

## Quirks and known issues

- In the heaviest spots an Adreno 830 device switches between 60 and 30 fps every few seconds (AYN Odin 3: 60 switches in 14 minutes), and each switch shows as a short stutter.
- Turbo (`DM_GPU_TURBO=need`) and pinning (`DM_PIN_REPLAY=need`) stay on for most of a run in those spots, so the device runs warm there.
- The FPS counter's SOC temperature is the hottest of the CPU and GPU sensors, so it reads well above what the device itself shows (AYN Odin 3: 98-101 °C on the counter, 74-75 °C on the device's own overlay).

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# The Legend of Zelda: Breath of the Wild

![The Legend of Zelda: Breath of the Wild](../../../../docs/images/the-legend-of-zelda-breath-of-the-wild.jpg)

| | |
|---|---|
| Status | **playable** |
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

The game runs at 30 fps on Switch.

- Samsung Galaxy S25 Ultra: 60 fps in the open world and shrines. The busiest villages and heaviest spots drop to 30 fps once the phone warms up, and hold 60 while it is cool.
- AYN Odin 3: 60 fps at 1920x1080, at 61-69 °C. Its fan keeps it at 60 longer than a phone.
- Snapdragon 7s Gen 3 (Adreno 810): 20-26 fps in the open world, 60 in the menus. The GPU takes 33-34 ms a frame, just over the 33.3 ms that 30 fps allows.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Samsung Galaxy S25 Ultra (Snapdragon 8 Elite for Galaxy) | Adreno 830 | Turnip 26.2.3 (Stable Turnip v2) | 1.9.0 (v1114112) | `v0.4.0`, main after it | plays: 60 fps, 30 in the busiest villages once warm |
| AYN Odin 3 (Snapdragon 8 Elite), run by Marde92 | Adreno 830 | Turnip 26.2.3 | 1.9.0 (v1114112) | [`2695e0a`](https://github.com/StepwiseCord804/nx2android/commit/2695e0a66b8d668bc40684d5d68f3fc2249229c7) (V13) | plays: 60 fps at 61-69 °C on the FPS counter ([report](https://github.com/shirai91/nx2android/issues/377#issuecomment-7330264031)) |
| Snapdragon 7s Gen 3 device (model not given), run by AndreoBotelho | Adreno 810 | Turnip (Drnas-Turnip A810 S Ultimate v1.0, Mesa 26.3.0-devel) | 1.9.0 (v1114112) | [`2695e0a`](https://github.com/StepwiseCord804/nx2android/commit/2695e0a66b8d668bc40684d5d68f3fc2249229c7) (V13) | plays: 20-26 fps in the open world ([report](https://github.com/shirai91/nx2android/issues/377#issuecomment-7206587969), [log](https://github.com/user-attachments/files/35495655/log-v13-non-odin-adreno810.txt)) |

Tested on three devices: the Galaxy S25 Ultra and the AYN Odin 3 (both Adreno 830, Turnip 26.2.3), and a Snapdragon 7s Gen 3 device (Adreno 810, Drnas-Turnip).
The S25 Ultra was tested on the Great Plateau, in shrines, villages and teleports; the Odin 3 for 14 minutes; the Snapdragon 7s Gen 3 device in the open world.
V13 is shirai91/nx2android main at `f451c14` with #655 and #656. The Odin 3's results: [a V12 run](https://github.com/shirai91/nx2android/issues/377#issuecomment-7141100449) (`57e9171`, [log](https://github.com/user-attachments/files/35362964/botw-log.txt)) held 60 fps at 60-70 °C, dropping to 30 now and then; [a 14-minute V13 run](https://github.com/shirai91/nx2android/issues/377#issuecomment-7300398692) ([log](https://github.com/user-attachments/files/35654396/Odin3_log.txt)) switched between 60 and 30 in its heaviest spot and ran hot; [a V13 retest](https://github.com/shirai91/nx2android/issues/377#issuecomment-7330264031) in the same spot held 60 fps at 61-69 °C on the FPS counter, with a whole-screen flicker every few seconds that stopped after the app went to the background and has not come back.

## Options

- Tested with the Turnip Vulkan driver: port with it (`--vulkan-driver`).
- The profile sets `DM_GPU_TURBO=need`: the GPU goes to its highest clock only while the game is held below 60 fps (the phone runs hot at it, 67-76 °C). `DM_GPU_TURBO=1` in env.txt keeps it on all the time, `DM_GPU_TURBO=0` turns it off.
- The profile sets `DM_PIN_REPLAY=need`: the replay thread moves to the fastest cores only while it takes over 9 ms a frame. `DM_PIN_REPLAY=prime` in env.txt keeps it there.
- Snapdragon 7-series devices (Adreno 810 and similar): `DM_FPS_TARGET=30` in env.txt holds the game at 30 fps (the profile targets 60 itself, so the porter's 60 fps option does not change it), and super resolution off in the pause menu's Game tab. `DM_RENDER_SCALE=0.75` (the 3D view at three quarters of its size) is untested on these devices.

## Quirks and known issues

- Not recorded.

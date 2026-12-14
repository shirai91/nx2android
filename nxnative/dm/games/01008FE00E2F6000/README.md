<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ONE PIECE: PIRATE WARRIORS 4

![ONE PIECE: PIRATE WARRIORS 4](../../../../docs/images/one-piece-pirate-warriors-4.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01008FE00E2F6000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v1179648 AYN Odin 2 (Snapdragon 8 Gen 2 QCS8550, Adreno 740, Android 13; Mesa Turnip KIMCHI v26.0.0_R8) |
| App package | `org.nx2a.onepiecepw4` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_VK_CUBE_FROM_2D=1` | 1 = a square one-layer 2D image read as a cube is read through a cube-compatible copy with its layer in all six faces (One Piece Pirate Warriors 4's … |
| `DM_VK_CUBE_FALLBACK_LAST=1` | 1 = a cube binding that resolves to a non-cube texture binds the last cube that binding of that shader resolved to (One Piece Pirate Warriors 4's ambient cube … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.8.7 (v1179648, main build `033ac7a47cbe4097a9f7d5af316aa585`) with the 24 DLC the porter found. The base game alone was not tested.

## Frame rate

- Fixed 30 fps (`pacing fixed30` and the profile's `fps_ceiling 30`). Before the lock, the big fights ran at an unsteady 35 to 45 fps; fixed 30 is steady and uses less battery.
- The 60 fps toggle (porter's `--fps60`, the GUI's 60 fps box) removes the lock: it writes `DM_FPS_CEILING=0`, and the game then runs at the rate it asks for itself, up to 60 fps.
- On the AYN Odin 2, in a story battle: 23,400 frames in 784 s (29.85 fps), with 1 frame shown a vsync late. The GPU stays at its 401 MHz step and is 60 to 80% busy. The CPU uses about 2 of 8 cores. No dynamic resolution is needed.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | Mesa Turnip KIMCHI v26.0.0_R8 (`--vulkan-driver`) | 1.8.7 (v1179648) | `v0.5.0` | plays: the title, the story through the Enies Lobby arc (about 6 hours), the street fights and the desert battles |

## Options

- `--vulkan-driver <path to the Turnip KIMCHI v26.0.0_R8 libvulkan .so>`: the port was tested only with this driver. The system driver was not tested.
- `-k <prod.keys>`, and the update and DLC next to the game, as for any port.

## Quirks and known issues

- Some ground effects draw as dark patches. The Switch version draws them dark too.
- Three KIDSTaskScheduler threads wait for jobs by yielding about 20,000 times a second (the yield watchdog logs a `[RED]` line). They use about 4 to 11% of a core each, and frames are not affected.

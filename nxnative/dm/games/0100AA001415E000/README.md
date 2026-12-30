<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# FINAL FANTASY VI

![FINAL FANTASY VI](../../../../docs/images/final-fantasy-vi.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100AA001415E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.2.1 AYN Odin 3 (Snapdragon 8 Elite, Adreno 830, Android 15) |
| App package | `org.nx2a.finalfantasyvi` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |
| `DM_SVC_SPIN=0` | the SVC layer's lock G and guest waits sleep at once, as before (default: taking G spins a few microseconds before sleeping, and a guest thread that waits on a … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.2.1 (v393216). The base game alone and the later update (v458752) were not tested.

## Frame rate

- 30 fps by default, which saves about half of the CPU's work. The pause menu's Game tab has a **Frame rate** row for 60 fps, the Switch's rate. The game runs at the same speed at both, and both hold on the AYN Odin 3; the GPU needs about 1 ms a frame.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 3 (Android 15) | Adreno 830 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.2.1 | `v0.5.1` | plays: the opening, the first streets of Narshe, the first battles, save and load |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with Turnip Gen8 V39-patched). The device's own Vulkan driver was not tested.
- The game follows the port's `--language`; German was tested.

## Quirks and known issues

- None known.
- Not tested: anything past the first streets of Narshe, docked mode and the on-screen gamepad.

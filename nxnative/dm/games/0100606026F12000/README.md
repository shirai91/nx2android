<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Final Fantasy Resonance

![Final Fantasy Resonance](../../../../docs/images/final-fantasy-resonance.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100606026F12000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13, Turnip) |
| App package | `org.nx2a.finalfantasyresonance` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed60` | frame pacing preset: DM_FPS_TARGET=60, DM_ADAPTIVE_FPS=0 |
| `DM_AUDIO_AHEAD_MS=15` | the device plays an AudioOut this many ms (1..40) behind the game's queue, so the game's audio thread may refill it that much later without a gap |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |
| `DM_SVC_SPIN=0` | the SVC layer's lock G and guest waits sleep at once, as before (default: taking G spins a few microseconds before sleeping, and a guest thread that waits on a … |
| `DM_VK_FDZ=0` | no fragment-depth variants: draws that test a depth buffer a fragment shader wrote through `gl_FragDepth` (in the last two presents) normally get a variant of … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v131072), on the AYN Thor.
- Update 1.0.1 (v65536), on the Legion Y700 with nx2android `v0.4.0`. It still ports: porter derives a profile from this one, makes the shader tables again and says so in a red line. That line is no error.

## Frame rate

- 60 fps. The pause menu's Game tab has a **Frame rate** row for 30 fps, as on the Switch; it changes at once and is kept.
- On the AYN Thor both rates hold on the first road. 60 fps needs about 70% more CPU time and a higher GPU clock, so 30 runs cooler.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Snapdragon 8 Gen 2, Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.0.2 | `v0.5.1` | plays: the opening, the first road, the first battle, save and load |
| Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Android 16) | Adreno 830 | the device's own | 1.0.1 | `v0.4.0` | playable, 60 fps docked |

The Asian release (`0100B8A026F14000`, a profile of its own) was tested on the Legion Y700 TB321FU (Adreno 750) with a Turnip Vulkan driver.

## Options

- The port decodes the game's shaders on the device: keep it connected while porting.
- On an Adreno 7xx use a Turnip driver (`--vulkan-driver`): the device's own driver was not tested there with this release, and it crashed on an Adreno 750 with the Asian one.
- `--language de` and the other languages of the game work.

## Quirks and known issues

- The opening movie's big tiles and hard pixel edges belong to the movie.
- Not tested: anything past the first battle, docked mode on the AYN Thor, the DLC's items and the on-screen gamepad.

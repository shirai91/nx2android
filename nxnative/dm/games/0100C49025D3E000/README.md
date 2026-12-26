<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# EA SPORTS FC 27

![EA SPORTS FC 27](../../../../docs/images/ea-sports-fc-27.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100C49025D3E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.8d.6523 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13), AYN Odin 3 (Snapdragon 8 Elite, Adreno 830, Android 15) |
| App package | `org.nx2a.easportsfc27` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |
| `DM_NVN_CPU_TEX2D_FIRST_USE=1` | 1 = 2D textures the CPU writes are uploaded at their first use, not at creation |
| `DM_VK_UBWC=2` | framebuffer compression mode bits (Adreno UBWC) |
| `DM_AUDIO_AHEAD_MS=10` | the device plays an AudioOut this many ms (1..40) behind the game's queue, so the game's audio thread may refill it that much later without a gap |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.8d.6523 (v458752), with the German commentary DLC. The base game alone and other updates were not tested.
- The port needs a Mac with Apple silicon: the game's own code unpacks its shaders there. It also needs the `zbic` package (`python -m pip install zbic`), because the game's main program is packed with Nintendo's ZBIC.
- The data pack is 34 GB.

## Frame rate

- 30 fps by default; the pause menu's Frame rate row switches to 60. An AYN Odin 3 held 60 through a whole match, an AYN Thor in the minutes played at 60, and the match clock runs at the same speed at both rates.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip v27.0.0-R4-patch (`--vulkan-driver`) | 1.8d.6523 | `v0.5.1` | menus, the first minutes of a Classic Match at 60 fps, and a Classic Match at 30 fps from its presentation into stoppage time, with sound |
| AYN Odin 3 (Android 15) | Adreno 830 | Mesa Turnip v27.0.0-R4-patch (`--vulkan-driver`) | 1.8d.6523 | `v0.5.1` | menus, a whole Classic Match at 60 fps, a manager career begun, saved and loaded |

## Options

- The Vulkan driver: Mesa Turnip v27.0.0-R4-patch with `--vulkan-driver`; the system driver was not tested.

## Memory

- Frostbite reserves its memory in address regions: 264 of them and 2.8 GB in the first minute, while it maps 0.7 GB. They reached alias +3.5 GB at the title and +4.5 GB 67 minutes into a match, so the profile's alias region is 5.25 GB in a 7 GB block (`mem_alias`, `mem_reserve`).

## Shaders

- The shaders are Frostbite `CompiledBytecode` resources in the superbundles (docs/ARCHITECTURE.md, Frostbite).
- The renderer keeps one copy of each control section by a hash that leaves out GLSLC's compile information (+0x7d0 to +0x7e7) and gives later shaders the first copy. At run time those bytes name another shader, so the shader key leaves them out (`shader_key_skip`).

## Quirks and known issues

- Offline only: the game says several times that it has no connection to EA's servers. Choose to play offline; online modes such as Ultimate Team do not work.
- EA's user agreement at the first start is yours to answer.
- Not played yet: a career match, player career.

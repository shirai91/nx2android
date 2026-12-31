<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Hogwarts Legacy

![Hogwarts Legacy](../../../../docs/images/hogwarts-legacy.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100F7E00C70E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v327680 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13, Turnip) |
| App package | `org.nx2a.hogwartslegacy` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_OPUS_GAME=1` | 1 = hwopus decodes with the game's own libopus (the main module's opus_decoder_* exports) instead of the host's, for a game whose audio came out muffled … |
| `DM_SHADER_LMEM_HANDLES=1` | 1 = translator takes a texture or image handle the game's compiler spilled to local memory (STL/LDL) from the c[2] word stored there, instead of dropping the … |
| `DM_VK_X_FENCES=1` | submissions signal a ring of fences instead of a timeline semaphore, as on a Vulkan 1.1 driver without timeline semaphores (the Adreno 618 / 619 of 2021, issue … |
| `DM_GPU_TURBO=need` | "auto" or 1: ask the GPU for its high clocks while the game is GPU-bound; "need": only while the game is held below its target; unset or 0 = no |
| `DM_VK_TABLE_SETMEMO=1` | 1 = the texture table memo (gfx_vk_exec_descriptors.inc): a texture table in a uniform buffer is read in one piece (ubo_table), an entry with the handle of the … |
| `DM_VK_FDZ=0` | no fragment-depth variants: draws that test a depth buffer a fragment shader wrote through `gl_FragDepth` (in the last two presents) normally get a variant of … |
| `TU_DEBUG=sysmem` | - |
| `DM_AUDREN_CATCHUP_FRAMES=0` | catch-up frames (a frame rendered on the updating thread when nothing was rendered since the last update) only while fewer than this many frames have been … |
| `DM_VK_BC_ALIAS_SYNC=1` | 1 = a block-compressed texture over the same memory as an uncompressed texture whose texels are its blocks (same pool and offset, same bytes a texel and a … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.5 (v327680). Other versions are untested.

## Frame rate

- 30 fps, as on the Switch: the game asks for present interval 2. `porter port --fps60` changes nothing for this game (`fps60 off` in `game.tsv`).
- AYN Odin 2, first gameplay section: frame time p50 30-32 ms, p95 about 44 ms.
- AYN Odin 2, Sorting Ceremony: frame time p50 about 33 ms and p95 41-52 ms. On screen the frames stay at 33.3 ms (p99), with 0-1 dropped in 300.
- AYN Odin 2, castle stairwells (docked): frame time p50 33-40 ms, p95 45-49 ms. The GPU works about 5 ms a frame there, so the CPU sets the pace.
- `DM_GPU_TURBO=need` raises the GPU to its high clocks only while frames fall below 30 fps. `DM_GPU_TURBO=1` in `env.txt` holds them all the time (about 1 W more on an Odin 3), `DM_GPU_TURBO=0` never.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 | Adreno 740 | mrpurple_t30 (`--vulkan-driver`) | 1.0.5 | `v0.5.0` | plays: from a new save until after the Sorting Ceremony, and the parts of Hogwarts Castle open by then, the map menu included |

## Options

- `--vulkan-driver` with a Turnip build: the profile's `TU_DEBUG=sysmem` speed-up only works on Turnip.

## Quirks and known issues

- Sorting Ceremony: a large house crest can stay on screen. It was seen once, after the answers picked Hufflepuff and B
  (choose a different house) was pressed. The Hufflepuff crest then stayed drawn over the house screens that followed.
  Later runs with the same answers did not show it. The cause is not known yet.
- Unreal's texture streamer dropped the big mip levels of the textures the map menu covered, so the castle floors and stairs were
  blurry for about a second after the map closed. `patches.py` fixes the game's keep loops (see the comment there); on another
  main build the blur comes back.
- Short freezes and dropped frames the first time a place or effect is seen are expected. nx2android builds the Vulkan pipelines
  that scene needs as it meets them, which takes tens of milliseconds each on Adreno. Every pipeline built is recorded in
  `vk_pipelines.bin` and built again in the background at the next launch, and the driver keeps its compiled pipelines in
  `vk_pipeline_cache.bin` (both in the app's files folder), so places seen before run smoother from then on. Deleting
  those two files brings the first-time freezes back.

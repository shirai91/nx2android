<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Refunct

![Refunct](../../../../docs/images/refunct.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01007A800D520000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v65536 Lenovo Legion Y700 TB321FU (Snapdragon 8 Gen 3, Adreno 750, Android 16) |
| App package | `org.nx2a.t01007a800d520000` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_AUDREN_EVENT_DIRECT=1` | the renderer handle's second word is the event itself, not a slot that points to it: the host's event check runs on SDK 10 and older too (Refunct's SDK 6.4.0 … |
| `DM_NVN_CPU_TEX2D_FIRST_USE=1` | 1 = 2D textures the CPU writes are uploaded at their first use, not at creation |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game plus update 11.1 (`v65536`), as separate NSPs in the game folder. The port was tested with both.
- RomFS is one `Refunct/Content/Paks/Refunct-Switch.pak` (pak version 7): 3,900 files, Zlib or uncompressed, index not encrypted, so the port splits its shaders with no device decode.

## Frame rate

- 40 fps on the Y700 with Turnip, held: the game asks for present interval 1, and a frame takes 18 to 20 ms of work at 1600x900 (GPU p50 9.8 ms), so the host's frame-rate governor settles on 40 fps. By frame 10,800 the on-screen report had p99 25.0 ms and no frame late in the last 64; the game's footprint was 919 MiB.
- The tested run used docked mode (the 1600x900 composite).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB321FU (Snapdragon 8 Gen 3, Adreno 750, Android 16) | Adreno 750 | Turnip (Mesa 26.2.3, `libvulkan.turnip.so`) | 11.1 (v65536) | `v0.5.0` | plays: the title and gameplay for about 4.5 minutes, 10,793 presents, 0 `[RED]` lines; 40 fps held |

The device's own Qualcomm driver does not run the port: at frame 3 it dies in a compute pipeline compile (`CRASH sig=11 addr=0x48 pc=libllvm-qgl.so+0x463ed4`).

## Options

- The profile packs Turnip by default (`vulkan_driver turnip`). With the device's own driver the game crashes before the title (above).
- The profile sets `DM_NVN_CPU_TEX2D_FIRST_USE=1` and the `tex_sparse_upload on` row. Without them the screen stays black while the game runs: the 256x16 colour-grading strip is flagged SPARSE on a physical pool and is left out of the CPU first-use upload, so the GPU samples a black strip and the 32x32 grading LUT baked from it is black. The row is off by default because Rune Factory 5 and both NieR:Automata profiles set the 2D switch.
- The profile sets `DM_AUDREN_EVENT_DIRECT=1`. Without it the game ends at 0.9 s in the audio render thread: it destroys its event after opening the renderer, and SDK 6's `SignalSystemEvent` aborts on the dead event.

## Quirks and known issues

- The profile's memory keys come from the survey: the port has not run on the Mac host that checks the heap, and SDK 6's NVN object layouts have not been compared with the host's SDK 16 conversions.
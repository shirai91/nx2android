<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Persona 5 Royal

![Persona 5 Royal](../../../../docs/images/persona-5-royal.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01005CA01580E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.persona5royal` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_TEX_CLEAR_MASK=1` | 1 = a texture clear (ClearTexture) of some channels only writes only those channels, with a draw whose colour write mask is the clear's; skipped where the draw … |
| `DM_VK_X_FENCES=1` | submissions signal a ring of fences instead of a timeline semaphore, as on a Vulkan 1.1 driver without timeline semaphores (the Adreno 618 / 619 of 2021, issue … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v65536).

## Frame rate

- 30 fps by default, steady (33.3 ms frames) in about two hours of play.
- 60 fps with porter's `--fps60` (60 fps toggle). Game speed stays normal at 60. On the AYN Odin 3, the casino prologue held 16.7 ms frames (GPU about 8 ms).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13) | Adreno 740 | Turnip (Mesa 26.0.0-devel) | 1.0.2 (v65536) | `v0.4.0` | playable |
| AYN Odin 3 (Snapdragon 8 Elite, Android 15) | Adreno 830 | Turnip (PurpleVK 26.3.0-devel) | 1.0.2 (v65536) | `v0.5.1` | plays: the title at 30 and 60 fps, the casino prologue at 60 fps (`--fps60`) |

What was tested:

- **Played from the beginning to Ryuji's awakening (Captain Kidd)**, battles included: no glitches seen.
- About 117 minutes in one session at a steady 30 fps, with no missing shader.
- Before the fix, frames from earlier scenes stayed on screen and overlapped the new ones from the first moments after launch. After the fix, none.

## Options

- Tested with the Turnip Vulkan driver: port with it (`--vulkan-driver`).

## Quirks and known issues

- One freeze of about 1.3 s in two hours, likely Vulkan pipelines being built the first time. They are kept for the next launch.
- Two short audio stalls (about 0.2 s) in two hours. The sound came back each time.

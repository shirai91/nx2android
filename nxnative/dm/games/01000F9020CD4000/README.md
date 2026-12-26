<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Resleriana: The Red Alchemist & the White Guardian

![Atelier Resleriana: The Red Alchemist & the White Guardian](../../../../docs/images/atelier-resleriana.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01000F9020CD4000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v524288 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13; MrPurple Turnip T30) |
| App package | `org.nx2a.atelierresleriana` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_UBO_CONST_COMPONENT=1` | 1 = uniform buffer chains whose component index is a constant hidden behind the translator's shifts and single-store function variables get that constant, and … |
| `TU_DEBUG=sysmem` | - |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.4b (v524288, main build `5e6f9d0c5161586bcd32dd7ddc5e9db0`) with its 11 DLC packs. The base game alone and older updates were not tested. The camera and hair patches (see below) are for this build only.

## Frame rate

- 30 fps by default, as on the Switch. The game runs at the same speed at 30 and at 60.
- 60 fps works on the Odin 2: port with `--fps60`, or lift the limit with the pause menu's Frame rate row. After a long loading hitch the adaptive frame rate can hold 40 fps for about 7 seconds before it returns to 60.
- In the town plaza the GPU is about 55% busy at its 401 MHz clock at 30 fps, and about 79% busy at 615 MHz at 60. With the screen on, that draws about 3.6 W at 30 fps and 5.7 to 6.1 W at 60, so 30 fps lasts clearly longer on battery.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 (`--vulkan-driver`) | 1.4b (v524288) | `v0.5.1` | plays: the title, saving and loading, the town, Val Mine, battles; no graphical glitches |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with MrPurple Turnip T30). The device's own Qualcomm Vulkan driver was not tested.
- `--fps60` for 60 fps (see above).
- The profile sets these for you:

| Setting | What it does |
|---|---|
| `fps_ceiling 30` (game.tsv) | Holds the game at 30 fps. Porter's `--fps60` and the pause menu's Frame rate row lift it. |
| `order_keep 0x27` (game.tsv) | Draws the scene in about 38 render passes a frame instead of 117, with the same picture. |
| `DM_VK_UBO_CONST_COMPONENT=1` | Makes the lighting shaders' reads cheaper: about a quarter less GPU work, with the same picture. |
| `TU_DEBUG=sysmem` | Turnip only. Draws straight to memory instead of in tiles, which costs less in this game. |

## Quirks and known issues

- The camera no longer jumps when the character stops after running sideways. The Switch version does this too; the profile patches it.
- Hair and clothes flipped about at 60 fps, because the game's cloth simulation was tuned for 30. The profile patches it: at 30 fps it is unchanged, and at 60 it moves smoothly.
- Not tested: the later story, the DLC content, and the RomFS on an SD card.

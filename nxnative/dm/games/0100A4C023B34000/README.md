<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Atelier Ryza 3: Alchemist of the End & the Secret Key DX

![Atelier Ryza 3: Alchemist of the End & the Secret Key DX](../../../../docs/images/atelier-ryza-3-dx.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100A4C023B34000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 AYN Odin 2 (Snapdragon 8 Gen 2, Adreno 740, Android 13; MrPurple Turnip T30) |
| App package | `org.nx2a.atelierryza3dx` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_FS_RO_DIRCOUNT_ONCE=1` | 1 = GetDirectoryEntryCount counts a directory handle of a read-only mount once and keeps the answer (a game that asks before every entry it reads: Atelier Ryza … |
| `DM_FS_RO_DIRFD=1` | 1 = on a read-only mount, OpenFile (read-only) and OpenDirectory open the name relative to its directory kept open, GetEntryType answers from the name index's … |
| `DM_VK_CROSS_BRIDGE=1` | 1 = bridge cross-chunk vertex, index and indirect buffers across pool chunks (gfx_vk_core.c vk_cross_buf); 0 = off |
| `DM_VK_COMPUTE_WARM_VARIANTS=bd25feb1e7e0faaf:80:0,f17e84619b0fab57:20:40,fe8ac189228a5e4f:20:40,c4cb77cd41bf835b:100:40,817819db18625123:100:40,0a72c8ce6155d1ff:200:400,fb635c2c31a3c40b:200:400,a431e380d2826df4:20:0,1ed9d2f881df7305:20:0,76055f9ad40d8687:60:0,f2ad23e10ed3833c:240:80,aec3d74c360f2068:700:0,5d31b6fcd9d6932c:20:40,03ab391dddcf305f:100:40,cfd79613c1258b1e:200:400,1c1a94e1ea87d644:20:0,8417ea3d9491718f:20:0` | integer-texel variants of compute shaders to make ahead on the background thread at the first submission, before the plain ones: SHADER:UINT:INT (key and two … |
| `DM_VK_SYNC_PIPE_FLAT=1` | 1 = a new pipeline of a pass without a depth attachment (post-processing, the scene copied under the UI) is built on the replay thread, not in the background: … |
| `DM_YIELD_WATCH=0` | yield watchdog, also in release builds: a guest thread that yields this many times a second or more (default 12000, above the busiest normal yielder seen) for … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0 (v65536, main build `92ee02d978c61273b0b10f4048a78f43`; the game's own screens call it version 1.01). The base game alone was not tested.

## Frame rate

- 30 fps by default (`fps_ceiling 30`). The game asks for 30 in the field and 60 in menus, and it runs at the same speed at both.
- Porter's 60 fps option (`--fps60`) lifts the limit. On the Odin 2, 60 held near the hideout and at the beach at night, but there the GPU was 93% busy at its top clock (680 MHz), so expect dips in busier places.
- Battery drain on the Odin 2, unplugged: about 1010-1040 mA at 30 fps near the hideout and 1115 mA in the town at night, against about 1640 mA near the hideout and 1870 mA at the beach at 60 fps.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 (`--vulkan-driver`) | 1.1.0 (v65536) | `v0.5.1` | plays: about 4 hours by hand, up to the Kark Isles (fields, towns, battles, synthesis, saves), with no crash and no graphical glitch in the final state |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with MrPurple Turnip T30). The device's own Qualcomm Vulkan driver was not tested.
- Leave the 60 fps option off for a cooler device and a longer battery life.
- The profile sets these for you, besides the rows above:

| Setting | What it does |
|---|---|
| `fps_ceiling 30`, `present_interval display` (game.tsv) | Hold 30 fps everywhere. `--fps60` lifts it. |
| `android_fetch1d buffer`, `android_tbuf_2d_row on` (game.tsv) | Read the texture buffers the game's shaders fetch from. Without them the screen flashed green after a synthesis. |

- Tried and left out, because they made no measurable difference: `TU_DEBUG=sysmem`, `DM_VK_FDZ=0`, `DM_VK_DEFER_CLEAR=1`. Dynamic resolution was not needed.

## Quirks and known issues

- On the first launch only, the windmill, trees and grass of the title screen appear over about 2 seconds while their pipelines are built. New objects can appear a moment late in the same way the first time a place is visited.
- On the first launch only, the first field takes about 1-2 seconds longer to open.
- Opening the synthesis screen can stay black for about a second the first time.
- A single long frame (100-440 ms) now and then is the game loading files on its own main thread.
- Two `[RED]` lines in the log have no visible effect: a refused cube view of an 8x8x1 target (format 0x25), once per run, and shader `8417ea3d9491718f` slot 1, which reads a texel buffer where the game binds a compressed 2048x1024 texture.
- The app uses 3.9 GB of memory after a start and 4.8 GB after 80 minutes.
- Not tested: the story after the Kark Isles, and the DLC.

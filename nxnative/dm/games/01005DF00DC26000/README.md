<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# SWORD ART ONLINE: FATAL BULLET Complete Edition

![SWORD ART ONLINE: FATAL BULLET Complete Edition](../../../../docs/images/sword-art-online-fatal-bullet.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01005DF00DC26000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 AYN Odin 2 (Snapdragon 8 Gen 2 QCS8550, Adreno 740, Android 13; MrPurple Turnip T30) |
| App package | `org.nx2a.saofatalbullet` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_X_FENCES=1` | submissions signal a ring of fences instead of a timeline semaphore, as on a Vulkan 1.1 driver without timeline semaphores (the Adreno 618 / 619 of 2021, issue … |
| `DM_VK_GPU_TEX_KEEP=1` | 1 = a texture the GPU wrote (a copy, a clear, a render target) keeps that content when its pages are marked CPU-written afterwards (profile keys … |
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |
| `DM_MOVIE_EOS_EMPTY=1` | 1 = an H.264 movie's end-of-stream flag comes back on an empty output after the last picture, not on the last picture: Unreal 4's Electra player drops a … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.2.0 (v131072, main build `029c2837b0eee8a9ea08373362b1b4dd`) on the USA Complete Edition.

## Frame rate

- 30 fps, as the game limits itself. In the open world (Remnant Wasteland) on the AYN Odin 2 most frames take 33 ms and the slowest 5% about 36 to 38 ms.
- 60 fps is not offered: with the game's own limit raised, the same place used 98 to 99% of the GPU and reached 50 to 58 fps.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 | 1.2.0 | `v0.5.1` | plays: the title, a new save, the tutorial, a story movie, the open world; the save loads after a restart |
| AYN Odin 3 (Android 15) | Adreno 830 | MrPurple Turnip T30 | 1.2.0 | `v0.5.1` | plays: a new save and the opening story with its movie, at 30 fps |

## Options

- `--vulkan-driver` with MrPurple's Turnip T30, the only driver tested. The other options can stay at their defaults.

## Quirks and known issues

- Frames can take longer the first time an effect or an area is shown, while its pipelines are built.
- A weapon's textures were seen wrong for a split second in one early scene, then drew correctly.

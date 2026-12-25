<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Disgaea 7

![Disgaea 7](../../../../docs/images/disgaea-7.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01008D501A326000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v262144 AYN Thor (Android 13, Adreno 740); Turnip (libvulkan.turnip.so, 26.3.1) |
| App package | `org.nx2a.t01008d501a326000` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_STORAGE_USAGE=1` | 1 = an uncompressed colour image also gets storage usage, so a storage view can bind it without the NVN IMAGE flag (gfx_vk_tex.c) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->


## Game version

- Update 1.3.1 (`v262144`), with the base game `v0`. Only this version was tested.

## Frame rate

- 60 fps at 1920x1080 in the opening tutorial battle on the tested device (frame time p50 16.5–16.7 ms, p95 about 19 ms).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Turnip 26.3.1 (`libvulkan.turnip.so`) | 1.3.1 (v262144) | `v0.5.0` | boots: the title, the opening dialogue and the first tutorial battle draw (map, units, move grid, HUD) |

## Options

- None: the default options work. The profile packs Turnip, the driver it was tested with (`vulkan_driver turnip`).

## Quirks and known issues

- This is an experimental profile from the survey: the memory values were not checked by hand, and only the opening was played. Later chapters, the base and saving beyond the opening are untested.
- The 3D battle field is drawn only with the profile's `DM_VK_STORAGE_USAGE=1`: the game renders the scene into a `B10G11R11` target and samples the same memory through a texture with `NVN_TEXTURE_FLAGS_IMAGE` added. The setting keeps both descriptions on one image. Without it the field is black under the HUD (see PR #832).

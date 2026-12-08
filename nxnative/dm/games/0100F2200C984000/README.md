<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Mortal Kombat 11

![Mortal Kombat 11](../../../../docs/images/mortal-kombat-11.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100F2200C984000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v1703936 RedMagic 11 Pro NX809J (Adreno 840; Turnip Gen8 V39 patched, Mesa 27.0.0-devel git-2648b2059f) |
| App package | `org.nx2a.mk11` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_FPS_PIN=60` | pin the governor at 60, 40 or 30 fps; 0 = no pin |
| `DM_MOVIE_NATIVE_TEXTURE_ZERO_CAP=1` | 1 = native-texture video output accepts client buffer capacity 0 when Data() is a valid NVNtexture object (capacities 1..7 and NULL data are still rejected) |
| `DM_MOVIE_RESET_STATE=1` | 1 = clear stale AAC packet state on movie decoder reset and reset AVC timestamp remapping on codec close/flush |
| `DM_SHADER_CBUF_BOUNDS=1` | 1 = translator treats RZ-based LDC offsets as unsigned absolute and clamps folded constant-buffer loads to the 64 KiB bank (shader_vk.py) |
| `DM_VK_DISPLAY_STORAGE=1` | 1 = a display texture may also be bound as a storage image without the NVN IMAGE flag (gfx_vk_tex.c) |
| `DM_VK_GRAPHICS_STORAGE_WRITE=1` | 1 = disable descriptor-set memoization and mark bound storage buffers GPU-written for graphics shaders that write memory, so later CPU-decoded bindless handles … |
| `DM_VK_STORAGE_USAGE=1` | 1 = an uncompressed colour image also gets storage usage, so a storage view can bind it without the NVN IMAGE flag (gfx_vk_tex.c) |
| `DM_VK_TYPED_COLOR_OUTPUT=1` | 1 = build fragment shader variants that bitcast declared colour outputs to match integer or float attachment formats (falls back to the original module on … |
| `DM_VK_UBO_SAMPLER_MERGE=1` | 1 = OR the separate UBO sampler word into the raw UBO texture handle for single-element RS_UBO bindless bindings before extracting pool IDs |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.26 (`v1703936`) over the base game. The tested data pack also included 31 DLCs.

## Frame rate

- 60 fps in fights, and 30 fps in menus, Fatalities, and fight endings (the game's built-in caps).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| RedMagic 11 Pro (NX809J) | Adreno 840 | Turnip Gen8 V39 patched (Mesa 27.0.0-devel, git-2648b2059f) | 1.0.26 | `v0.4.0` | plays well: Konquer Story mode and Klassic Towers for 30 minutes; 60 fps in fights, 30 fps in menus and Fatalities/fight endings |
| Redmi Turbo 3 | Adreno 735 | - | 1.0.26 | - | playable (separate friend test) |

Tested on RedMagic 11 Pro with PR #723 (`bbe108ab2c1c9d5fbd1e87171a852ee9abe8185b`) and PR #724 (`8bb4a4e71595f8457bd75e66c1a5e67da120af92`).

## Options

- Tested on RedMagic 11 Pro with Turnip Gen8 V39 patched (Mesa 27.0.0-devel, `git-2648b2059f`).
- Earlier tests also used Docked mode with Super Resolution enabled.

## Quirks and known issues

- Menus, Fatalities, and fight endings run at 30 fps due to the game's built-in frame-rate caps; fights run at 60 fps.

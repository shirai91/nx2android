<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Mortal Kombat 1

![Mortal Kombat 1](../../../../docs/images/mortal-kombat-1.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01006560184E6000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.29.0 RedMagic 11 Pro NX809J (Adreno 840, Android 16; Turnip Gen8 V39 patched, Mesa 27.0.0-devel git-2648b2059f) |
| App package | `org.nx2a.mk1` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_ADAPTIVE_FPS=0` | the adaptive frame-rate governor (perf_android.c); 0 = off, the game runs at its own rate |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update `1.29.0` over the base game (tested with base + update only, without DLC in this run).

## Frame rate

- ~30 fps around present-interval transitions and ~60 fps in the fight (Kung Lao vs Raiden, overlay showing 60 fps), with a ~16.7 ms median frame time (`p50` 16.53–16.67 ms, `p95` 19.45–21.33 ms).
- One frame reached up to 219 ms in a sample window near a present-interval transition.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| RedMagic 11 Pro (NX809J, Android 16) | Adreno 840 | Turnip Gen8 V39 patched (Mesa 27.0.0-devel, git-2648b2059f) | 1.29.0 (base + update, no DLC) | development build `c67a20eb` | one completed fight (Kung Lao vs Raiden); ~30 fps around transitions, ~60 fps in fight |

Tested on development build `c67a20eb` (merging `upstream/main` `afe2c967` into profile commit `123c9895`); ~13 min from launch to log capture (one completed fight).

## Options

- Profile defaults: landscape orientation, Turnip Vulkan driver (`vulkan_driver turnip`), and adaptive FPS disabled (`DM_ADAPTIVE_FPS=0`).
- Pass `--vulkan-driver <path>` to pack an existing Turnip driver build if the porter does not find one automatically.

## Quirks and known issues

- A frame reached up to 219 ms in a sample window near a present-interval transition.
- The runtime log records unimplemented `nvnCommandBufferResolveDepthBuffer` calls and refused texture deswizzle warnings (`format 0x35`, `target 5`).

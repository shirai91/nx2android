<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Ys VIII: Lacrimosa of DANA

![Ys VIII: Lacrimosa of DANA](../../../../docs/images/ys-viii-lacrimosa-of-dana.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01007F200B0C0000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v1 (1.05) AYN Odin 3 (Adreno 830, Android 15); system driver |
| App package | `org.nx2a.ysviii` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_ALPHA_TEST=1` | 1 = apply NVN's alpha test (SetAlphaTest / SetAlphaRef): fragments whose colour-0 alpha fails the comparison are discarded |
| `DM_VK_LRZ_TOUCH=10` | the LRZ touches for Adreno: 0 = none, 1 = all, else a sum of bits: 2 = the one-texel depth read before passes that load a depth-stencil buffer (without it … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.05 (`v1`). The fix for a crash on New Game (`patches.py`) is made for this build; other versions were not tested.

## Frame rate

- 30 fps in the 3D scenes (as on Switch), 60 fps in the title screen. Held on the AYN Odin 3, with short hitches when a new area or effect loads.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 3 (Snapdragon 8 Elite, Android 15) | Adreno 830 | system | 1.05 | `v0.5.1` | plays: the title, a new game, the ship, the first fight, the opening movie, the first beach (about 1 hour) |

## Options

- None: the default options work.

## Quirks and known issues

- The game was tested up to the first beach of the island; later areas were not tested.

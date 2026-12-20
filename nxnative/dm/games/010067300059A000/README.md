<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Mario + Rabbids Kingdom Battle

![Mario + Rabbids Kingdom Battle](../../../../docs/images/mario-rabbids-kingdom-battle.jpg)

| | |
|---|---|
| Status | **wip** |
| Title ID | `010067300059A000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.9.589692 Honor Magic Vs3 (Adreno 740, Android 16) |
| App package | `org.nx2a.t010067300059a000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_X_TBUF_COPY=1` | 1: a storage buffer texture at an offset the texel buffer alignment refuses (Adreno 740: 64 bytes) is bound through an aligned scratch copy and copied back … |
| `DM_VK_FILLUP=f192225f9ed11fdf` | a compute shader key: after its dispatch the small R16F storage image (image unit 0) is blitted nearest into its 2x sibling, whose own writes the Adreno 740 … |
| `DM_VK_LIN_COPY_BACK=1` | 1 = a texture copy into a LINEAR texture in CPU-visible memory also copies the region back to its storage, so the CPU reads what the GPU copied … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.9.589692 (v589824) over the base game, with the four supplied add-on packs (DLC indices 1–4).
- The profile was checked with `v589824` (the `tested` row of android.tsv).

## Frame rate

- 30 fps (as on Switch): 26–30 fps while exploring on the tested device.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Honor Magic Vs3 FLC-AN00 (folded, outer display 2376×1060, Android 16) | Adreno 740 | system | 1.9.589692 (v589824), four add-on packs | `v0.5.1` | plays: the title, a saved file, World 1-1 exploration and the amiibo room |

## Options

- None: the default options work.

## Quirks and known issues

- Battles beyond the first area, later worlds and the add-on stories are untested: the profile is work in progress (`wip`).
- The game reserves its own 12 GB address region (Snowdrop's three-pool allocator); the profile keeps it at the original 4 GB × 3, and the porting notes are in the comment header of [`android.tsv`](android.tsv).

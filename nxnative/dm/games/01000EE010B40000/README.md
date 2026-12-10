<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Piczle Cross Adventure

![Piczle Cross Adventure](../../../../docs/images/piczle-cross-adventure.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01000EE010B40000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.piczlecrossadv` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.0.1.
- The profile was checked with `v65536` (the `tested` row of android.tsv).

## Frame rate

- 30 fps: the game presents every second vsync (its own present interval); frame times stay near 2 ms of GPU work, so the device is not the limit.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.1 (v65536) | `v0.5.1` | plays: the title, a puzzle solved with buttons, the save loaded after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- None known.

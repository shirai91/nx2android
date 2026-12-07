<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Super Mario Odyssey

![Super Mario Odyssey](../../../../docs/images/super-mario-odyssey.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100000000010000` |
| Tested with nx2android | `v0.2.0` |
| Tested build and device | v393216 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.supermarioodyssey` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_PASS_SPLIT=256` | split a pass into command buffers every N draws; 0 = never |
| `DM_VK_PASS_SPLIT_DEPTH=1` | with DM_VK_PASS_SPLIT: also split a pass that has a depth attachment (it writes back a depth texel before the second part, for Adreno's LRZ); 0 or unset = such … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.4.1.
- The profile was checked with `v393216` (the `tested` row of android.tsv).

## Frame rate

- 60 fps.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | not recorded | 1.4.1 (v393216) | `v0.2.0` | playable |

## Options

- Shake the device to throw Cappy.

## Quirks and known issues

- A save could stay on "Saving..." for good, at random (issue #262): the game's save thread finished before the game had marked the save as started. Fixed by the profile's same-core scheduling (`core_preempt`, as the Switch schedules a core); port the game again to get it.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Hades II

![Hades II](../../../../docs/images/hades-ii.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100A00019DE0000` |
| Tested with nx2android | `v0.1.2` |
| Tested build and device | v655360 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.hades2` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_SYNC_POLL_MS=5000` | a nvnSyncWait shorter than this many ms, on a sync whose GPU work is not done, waits for that work up to this long: Hades II polls its ring sync with timeout 0 … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.
- The profile was checked with `v655360` (the `tested` row of android.tsv).

## Frame rate

- 60 fps.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | not recorded | 1.0 (v655360) | `v0.1.2` | playable |

## Options

- Not recorded.

## Quirks and known issues

- Not recorded.

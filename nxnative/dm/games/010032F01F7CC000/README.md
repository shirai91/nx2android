<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Five Nights at Freddy's: Help Wanted 2

![Five Nights at Freddy's: Help Wanted 2](../../../../docs/images/five-nights-at-freddys-help-wanted-2.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010032F01F7CC000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.fnafhelpwanted2` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update v131072.
- The profile was checked with `v131072` (the `tested` row of android.tsv).

## Frame rate

- 30 fps, the game's own rate.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | v131072 | `v0.5.1` | plays: the title, a new game, the first task, the hub, the save loaded after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- At the first start the game shows the Steel Wool EULA. Read it and press any button to agree; the game keeps your answer in its save.
- Motion controls (flicking a Joy-Con) are not available; the game's button controls work.

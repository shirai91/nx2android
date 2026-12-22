<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Kingdom: New Lands

![Kingdom: New Lands](../../../../docs/images/kingdom-new-lands.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100BD9004AB6000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v262144 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.kingdomnewlands` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.3.1b.
- The profile was checked with `v262144` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch. Steady in the forest and at the camp, docked and handheld.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.3.1b (v262144) | `v0.5.1` | plays: the intro, the ride to the camp, day and night, rain, autosave and loading the save |

## Options

- None: the default options work.

## Quirks and known issues

- Black bars above and below the picture are normal: the game is 16:9.
- The forest is very dark at night: this is the game's own lighting, as on the Switch.
- The game saves by itself (autosave). A port made without this profile crashes at every start after the first autosave: port the game again with nx2android v0.5.1 or later.

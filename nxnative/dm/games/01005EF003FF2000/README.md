<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Kingdom Two Crowns

![Kingdom Two Crowns](../../../../docs/images/kingdom-two-crowns.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01005EF003FF2000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v2359296 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.kingdomtwocrowns` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 2.4.3 (shown in game as 2.4.3 (R23531)), with the DLC.
- The profile was checked with `v2359296` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch. Steady by day and at night, docked and handheld.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 2.4.3 (v2359296) | `v0.5.1` | plays: the menus, the campaign selector with the DLC, a new campaign, the ride to the camp, day and night, saving and resuming after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- At each start the game shows a PlayFab cross-platform save prompt. Choose SKIP (move with the left stick). The online save login was not tested.
- After the prompt the game may show an advert for a DLC: press B to close it.
- Black bars above and below the picture are normal: the game is 16:9.
- The forest is very dark at night: this is the game's own lighting, as on the Switch.

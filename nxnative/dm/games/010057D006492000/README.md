<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# OCTOPATH TRAVELER

![OCTOPATH TRAVELER](../../../../docs/images/octopath-traveler.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010057D006492000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v327680 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.t010057d006492000` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.0.5.
- The profile was checked with `v327680` (the `tested` row of android.tsv).

## Frame rate

- 60 fps (30 on Switch). The game limits itself to 30; the profile raises the engine's limit to 60. Steady in the story scenes and while walking.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.5 (v327680) | `v0.5.1` | plays: the title, new games as Cyrus, Therion and H'aanit, the opening stories, walking through the first towns, the menu, a save at a save point and loading it after a restart, a battle (Provoke, Summon Beast, BREAK), docked and handheld |
| Red Magic Astra (NP05J) | Adreno 830 | system | 1.0.5 (v327680) | earlier build | boots: the title, a new game, the traveler choice |

## Options

- None: the default options work.

## Quirks and known issues

- On a yes/no question (for example "Begin your adventure as Cyrus?") no choice is highlighted at first, and A does nothing. Press up or down on the D-pad first, then A.
- Black notches under the front edge of raised floors are normal: they are the dark space below the floor, as on the Switch.
- Saving works at the save points (the open books); there is no save in the main menu. The game also makes autosaves.
- Before each battle the screen breaks into pieces and goes black for a moment. This is the game's own transition, also on the Switch.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# OCTOPATH TRAVELER II

![OCTOPATH TRAVELER II](../../../../docs/images/octopath-traveler-ii.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100A3501946E000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.octopathtraveler2` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.1.1.
- The profile was checked with `v131072` (the `tested` row of android.tsv).

## Frame rate

- 60 fps (30 on Switch). The game limits itself to 30; the profile raises the engine's limit to 60. Story scenes, walking and battles hold 60 on the tested device, with a few dropped frames.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.1.1 (v131072) | `v0.5.1` | plays: the settings, the title, the Castti and Hikari prologues, the first battle, a save loaded after a restart, docked and handheld |

## Options

- None: the default options work.

## Quirks and known issues

- The menu (X) does not open on Castti's ship at the start of her story. This is the game's own lock: it opens later in the story.
- Continue on the title stays closed until the game writes its first story save.
- Bright flashes and colour splits in battle (hits, Break) and the moving cloud shadows on the desert are the game's own effects.

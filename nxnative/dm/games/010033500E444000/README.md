<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Ultimate Custom Night

![Ultimate Custom Night](../../../../docs/images/ultimate-custom-night.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010033500E444000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.fnafucn` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_AUDREN_EVENT_DIRECT=1` | the renderer handle's second word is the event itself, not a slot that points to it: the host's event check runs on SDK 10 and older too (Refunct's SDK 6.4.0 … |
| `DM_GL_ZERO_TEX=1` | a 2D texture made with no data (glTexStorage2D, glTexImage2D with no pixels) is cleared to 0, as the Switch's driver gives it; Adreno hands out old memory |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.2 (v131072). Other updates are not tested.

## Frame rate

- 60 fps, as on Switch.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.2 (v131072) | `v0.5.1` | plays: the character select, a full night (12 to 6 AM) with the office, cameras and vents; the save file is written |

## Options

- None: the default options work.

## Quirks and known issues

- The game uses a cursor moved with the left stick; touch does not press its buttons.
- The game draws a 16:9 picture: on a 16:10 screen there are black bars above and below it.

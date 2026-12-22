<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Five Nights at Freddy's: Sister Location

![Five Nights at Freddy's: Sister Location](../../../../docs/images/five-nights-at-freddys-sister-location.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01003B200E440000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v131072 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.fnafsisterlocation` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_GL_WINDOW=1280x720` | the window surface's size, WxH, for a game that creates its vi layer without a size and draws a fixed size (Five Nights at Freddy's: Sister Location: 1280x720 … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->
## Game version

- Update 1.0.2.
- The profile was checked with `v131072` (the `tested` row of android.tsv).

## Frame rate

- 60 fps, as on Switch.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | 1.0.2 (v131072) | `v0.5.1` | plays: the title menu, a new game (night 1), Continue after a restart, docked and handheld |

## Options

- None: the default options work.

## Quirks and known issues

- The game draws a 16:9 picture: on a 16:10 screen there are black bars above and below it.
- The scan lines, static and very dark rooms are the game's own look.

<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Dying Light: Platinum Edition

![Dying Light: Platinum Edition](../../../../docs/images/dying-light-platinum-edition.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01008C8012920000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v327680 POCO F8 Pro 2510DPC44G (Snapdragon 8 Elite, Adreno 830, Android 17) |
| App package | `org.nx2a.t01008c8012920000` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_MOVIE_TRUST_FRAME_BUFFER=1` | a video decoder in CPU mode writes a whole NV12 frame into the client buffer even when the capacity the game gave is smaller: Dying Light: Platinum Edition … |
| `DM_GPU_TURBO=need` | "auto" or 1: ask the GPU for its high clocks while the game is GPU-bound; "need": only while the game is held below its target; unset or 0 = no |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.5 (`v327680`). The base game alone was not tried.

## Frame rate

- 30 fps (as on Switch). The profile raises the GPU to its highest clock while the game misses 30 fps (`DM_GPU_TURBO=need`): without it the GPU's own governor held about 34 ms of GPU work a frame and the game ran at about 25 fps.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| POCO F8 Pro (2510DPC44G) | Adreno 830 | system (0800.75.1) | 1.0.5 | `v0.5.0` | plays without a crash: the movies, the menus, the prologue and the first quests in the slums, docked and handheld |

## Options

None: the default options work. The game's data is 16.4 GB.

## Quirks and known issues

- The phone warms up with the GPU at its highest clock: the battery was at about 40 °C after 30 minutes of play.
- Two of the game's job threads spin while they wait for work and keep about 20% of a CPU core each busy.

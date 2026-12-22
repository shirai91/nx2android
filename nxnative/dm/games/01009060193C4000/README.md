<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Five Nights at Freddy's: Security Breach

![Five Nights at Freddy's: Security Breach](../../../../docs/images/five-nights-at-freddys-security-breach.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01009060193C4000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v262144 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.fnafsb` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_MOVIE_EOS_EMPTY=1` | 1 = an H.264 movie's end-of-stream flag comes back on an empty output after the last picture, not on the last picture: Unreal 4's Electra player drops a … |
| `DM_VK_LRZ_TOUCH=0` | drop the LRZ touches: the one-texel depth read before passes that load a depth-stencil buffer (brings NEO's menu-wipe flicker back) the texel written back into … |
| `DM_VK_ASYNC_PIPE=0` | 0 = new pipelines are built on the replay thread, not in the background |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update v262144.
- The profile was checked with `v262144` (the `tested` row of android.tsv).

## Frame rate

- About 30 fps.
- The first time a new area or object shows, the game can stall for a short time (up to about 85 ms) while the graphics for it are made.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC) | Adreno 830 | system | v262144 | `v0.5.1` | plays: the title, the intro film, the first gameplay inside and outside Freddy, the save loaded after a restart |

## Options

- None: the default options work.

## Quirks and known issues

- At the first start the game shows the Steel Wool EULA. Read it and accept it yourself; the game keeps your answer in its save.
- In the "Exit Freddy" close-up, Freddy's body can show black patches for a single frame (about 1 frame in 60). Normal play shows no black flashes.

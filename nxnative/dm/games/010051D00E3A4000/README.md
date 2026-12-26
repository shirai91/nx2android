<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Rune Factory 4 Special

![Rune Factory 4 Special](../../../../docs/images/rune-factory-4-special.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010051D00E3A4000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.0.1 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.runefactory4` |
| Needs | a GPU that reads BC-compressed textures (Adreno, Xclipse; not Mali or PowerVR) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing steady` | frame pacing preset: DM_ADAPTIVE_FPS=0 |
| `DM_MOVIE_ASYNC=1` | 1 = movie packets are decoded on threads of their own and the send returns at once, as the SDK's does |
| `DM_AUDREN_CATCHUP_FRAMES=200` | catch-up frames (a frame rendered on the updating thread when nothing was rendered since the last update) only while fewer than this many frames have been … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Tested with update 1.0.1 on top of the base game, both DLC included, in German. The base game without the update is untested.
- This is a 32-bit game. The port translates its code to 64-bit, which takes a few seconds and needs nothing from you with the player's bundle; from the repository a C compiler (`clang` or `gcc`) has to be on the PC.

## Frame rate

- 60 fps in the menus, the first fight, the palace room and on the farm (frame time p50 16.7 ms, 95% of the frames under 19 to 21 ms). The opening film runs at 30 fps and the story films at 60 fps.
- The game speed is tied to 60 Hz, so a 120 Hz screen does not speed it up.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor | Adreno 740 | Turnip Gen8 V39 | 1.0.1 | `v0.5.1` | plays: the films, a new game with the first fight and the name entry, loading a save, sleeping, the next morning and the farm; 15 minutes in one run |
| AYN Thor | Adreno 740 | StevenMX v27.0.0-R4 and R4-patch, MrPurple T31v2 | 1.0.1 | `v0.5.1` | 12 starts each, the title screen |
| AYN Thor | Adreno 740 | system (512.676.53) | 1.0.1 | `v0.5.1` | 30 starts, the title screen |

## Options

- None: the default options work, with the system's driver or a Turnip driver.

## Quirks and known issues

- The town, the dungeons, the DLC episodes and docked mode have not been played yet.
- The coloured bits that float over the title screen are the game's confetti.

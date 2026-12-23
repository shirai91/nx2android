<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Minecraft

![Minecraft](../../../../docs/images/minecraft.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100D71004694000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | 1.26.45 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.minecraft` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_VK_AHEAD=1` | how many of a Vulkan game's frames may wait for the present thread (1 to 3): each one is a vsync more between the game's present and the screen; 0 (default) or … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.26.45 (v10485760; the game shows v26.45). The base game alone and other updates were not tested.

## Frame rate

- 60 fps in the world on the AYN Thor; single late frames while a world loads. The GPU is about 30% busy at its lowest clock and the game takes about one CPU core.
- Input lag, from the game's present to the screen: about 59 ms.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Thor (Android 13) | Adreno 740 | Mesa Turnip Gen8 V39-patched (`--vulkan-driver`) | 1.26.45 | `v0.5.1` | plays: a new survival world, mining, the inventory, a death and the respawn, save and load |

## Options

- Port with a Turnip driver (`--vulkan-driver`; tested with Turnip Gen8 V39-patched). The device's own Vulkan driver was not tested.

## Quirks and known issues

- Offline only: no Microsoft or Nintendo account, Marketplace, Realms or servers.
- The welcome window that comes up once offers "Sign in now": choose "Maybe later". Signing in cannot work and left the menu empty; closing the app and starting it again brings it back.
- Not tested: the Nether, the End, big worlds, docked mode, split screen and local play with others (the main menu's local mode itself works for playing alone).

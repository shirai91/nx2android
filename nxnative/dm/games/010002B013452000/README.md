<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Doodle Games Bundle

![Doodle Games Bundle](../../../../docs/images/doodle-games-bundle.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010002B013452000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v0 AYN Odin 2 Mini (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.doodlegamesbundle` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `pacing fixed30` | frame pacing preset: DM_FPS_TARGET=30, DM_ADAPTIVE_FPS=0 |
| `DM_FPS_CHOICE=1` | 1 = the pause menu's Game tab has a Frame rate row, 30 or 60 fps, which sets DM_FPS_TARGET while the game runs (settings.txt fps_target=) |
| `DM_GL_WINDOW=1280x720` | the window surface's size, WxH, for a game that creates its vi layer without a size and draws a fixed size (Five Nights at Freddy's: Sister Location: 1280x720 … |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game 1.0.0 (v0): Doodle God: Evolution and Doodle Mafia.
- The two games are one program with a menu to choose. Port each as an app of its own, which starts its game at once: `--program 1` for Doodle God: Evolution (`org.nx2a.doodlegod`), `--program 2` for Doodle Mafia (`org.nx2a.doodlemafia`). Without `--program` you get the bundle with its menu.

## Frame rate

- 30 fps by default. The pause menu's Game tab has a **Frame rate** row for 60 fps; the logo film and the way to the menu take the same time at both.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 Mini (Android 13) | Adreno 740 | Mesa Turnip v27.0.0-R4-patch (`--vulkan-driver`) | 1.0.0 | `v0.5.1` | plays: both menus, both introductions, the first pages, the save after a restart; both apps start their game and end with Exit |

## Options

- `--program 1` or `--program 2` (above); `--icon <picture>` gives each app its own icon, since both carry the bundle's.
- The other default options work. The game draws with the device's own OpenGL ES driver; a Turnip driver only shows the finished frames.

## Quirks and known issues

- A save holds both games. One of the bundle can be imported into each app.
- In Doodle Mafia's main menu the selection moves with the stick or by touch, not with the D-pad: the game has it so.
- The picture is 1280x720 in both operation modes: the game cuts its menus for that size.
- Not tested: anything past the first pages, the shop, docked mode, touch beyond the menu and the on-screen gamepad.

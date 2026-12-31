<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Shadowverse: Champion's Battle

![Shadowverse: Champion's Battle](../../../../docs/images/shadowverse-champions-battle.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `01003B90136DA000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v0 AYN Odin 2 (Snapdragon 8 Gen 2 QCS8550, Adreno 740, Android 13; Mesa Turnip, MrPurple T30) |
| App package | `org.nx2a.shadowverse` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Base game, version 1.3.0 (v0, USA, main build `1f936e043fb8c349b1da246dc08ac556`), with its DLC. The camera fix (`fps_locks.tsv`) works only on this build; other versions are untested.

## Frame rate

- 30 fps by default, with 2 of 40,200 frames late on screen in a 22 minute session. In the academy courtyard on the AYN Odin 2: GPU about 40% busy at 401 MHz, the whole device about 3.3 W while walking.
- 60 fps with `--fps60` (the GUI's 60 fps option), at normal game speed. It draws twice the frames: GPU about 71 to 79% busy, the whole device about 4.9 to 5.3 W, so the battery drains about 50% faster. Loading screens drop below 60 for a few seconds.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin 2 (Android 13) | Adreno 740 | MrPurple Turnip T30 (`mrpurple_t30.so`) | 1.3.0 | `v0.5.1` | plays: the title, a new save, the opening, the academy, a card battle, the menus and saving |
| AYN Odin 3 (Android 15) | Adreno 830 | MrPurple Turnip T30 (`mrpurple_t30.so`) | 1.3.0 | `v0.5.1` | short check with a save from the first hours: the title and walking in the academy courtyard, at 30 and at 60 fps |

## Options

- Port with `--vulkan-driver` pointing at MrPurple Turnip T30, the only driver the port was tested with.
- Leave the 60 fps option off for the best battery life.

## Quirks and known issues

- Experimental: only the first hours were played.
- Online play was not tested. The port tells the game that there is no network connection, and that no news was delivered.
- The first visit to a place or the first use of an effect can stutter while its pipelines are built. The next time it does not.
- The log has a few `[RED] yield watchdog` lines. Unity's worker threads poll for work while they are idle; this does no harm.

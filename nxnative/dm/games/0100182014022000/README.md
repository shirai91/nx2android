<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Grand Theft Auto: Vice City – The Definitive Edition

![Grand Theft Auto: Vice City – The Definitive Edition](../../../../docs/images/gta-vice-city-definitive-edition.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100182014022000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v524288 AYN Odin3 (Adreno 830, Turnip 27.0.0-devel, Android 15) |
| App package | `org.nx2a.t0100182014022000` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.0.8 (`v524288`). Other updates were not tried.

## Frame rate

- 30 fps, the rate the game asks for.
- Driving through the city can cause short stutters while new areas load, and loading a save stutters too.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| AYN Odin3 | Adreno 830 | Turnip 27.0.0-devel (git-2648b2059f) | 1.0.8 | `v0.5.1` | plays: a new game, the intro, the hotel, a loaded save, driving through the city (runs of up to 14 minutes) |

## Options

- Connect the Android device with USB debugging on while you port: the game's own decoder unpacks the shaders on it.
- `--vulkan-driver <libvulkan_freedreno.so>` (or `porter config turnip <path>`): Mesa's Turnip, the only driver this game was tested with. The device's own driver was not tried.

## Quirks and known issues

- The thin neon lines on some buildings, such as the Malibu club, look broken and flicker. This was not compared with a Switch.

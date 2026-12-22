<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# ASTRONEER

![ASTRONEER](../../../../docs/images/astroneer.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100E63013E60000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v2359296 POCO F8 Pro 2510DPC44G (Snapdragon 8 Elite, Adreno 830, Android 17) |
| App package | `org.nx2a.t0100e63013e60000` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.45.1 (`v2359296`). The base game alone was not tried.

## Frame rate

- 30 fps (as on Switch) handheld and docked, with the GPU at about 21–28 ms of work a frame handheld and 20–31 ms docked.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| POCO F8 Pro (2510DPC44G) | Adreno 830 | system (0800.75.1) | 1.45.1 | `v0.5.0` | plays: the title, a new game, the landing and the first planet with sound; one 44-minute session, half handheld and half docked, no crash |

## Options

None: the default options work.

## Quirks and known issues

- The log shows `audren: a second renderer (the host drives only one)`; the game's music and sounds play.
- Name the update file with its title ID and version (`ASTRONEER [0100E63013E60800][v2359296].nsp`) if porter lists it as `update None`.

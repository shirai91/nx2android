<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Castlevania: Belmont's Curse

![Castlevania: Belmont's Curse](../../../../docs/images/castlevania-belmonts-curse.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100BA4026E94000` |
| Tested with nx2android | `v0.2.0` |
| Tested build and device | v65536 Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) |
| App package | `org.nx2a.castlevaniabelmontscurse` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0.
- The profile was checked with `v65536` (the `tested` row of android.tsv).

## Frame rate

- 60 fps.
- Xiaomi 12 (Adreno 730, system driver, handheld 720p, no cooler): 30 to 40 fps. A 25-minute session ran mostly at 30 (GPU p50 about 24 ms), the 21-minute final session at 40 and 30 (GPU p50 about 20 ms).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | not recorded | 1.1.0 (v65536) | `v0.2.0` | playable |
| Xiaomi 12 (2201123G, Snapdragon 8 Gen 1, Android 15) | Adreno 730 | Qualcomm 512.615.95 (system, Vulkan 1.1) | 1.1.0 (v65536) | `d4bccf0d` | plays: from the start through the final boss to the normal ending, 17.6 hours on the save's clock, no crashes. Handheld (720p), no cooler: 30 to 40 fps, with short stutters in boss fights and when many enemies and effects are on screen. Docked (1080p): comfortable with an external cooler (player's report, not logged) |

## Options

- Not recorded.

## Quirks and known issues

- Adreno 730 with Turnip (25.99.99 and faux123 26.2.99): opening the in-game map hung the GPU (`vkQueueSubmit: -4`) and the app closed. The system driver does not do this. Seen by the player in November 2026; no log kept.

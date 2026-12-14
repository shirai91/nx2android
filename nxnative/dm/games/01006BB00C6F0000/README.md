<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# The Legend of Zelda: Link's Awakening

![The Legend of Zelda: Link's Awakening](../../../../docs/images/the-legend-of-zelda-links-awakening.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01006BB00C6F0000` |
| Tested with nx2android | `v0.4.0` |
| Tested build and device | v131072 Lenovo TB323FU (Snapdragon 8 Elite Gen 5, Adreno 840, Android 16) |
| App package | `org.nx2a.t01006bb00c6f0000` |
| Needs | your console's firmware dump (`--firmware`, the GUI's Firmware field) for shared font (standard), shared font (Nintendo extension), shared font (simplified Chinese), shared font (traditional Chinese), shared font (Korean) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.1.0.
- The profile was checked with `v131072` (the `tested` row of android.tsv).

## Frame rate

- 60 fps (drops to 30 on slow frames by default; uncomment the two NOPs in `patches.py` to hold 60 on fast chips — may cause judder and slow-motion on older devices).
- On the Lenovo Legion Y700 (Snapdragon 8 Elite) it holds 60 fps docked and handheld in Mabe Village: frame time p95 17-19 ms, no frame late on screen.
- The game runs its own 60/30 controller: it shows a frame for two vsyncs after one that ran long. Builds before the fixes for issue #748 could step it to 40 fps after a load, where it then flipped between 60 and 30 many times a second (frames up to 50 ms); the frame-rate governor now leaves such a game at 60 and lets its own controller pace it.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo TB323FU (Snapdragon 8 Elite Gen 5, Adreno 840, Android 16) | Adreno 840 | not recorded | 1.1.0 (v131072) | `v0.4.0` | playable |
| Lenovo TB322FC (Legion Y700, Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | Qualcomm (system) | 1.1.0 (v131072) | `main` after `v0.4.0` (#748) | playable, 60 fps docked and handheld |

Tested on the Lenovo TB323FU (Snapdragon 8 Elite Gen 5, Adreno 840) and the Lenovo Legion Y700 (TB322FC, Snapdragon 8 Elite, Adreno 830).

## Options

- Needs your console's firmware for its fonts (`--firmware`): without them the game crashes at startup because the fallback font lacks `U+25A1`.
- On a weaker GPU (an Adreno 740 drew docked frames in about 31 ms), add the line `DM_GPU_TURBO=auto` to the app's `env.txt` (in `Android/data/<package>/files/`): it holds the GPU at its highest clock while frames miss the display. On the Legion Y700 it took the GPU from about 9 to 6.3 ms a frame, but it is not needed there and costs battery. Handheld mode draws 720p and is lighter still. Not measured on an Adreno 740 yet.

## Quirks and known issues

- A new area can hitch while it loads.

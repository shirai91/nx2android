<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# DRAGON QUEST I & II HD-2D Remake

![DRAGON QUEST I & II HD-2D Remake](../../../../docs/images/dragon-quest-i-ii-hd-2d-remake.jpg)

| | |
|---|---|
| Status | **experimental** |
| Title ID | `0100D7C01F254000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | v131072 Xiaomi 15 (Adreno 830) |
| App package | `org.nx2a.dragonquest12` |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `docked=0` | pause menu default on first launch: docked mode (1) or handheld mode (0) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

The profile registers update 1.0.2 (`v131072`). The device run included all six add-ons. Other builds were outside the test.

## Frame rate

The port targets 30 FPS at a 1280×720 handheld output. On the Xiaomi 15, a DQ II Moonahan sample presented 30.00 FPS across 502 frame intervals. A 55-second DQ I overworld and battle-transition sample averaged 28.88 FPS across 1,361 sampled intervals. Both samples had a p99 interval of 49.41 ms.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
| --- | --- | --- | --- | --- | --- |
| Xiaomi 15 (24129PN74C, Android 16) | Adreno 830 | Qualcomm system 512.800.71 | 1.0.2 | `f451c146` with this profile | DQ I quick-save reload, overworld and battle. DQ II autosave reload, Moonahan and overworld traversal, forest battle and autosave. |

## Options

The profile starts in handheld mode and uses the system Vulkan driver. The device run used the touch controls and Simplified Chinese. Select Simplified Chinese with `--language zh-Hans`.

## Quirks and known issues

During bring-up, Xiaomi's 6 GiB process PSS limit stopped the app in docked mode during the Moonbrooke prologue. Keep handheld mode on this device. Palace flicker has been reported during earlier play. Short internal captures under Turnip V40 and Qualcomm 512.891.17 showed no broad brightness flash in the Samaltria throne room.

In an earlier four-driver comparison, Turnip V40 had the lowest process CPU time and GPU busy time in a matched Moonahan chapel walk at 30 FPS. The wired samples leave long-session cooling and unplugged battery usage unverified.

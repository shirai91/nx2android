<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Xenoblade Chronicles 3

![Xenoblade Chronicles 3](../../../../docs/images/xenoblade-chronicles-3.jpg)

| | |
|---|---|
| Status | **wip** |
| Title ID | `010074F013262000` |
| Tested with nx2android | `v0.1.0` |
| Tested build and device | v720896 AYN Odin 2 Portal (Snapdragon 8 Gen 2, Adreno 740, Android 13) |
| App package | `org.nx2a.xc3` |
| Vulkan driver | Turnip: the port packs Mesa's Turnip driver when the porter finds it (`vulkan_driver turnip`) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_NVN_ASYNC=1` | asynchronous replay: submissions and presents run on a replay thread, syncs wait for the job's replay and then its GPU fence |
| `DM_PIN_REPLAY=prime` | pin the replay thread to fast cores: 0 = no, "prime" = the fastest core, "need" = the fastest core only while the replay is slow, other values = the big cores |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Updates 2.2.0 and 2.2.1 (same `main` build).
- The profile was checked with `v720896` (the `tested` row of android.tsv); 2.2.0 (`v655360`) earlier on the Y700.

## Frame rate

- 30 fps by default.
- 60 fps with **60 fps** (`--fps60`): the profile's own memory writes and frame-step patches; cutscenes stay at 30. On the Odin 2 Portal in Handheld mode with Super resolution: 40-60 fps, mostly 60 in the opening battle.
- The 60 fps port holds the game's render scale at 100% (720p) instead of letting it drop to about 504p.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 TB322FC (Snapdragon 8 Elite, Adreno 830, Android 16) | Adreno 830 | not recorded | 2.2.0 (v655360) | `v0.1.0` | wip |
| AYN Odin 2 Portal (Snapdragon 8 Gen 2, Adreno 740, Android 13) | Adreno 740 | Turnip 26.0.0 | 2.2.1 (v720896) | `v0.5.0` + this change | wip, 40-60 fps |

## Options

- Best picture for its speed on an Adreno 740 (Odin 2 Portal), with the 60 fps port: pause menu **Handheld** and **Super resolution** on (sharpness 50%).
  The game renders 720p and SGSR 1.0 upscales it to 1080p: 40-60 fps.
- Docked at the held 100% scale renders the same 720p plus the game's own 1080p upscale, and costs about 25 ms of GPU a frame: 30 fps.

## Quirks and known issues

- **work in progress**: some effects and models don't draw yet.

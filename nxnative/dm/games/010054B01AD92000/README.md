<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Unicorn Overlord (Asia)

![Unicorn Overlord (Asia)](../../../../docs/images/unicorn-overlord-asia.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `010054B01AD92000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v262144 Xiaomi Redmi K60 (23013PC75G, Snapdragon 8+ Gen 1, Adreno 730, Vulkan 1.1, Android 15) |
| App package | `org.nx2a.unicornoverlordasia` |
| Needs | a GPU that reads BC-compressed textures (Adreno, Xclipse; not Mali or PowerVR) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `docked=0` | pause menu default on first launch: docked mode (1) or handheld mode (0) |
| `DM_VK_ZEROCOPY_MAX_MB=512` | pools above this many MB are not mapped zero-copy; 0 = no limit |
| `DM_NVN_ASYNC=1` | asynchronous replay: submissions and presents run on a replay thread, syncs wait for the job's replay and then its GPU fence |
| `DM_VK_UBWC=1` | framebuffer compression mode bits (Adreno UBWC) |
| `DM_ADAPT_UP_PCT=50` | the governor steps up a rate when frames fit in this percent of the faster rate's budget (1..99) |
| `DM_VK_PASS_SPLIT=512` | split a pass into command buffers every N draws; 0 = never |
| `DM_PIN_REPLAY=prime` | pin the replay thread to fast cores: 0 = no, "prime" = the fastest core, "need" = the fastest core only while the replay is slow, other values = the big cores |
| `DM_VK_SETSPLIT=1` | 1 = a descriptor set change may split the command buffer |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update 1.05 (`v262144`), Asian release (Korean, Traditional Chinese, Simplified Chinese).
- The profile was tested with `v262144` (the `tested` row of [`android.tsv`](android.tsv)). Base game `v0` without the update is not registered in [`game.tsv`](game.tsv).
- The two DLCs (`010054B01AD93001`, `010054B01AD93002`) are license-only (only the SDK's placeholder file in RomFS).

## Frame rate

- 40–60 fps in handheld mode (720p, default `docked=0`) on Snapdragon 8+ Gen 1 / Adreno 730: 60 fps in menus and the opening, 40–60 fps across Stage 1 (up to 2,529 draws/frame, GPU p50 ≤ 16.47 ms) and dense prologue battle map passes (up to 4,103 draws/frame, GPU p50 ≤ 15.03 ms in an earlier handheld check).
- Docked 1080p runs at 60 fps in menus/opening and ~22–40 fps in heavy prologue battle map scenes (up to 6,796 draws/frame, GPU p50 up to 34.26 ms) on Adreno 730.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi Redmi K60 (23013PC75G, Snapdragon 8+ Gen 1, Android 15) | Adreno 730 | Qualcomm 512.615.95 | 1.05 (`v262144`) | `v0.5.1` (`84ada82`) | playable: logos, title, opening, prologue battle map, full battle & WIN return to map, Stage 1 manual save → cold restart → reload, Simplified Chinese text, audio clean (0 underruns) |
| Lenovo Legion Y700 TB320FC (Snapdragon 8+ Gen 1, Android 15) | Adreno 730 | not recorded | 1.05 (`v262144`) | earlier | profile bring-up / handheld & replay tuning |

## Options

- Default options work: handheld mode (`docked=0`) and the Adreno replay/memory-pool switches are set automatically by [`android.tsv`](android.tsv).
- Set `-l zh-Hans`, `zh-Hant`, or `ko` (or pick the language in the GUI) to choose Simplified Chinese, Traditional Chinese, or Korean. The game renders CJK text from its own CPK archives (`Unicorn_CN.CPK`, `Unicorn_TW.CPK`, `Unicorn_KO.CPK`) and does not need `--firmware` shared fonts.

## Quirks and known issues

- On Adreno 730, `DM_VK_ZEROCOPY_MAX_MB=512` forces the 860 MB memory pool through a host-copied fallback (expected `[RED]` log line at startup, avoiding gralloc aborts on an 860 MB hardware buffer allocation).
- Occasional `yield watchdog` log lines on `FnSwitchRenderFiber` may appear in the app log during long battle sessions (seen 4 times in the 13 min docked battle run, 0 times in both 720p Stage 1 save/reload runs); no crash or hang occurred.

## Porting notes

Update 1.05 (`v262144`) over the base game, SDK 16.2.4: the Korean / Chinese release, under its own title ID (`010054B01AD92000`). Vanillaware's engine on NVN, as in the western release ([`010069401ADB8000`](../010069401ADB8000/README.md)), with the same `sdk` build (`12f161039300861f1054371f0e36b8c9`) and a release-specific `main` build (`9c3116f0333ea157526612d17354b375`).

- **Memory and alignment**: uses the western profile's 4 GB layout (`alloc_big_align on`, `mem_used 0x5c00000`, `mem_reserve 0x100000000`, `mem_alias 0x10000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000`) in [`game.tsv`](game.tsv).
- **Files and shaders**: 5 CRI CPK archives (`Unicorn.CPK`, `UnicornPatch.CPK`, `Unicorn_KO.CPK`, `Unicorn_CN.CPK`, `Unicorn_TW.CPK`) and 1,725 GLSLC shaders from `main`, matching the western shader keys.
- **On-screen gamepad**: mapped in [`themes.tsv`](../../android/themes/themes.tsv) to the `unicornoverlord` theme pack.

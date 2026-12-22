<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Magical Girl Witch Trials

![Magical Girl Witch Trials](../../../../docs/images/magical-girl-witch-trials.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01006C5027060000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Xiaomi Redmi K60 (23013PC75G, Snapdragon 8+ Gen 1, Adreno 730, Vulkan 1.1, Android 15) |
| App package | `org.nx2a.magicalgirlwitchtrials` |
| Needs | a GPU that reads BC-compressed textures (Adreno, Xclipse; not Mali or PowerVR) |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update `2.0.1b` (`v65536`), Chinese Traditional release (`01006C5027060000`).
- Checked with `v65536` (`android.tsv`).

## Frame rate

- 60 fps (docked 1080p on Xiaomi Redmi K60 / Adreno 730: steady `frame time p50 16.64–16.65 ms`, `GPU p50 3.54–4.78 ms` after initial loading).

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Xiaomi Redmi K60 (23013PC75G, Snapdragon 8+ Gen 1, Android 15) | Adreno 730 | Qualcomm 512.615.95 | 2.0.1b (`v65536`) | `v0.5.1` (`c92ab56`) | playable: title, New Game, Chapter 1 story, Traditional Chinese text (`--shared-font`), History/Smartphone menus, Slot 1 manual save → cold restart → Load Game back to saved line; 60 fps, 0 underruns, 0 `[RED]` |
| AYN Thor (Snapdragon 8 Gen 2, Android 13) | Adreno 740 | system | 2.0.1b (`v65536`) | earlier | boot, title, early story at 60 fps (21,000 frames, 0 `[RED]`) |

## Options

- Pass `-l zh-Hant` and `--shared-font <Pan-CJK .ttf>` (for example `NotoSansCJKsc-Regular.ttf`) when porting: the game calls `nn::pl` Switch shared fonts (`standard.ttf` and `nintendo_ext.ttf`), so a Pan-CJK font is needed to avoid missing Chinese glyphs.

## Quirks and known issues

- Later chapters, witch trials, MP4 video playback through `subsdk0`, touch input, and non-Adreno GPUs have not been tested yet.

## Porting notes

Unity 6000.0.72f1 IL2CPP with FMOD on NVN, SDK 21.4.7; modules `main`, `subsdk0` (`NintendoSDK_movie`), and `sdk`.

- **Addressables shaders**: 644 UnityFS bundles under `Data/StreamingAssets/aa/Switch` carry Unity 6 Shader type trees (`2,421` split shaders, `2,425` translated SPIR-V shaders).
- **Memory layout**: NPDM declares 16 MB of system resource (`sys_resource 0x1000000`) with no heap (`mem_reserve 0x140000000`, `mem_alias 0x118000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000` in [`game.tsv`](game.tsv)), matching Unity 6 virtual address memory expectations.
- **Textures**: uses BC1 (`0x42`) and BC3 (`0x44`) packaged textures (`requires bcn` in [`android.tsv`](android.tsv)).

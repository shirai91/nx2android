<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Stacklands

![Stacklands](../../../../docs/images/stacklands.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `01008B701BEE8000` |
| Tested with nx2android | `v0.5.1` |
| Tested build and device | v65536 Lenovo Legion Y700 (TB322FC, Snapdragon 8 Elite, Adreno 830, Vulkan 1.3, Android 16) |
| App package | `org.nx2a.stacklands` |
| Needs | a GPU that reads BC-compressed textures (Adreno, Xclipse; not Mali or PowerVR) |

The profile sets these for you (`android.tsv`); a player changes the pause menu ones in the game, and the env rows in the data pack's `env.txt`:

| Row | What it does |
|---|---|
| `DM_FPS_PIN=60` | pin the governor at 60, 40 or 30 fps; 0 = no pin |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

## Game version

- Update `1.4.2.0` (`v65536`), with the base game `01008B701BEE8000`.

## Frame rate

- 60 fps on the Lenovo Legion Y700, docked 1080p: frame time p50 16.6 ms, GPU about 14.6 ms a frame on the title and the board.
- The profile pins the rate at 60 (`env DM_FPS_PIN=60` in `android.tsv`). Without the pin, one burst of late frames stepped the adaptive rate down to 40 fps, and it stayed there: at 40 the clocks drop and the frame work grows from 14.7 to 18.8 ms, over the 60 fps budget. To let the rate adapt again on a slower device, put `DM_FPS_PIN=0` in the app's `env.txt`.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| Lenovo Legion Y700 (TB322FC, Snapdragon 8 Elite, Android 16) | Adreno 830 | Qualcomm 512.800.72 | 1.4.2.0 (`v65536`) | `v0.5.1` | playable: title, new run, booster packs, stacking, quests, pause menu, options, save, Continue Run; 60 fps, 0 audio underruns, 0 `[RED]` |

## Options

- None: the default options work. The 60 fps pin is in the profile (see Frame rate).

## Quirks and known issues

- The controls are the Switch version's, by button position: **B** (the bottom face button) grabs and drags cards and opens packs, **A** pauses and resumes time, **X** changes the speed, **Y** sells the card under the cursor, the **D-pad** moves the cursor from card to card, the **left stick** moves it freely, **ZL** / **ZR** zoom, **Minus** moves the focus to the Quests / Ideas panel and back, **Plus** opens the pause menu. Pressing A on a card pauses the game instead of picking it up.
- Touch does nothing: the game runs in docked mode, where the Switch has no touch screen. Play with the on-screen gamepad or a controller.
- The black `???` boxes in the shop row are packs not unlocked yet; they fill as you finish quests.

## Porting notes

Unity 2022.3.4f1 IL2CPP with FMOD on NVN, SDK 16.2.4.

- **Memory**: Unity reserves its memory as 16 MB address regions; the guessed 4.375 GB alias region ran out 5 s after start. The profile sets a 16 GB alias region, as the Picross ports ([`game.tsv`](game.tsv)).
- **Render passes**: the scene is an 8x MSAA RGBA16F 1080p target, and Unity puts an NVN `INVALIDATE_SHADER` barrier (`0x20`) after every sprite draw. Each barrier ended the Vulkan render pass, so the multisampled targets were stored and loaded about 50 times a frame (26 ms GPU, 37 fps). `order_keep 0x27` keeps such barriers inside the pass unless the next draw needs them; a core fix also keeps a pass that holds only clears from running on its own at a `0x13` barrier.

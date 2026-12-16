<!-- game facts: made by docs/gen_tables.py from android.tsv; edit android.tsv, not this block -->
# Tales of Berseria Remastered

![Tales of Berseria Remastered](../../../../docs/images/tales-of-berseria-remastered.jpg)

| | |
|---|---|
| Status | **playable** |
| Title ID | `0100C2801F22C000` |
| Tested with nx2android | `v0.5.0` |
| Tested build and device | 1.0.5 AYN Thor (Snapdragon 8 Gen 2, Adreno 740, Android 13, StevenMX Turnip V39-patched) |
| App package | `org.nx2a.talesofberseriaremastered` |

Read the profile's porting log in the comment header of [`android.tsv`](android.tsv). Back to the [games list](../../../../README.md#games).
<!-- end of the game facts -->

<!--
The page of one ported game: nxnative/dm/games/<title ID>/README.md. It is for players first: what works, on what, and how to port it well.
docs/gen_tables.py makes it from this template when the profile has readme_image and readme_tag rows and no README.md yet, and writes the block
above (title, picture, status, tested version, what the profile sets) from android.tsv on every run. Write the sections below by hand; keep their
headings (the check fails without them, or with a TODO: line left). Add sections of your own under them if the game needs more
(a route to test, how to play by touch, porting notes for developers). The long porting log stays in android.tsv's comment header.
Delete this comment.
-->

## Game version

- the game update the port was tested with update 1.0.2.

## Frame rate

- the game holds on the tested device 60fps on Odin 3 and 30fps on Odin 2 mini and AYN Thor.

## Tested devices

| Device | GPU | Vulkan driver | Game version | nx2android | Result |
|---|---|---|---|---|---|
| TODO: Odin 3, Odin 2 Mini, AYN Thor | Adreno 830, Adreno 740 | StevenMX V39-patched | 1.0.2 | `v0.5.0` | plays: the title, a new save, the first area |

## Options

- None: the default options work.

## Quirks and known issues

- None known.

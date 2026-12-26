# Doodle God: Evolution as an app of its own (android.tsv app 1): cuts for this app only, porter gives them to the rewriter with DM_PATCHES_EXTRA
CUTS = {
  # Doodle Games Bundle 1.0.0 main. The program keeps the game chosen last in its save (config_all.xml, bundle_current_game: DG or DM) and starts it again (GameChanging, main+0x680); with nothing
  # saved it shows its choice of the two games. "Exit" in a game's menu is the command selectGame with "selector", the way back to that choice (main+0xcd28).
  'b426ce958da8f30d560145afb8196a11': [
    (0x77c, 'f4020036', '1f2003d5', 'tbz w20,#0: no game saved → nop: this app always has one'),
    (0x7a0, 'e8630091e103009152fd0094', '89808852e908a072e91b00b9', 'the saved game read into the string at sp+0x18 → "DG" (libc++ short string: length * 2, then the text)'),
    (0xcd48, '932240a9', '2f020014', 'selectGame → the command exit (main+0xd604), which asks and ends the app'),
    # The way out, which the bundle never takes: main+0x3481d0 writes the save and closes the sound, then deletes an object that is gone already (main+0x348238, a crash).
    # Its memory goes with the app: back from there at once, and nnMain returns
    (0x348230, '800000b4', '2f000014', "cbz x0: the object to delete → the function's end"),
    (0x440, '3c1f0d94', '1f2003d5', 'bl main+0x348130 (more of the same) → nop'),
  ],
}

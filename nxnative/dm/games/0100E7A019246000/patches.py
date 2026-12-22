# Library of Ruina (0100E7A019246000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's NSO build ID;
# CUTS as described there ("Registered patches")
CUTS = {
  # Library of Ruina 1.03 (v262144) main
  'aeea627ddbd1214764dfef5f965e94a2': [
    # Start-up order race. EntryScene.Update (main+0x210f420) calls OnPlayEnd (main+0x210f5c0), which stores the option data model in EntryScene+0x20, only once
    # SplashScreen.isFinished is true (main+0x210f458). GlobalGameManager.Init's callback (main+0x2111760) calls GotoTitleOrSelectLanguge → GoToTitle_Controller
    # (main+0x21101b0), which sets its once-flag (+0x30) and then reads the model at +0x20. On the Y700 the callback came 0.5 s before the splash screen ended
    # (12.52 s against 13.03 s; 17.28 s against 17.78 s): the model was null, the method threw before it activated the title objects, the stage scene
    # (Stage_Hod_New, with UISoundManager in the PopupCanvas prefab) was never loaded, and after the opening movie GameOpeningController.Update
    # (main+0x16f2c78) waited for UISoundManager.instance for good: the game stayed on the movie's last picture. Without the splash test OnPlayEnd runs in the
    # first Update, before the callback
    (0x210f45c, '60000036', '1f2003d5', 'EntryScene.Update: tbz w0,#0 (SplashScreen.isFinished) → nop'),
  ],
}

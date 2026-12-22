// Android's file picker for the save manager (save_picker_android.c, java/org/nx2a/SavePicker.java)
#pragma once
#include <android/native_activity.h>

enum { DM_PICK_EXPORT = 1, DM_PICK_IMPORT = 2 };
enum { DM_PICK_DONE, DM_PICK_CANCELLED, DM_PICK_FAILED, DM_PICK_NONE, DM_PICK_NOT_ZIP };   // NONE: the device has no file picker (nothing was shown)
// Export: the player chooses a place, the file path is written there as name. Import: the player chooses a file, copied to path.
// Returns 0 when the picker was asked for: dm_save_picked follows on another thread; -1 when it cannot be
int dm_save_pick(ANativeActivity *act, int what, const char *path, const char *name);
void dm_save_picked(int what, int status, const char *text);   // front_android.c: the file's name, or why it failed
void dm_app_label(ANativeActivity *act, char *out, int cap);   // the app's name as the launcher shows it (onCreate's thread)

// Android's file picker for the save manager (save_picker_android.c, java/org/nx2a/SavePicker.java)
#pragma once
#include <android/native_activity.h>

enum { DM_PICK_EXPORT = 1, DM_PICK_IMPORT = 2, DM_PICK_FOLDER = 3 };
enum { DM_PICK_DONE, DM_PICK_CANCELLED, DM_PICK_FAILED, DM_PICK_NONE, DM_PICK_NOT_ZIP, DM_PICK_FOUND };   // NONE: the device has no file picker (nothing was shown)
// Export: the player chooses a place, the file path is written there as name. Import: the player chooses a file, copied to path.
// Folder: the player chooses the sync folder (save_sync_android.c), this game's save in it is packed into path (FOUND; DONE: it has none); the answer's text is the folder's URI.
// Returns 0 when the picker was asked for: dm_save_picked follows on another thread; -1 when it cannot be
int dm_save_pick(ANativeActivity *act, int what, const char *path, const char *name);
void dm_save_picked(int what, int status, const char *text);   // front_android.c: the file's name, or why it failed
// The sync folder tree (its URI): <title ID>/ in it (and <title ID>.device/) with the save's own files; path: the same save as a .zip. Any thread; the caller waits for the place, which may be on a network
int dm_save_tree_pull(ANativeActivity *act, const char *tree, const char *path);                     // into path: 1, 0 none there, -1 failed, -2 no access, -3 a sync app is still writing it
int dm_save_tree_push(ANativeActivity *act, const char *tree, const char *path);                     // the folder becomes path's save: 0, -1, -2
void dm_save_tree_release(ANativeActivity *act, const char *tree);                                 // the grant to it is given back
void dm_app_label(ANativeActivity *act, char *out, int cap);   // the app's name as the launcher shows it (onCreate's thread)

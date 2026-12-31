// The sync folder (save_sync_android.c): a folder the player chose, which holds this game's save as loose files in <title ID>/, shared with other devices by a sync app
#pragma once
#include <android/native_activity.h>
#include <stdint.h>

enum { DM_SYNC_OK, DM_SYNC_FAILED, DM_SYNC_NO_ACCESS, DM_SYNC_DAMAGED, DM_SYNC_NEWER };   // what came of the last sync; NEWER: another device's save waits for the next start
void dm_sync_start(ANativeActivity *act);   // at the start, after dm_saves_start and before the host mounts the save
int dm_sync_on(void);
int dm_sync_state(void);
void dm_sync_label(char *out, int cap);     // the folder as the panel names it
void dm_sync_set(const char *uri);          // the player chose it and keeps this device's save, or nothing was there: the save is copied there
int dm_sync_use(const char *uri);           // the player chose it and its save, which lies in dm_saves_picked(): imported at the next start; 0, or -1
void dm_sync_drop(const char *uri);         // a folder chosen and then declined
void dm_sync_off(void);
void dm_sync_now(int wait);                 // the save to the folder when it changed; wait: until it is there, some seconds at most

// At the start: what the folder has (has, its fingerprint folder) against the app's save (own, 0: none) and what both were at the last sync (last, 0: never).
// The folder wins whenever it is not what the last sync left there: another device played. mine: the player chose this device's save (an import, Keep)
enum { DM_SYNC_SAME, DM_SYNC_PUSH, DM_SYNC_LOAD };
static inline int dm_sync_decide(int has, uint64_t folder, uint64_t own, uint64_t last, int mine) {
    return !has || (mine && folder != own) ? DM_SYNC_PUSH : folder == own ? DM_SYNC_SAME : folder == last ? DM_SYNC_PUSH : DM_SYNC_LOAD;
}

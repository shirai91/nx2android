// The save manager (saves_android.c): the game's save as a .zip out of the app, and a .zip (or a folder in the app's saves/) in at the next start
#pragma once
#include <stdint.h>
#include <time.h>

#define DM_SAVES_PICKED ".picked.zip"   // in saves/: the app's copy of the file the player picked, until it is imported
typedef struct { char name[128]; long files; long long bytes; time_t mtime; int device; } dm_save_entry;   // a .zip or a save folder
void dm_saves_paths(const char *files_root);   // saves/ under the files folder, $DM_SAVE (dm_saves_start calls it)
const char *dm_saves_dir(void);
void dm_saves_game_name(const char *label);    // the app's name, for the exports' names; before dm_saves_start
void dm_saves_new_name(const char *suffix, char *name, int cap);   // <Game>_<YYYY_MM_DD_HH_MM_SS><suffix>.zip
const char *dm_saves_short(const char *name);  // name without the game's in front
// at the start, before the host: a pending deletion (saves/delete.txt), import (saves/import.txt) and export (saves/export.txt). Returns 1 when the request asks the app to end
int dm_saves_start(const char *files_root);
// the committed save (and the device save) as the .zip path: 0, or -errno and why (-ENOENT: the game has not saved yet)
int dm_saves_export_to(const char *path, char *err, int ecap);
int dm_saves_export(const char *suffix, char *name, int cap, char *err, int ecap);   // the same into saves/ under a new name
// is path a .zip with a save: its files and bytes into s (not its name), other: another game's title ID when it is that game's; 0, or -errno and why
int dm_saves_check(const char *path, dm_save_entry *s, char other[17], char *err, int ecap);
int dm_saves_check_all(const char *path, dm_save_entry *s, char other[17], char *err, int ecap);   // the same, and every file of the save is read and its CRC checked
const char *dm_saves_picked(void);                // DM_SAVES_PICKED's path
int dm_saves_list(dm_save_entry *out, int max);   // the .zips and save folders in saves/, newest first
int dm_saves_request_import(const char *name);    // name is imported at the next start: 0, or -1 when the request cannot be written
// for the sync folder (save_sync_android.c)
int dm_saves_load(const char *name, const char *suffix, char *backup, int cap);   // name becomes the save now (at the start, before the host); the old one is kept as <Game>_<stamp><suffix>.zip
int dm_saves_fingerprint(const char *path, uint64_t *h);                          // of the save in a .zip: the same for the same files, whenever and wherever it was packed; never 0
int dm_saves_keep(const char *path, const char *suffix, char *name, int cap);     // the .zip path moves into saves/
void dm_saves_sync_name(char *name, int cap);                                     // <Game>_<title ID>.zip
enum { DM_SAVES_IMPORTED = 1, DM_SAVES_DELETED = 2 };
int dm_saves_applied(void);                                                       // what dm_saves_start did
int dm_saves_exist(void);                         // the game has saved
int dm_saves_request_delete(void);                // the save is deleted at the next start, after a backup in saves/

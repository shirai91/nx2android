// Android port: the sync folder. The player chooses a folder (save_picker_android.c); the game's save lies in it as <Game>_<title ID>.zip, the same .zip an export
// makes, so a sync app that watches the folder brings it to the other devices and any of them, or an emulator, can import it by hand too. One file, not the save's
// own files: a half transferred one is damaged and is left alone (every CRC is read), where a half transferred folder would load as a broken save.
//   At the start, before the host mounts the save, the folder's save is loaded when another device wrote it since the last sync (the save in the app is packed
//   first, saves/<Game>_<stamp>-before-sync.zip). While the game runs its save is copied there some seconds after a commit, when the player leaves, and at the end.
//   Played on two devices without a sync between: the folder's save wins at the next start, the other is that backup.
// saves/sync.txt keeps the folder (KEY=VALUE): uri; last, the fingerprint both had at the last sync; mine, this device's save is to replace the folder's whatever
// it is (the player said so; that one is kept as …-from-folder.zip); writing, the app is writing the file (a start that finds it damaged writes it again)
#include "save_sync_android.h"
#include "dm.h"
#include "save_picker_android.h"
#include "saves_android.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define QUIET_S 2    // one save in the game is a burst of commits
#define GAP_S 15     // a game that saves at every door is not copied each time

uint64_t dm_fs_commit_count(void);   // hle_fs.c: commits so far
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // orders the syncs; guards what follows
static ANativeActivity *g_act;
static char g_uri[1024]; static uint64_t g_last, g_pushed; static int g_mine, g_writing;
static _Atomic int g_on, g_state;
static pthread_mutex_t g_label_mu = PTHREAD_MUTEX_INITIALIZER; static char g_label[128];   // of its own: the menu draws it while a slow place holds g_mu

static void conf_path(char *p, int cap) { snprintf(p, (size_t)cap, "%s/sync.txt", dm_saves_dir()); }
static void label_set(void);
static void conf_save(void) {
    char p[700], tmp[710]; conf_path(p, sizeof p); snprintf(tmp, sizeof tmp, "%s.new", p); atomic_store(&g_on, g_uri[0] != 0); label_set();
    if (!g_uri[0]) { unlink(p); return; }
    FILE *f = fopen(tmp, "w"); int bad = !f || fprintf(f, "uri=%s\nlast=%016llx\nmine=%d\nwriting=%d\n", g_uri, (unsigned long long)g_last, g_mine, g_writing) < 0;
    if (f) bad |= fclose(f) != 0;
    if (bad || rename(tmp, p)) LOG("[RED] [saves] sync folder: cannot write %s", p);
}
static void conf_load(void) {
    char p[700], line[1100]; conf_path(p, sizeof p); FILE *f = fopen(p, "r"); if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "uri=", 4)) snprintf(g_uri, sizeof g_uri, "%s", line + 4);
        else if (!strncmp(line, "last=", 5)) g_last = strtoull(line + 5, NULL, 16);
        else if (!strncmp(line, "mine=", 5)) g_mine = atoi(line + 5);
        else if (!strncmp(line, "writing=", 8)) g_writing = atoi(line + 8);
    }
    fclose(f); atomic_store(&g_on, g_uri[0] != 0); label_set();
}
static int state(int st, const char *why) {   // -1 unless all is well; a failure is logged once
    static const char *const T[] = {"", "it could not be read or written", "the app has no access to it any more: choose it again", "its save is damaged or not fully transferred: it is left alone",
                                    "another device's save is there: it is loaded at the next start"};
    if (atomic_exchange(&g_state, st) != st && st) LOG("%s[saves] sync folder (%s): %s", st == DM_SYNC_NEWER ? "" : "[RED] ", why, T[st]);
    return st ? -1 : 0;
}
static int fetch(const char *path, uint64_t *h) {   // the folder's save into path: 1, 0 none there, -1 not reached, -2 no access, -3 damaged
    unlink(path); int r = dm_save_tree_pull(g_act, g_uri, path); if (r != 1) return r;
    dm_save_entry s; char other[17], err[300];
    if (dm_saves_check_all(path, &s, other, err, sizeof err) || other[0] || dm_saves_fingerprint(path, h)) return -3;
    return 1;
}
static int push(const char *why) {   // the app's save to the folder, unless another device's is there; g_mu held
    char out[700], in[700], name[128]; uint64_t h = 0, there = 0; snprintf(out, sizeof out, "%s/.sync-out.zip", dm_saves_dir()); snprintf(in, sizeof in, "%s/.sync-in.zip", dm_saves_dir());
    uint64_t commits = dm_fs_commit_count(); char err[600];
    if (!dm_saves_exist()) return 0;   // never nothing over the folder's save
    if (dm_saves_export_to(out, err, sizeof err) || dm_saves_fingerprint(out, &h)) { unlink(out); return state(DM_SYNC_FAILED, why); }
    int r = fetch(in, &there), bad = r == -3;
    if (bad && (g_writing || g_mine)) r = 0;   // this app's own unfinished file, or the player's choice
    if (r < 0) r = state(r == -3 ? DM_SYNC_DAMAGED : r == -2 ? DM_SYNC_NO_ACCESS : DM_SYNC_FAILED, why);
    else if (r == 1 && there != h && there != g_last && !g_mine) r = state(DM_SYNC_NEWER, why);
    else if (r == 1 && there == h) r = 0;
    else {
        if (r == 1 && there != g_last && !dm_saves_keep(in, "-from-folder", name, sizeof name)) LOG("[saves] sync folder: its save was kept as %s", name);
        g_writing = 1; conf_save();
        dm_saves_sync_name(name, sizeof name); r = dm_save_tree_push(g_act, g_uri, out, name);
        if (r) r = state(r == -2 ? DM_SYNC_NO_ACCESS : DM_SYNC_FAILED, why); else LOG("[saves] sync folder: the save was copied there (%s)", why);
    }
    if (!r) { g_last = h; g_mine = g_writing = 0; g_pushed = commits; conf_save(); state(DM_SYNC_OK, why); }
    unlink(out); unlink(in); return r;
}
static uint64_t g_first;
static void *watch_run(void *a) {   // the folder follows the game's saves: a player who swipes the app away gives no other sign
    uint64_t seen = *(uint64_t *)a, tried = seen; time_t last = 0;   // (the count at the start, not this thread's first look: a save made before that counts)
    for (;;) {
        sleep(QUIET_S); if (!atomic_load(&g_on)) continue;
        uint64_t c = dm_fs_commit_count(); struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
        if (c == seen && c != tried && t.tv_sec - last >= GAP_S) { tried = c; last = t.tv_sec; pthread_mutex_lock(&g_mu); if (g_uri[0] && c != g_pushed) push("the game saved"); pthread_mutex_unlock(&g_mu); }
        seen = c;
    }
    return NULL;
}
void dm_sync_start(ANativeActivity *act) {
    g_act = act; pthread_mutex_lock(&g_mu); conf_load(); g_first = g_pushed = dm_fs_commit_count();
    if (g_uri[0]) {
        char in[700], out[700], err[600], bk[128] = ""; uint64_t there = 0, own = 0; int applied = dm_saves_applied(); snprintf(in, sizeof in, "%s", dm_saves_picked());
        snprintf(out, sizeof out, "%s/.sync-out.zip", dm_saves_dir());
        if (applied & DM_SAVES_IMPORTED) g_mine = 1;
        int r = fetch(in, &there);
        if (dm_saves_exist() && !dm_saves_export_to(out, err, sizeof err)) dm_saves_fingerprint(out, &own);
        unlink(out);
        if (r == -3 && g_writing) push("the start");
        else if (r < 0) state(r == -3 ? DM_SYNC_DAMAGED : r == -2 ? DM_SYNC_NO_ACCESS : DM_SYNC_FAILED, "the start");
        else if (r == 1 && applied & DM_SAVES_DELETED && !(applied & DM_SAVES_IMPORTED)) { g_last = there; g_mine = 0; conf_save(); LOG("[saves] sync folder: the save was deleted: the folder's stays until the game saves again"); }
        else switch (dm_sync_decide(r, there, own, g_last, g_mine)) {
        case DM_SYNC_SAME: g_last = there; g_mine = g_writing = 0; conf_save(); LOG("[saves] sync folder: up to date"); break;
        case DM_SYNC_PUSH: push("the start"); break;
        default:
            if (dm_saves_load(DM_SAVES_PICKED, "-before-sync", bk, sizeof bk)) state(DM_SYNC_FAILED, "loading its save");
            else { g_last = there; g_mine = g_writing = 0; conf_save(); LOG("[saves] sync folder: its save was loaded%s%s", bk[0] ? "; this device's was kept as " : "", bk); }
        }
        unlink(in);
    }
    pthread_mutex_unlock(&g_mu);
    pthread_t t; if (pthread_create(&t, NULL, watch_run, &g_first)) LOG("[RED] [saves] sync folder: cannot watch the game's saves"); else pthread_detach(t);
}
int dm_sync_on(void) { return atomic_load(&g_on); }
int dm_sync_state(void) { return atomic_load(&g_state); }
static void label_set(void) {   // …/tree/primary%3ADownload%2Ftmp: Download/tmp; the storage's name when the folder is its top
    char s[1024]; int n = 0; const char *p = strstr(g_uri, "/tree/"); p = p ? p + 6 : g_uri;
    for (; *p && n < (int)sizeof s - 1; p++) {
        unsigned v; if (*p == '%' && p[1] && p[2] && sscanf(p + 1, "%2x", &v) == 1) { s[n++] = (char)v; p += 2; } else s[n++] = *p;
    }
    s[n] = 0;
    const char *c = strrchr(s, ':'), *b = c && c[1] ? c + 1 : s; size_t L = strlen(b);
    if (L > 38) { b += L - 35; while ((*b & 0xc0) == 0x80) b++; }   // (a long path keeps its end, and its letters their size)
    pthread_mutex_lock(&g_label_mu); snprintf(g_label, sizeof g_label, "%s%s", L > 38 ? "..." : "", b); pthread_mutex_unlock(&g_label_mu);
}
void dm_sync_label(char *out, int cap) { pthread_mutex_lock(&g_label_mu); snprintf(out, (size_t)cap, "%s", g_label); pthread_mutex_unlock(&g_label_mu); }
static void take(const char *uri) {   // g_mu held
    if (g_uri[0] && strcmp(g_uri, uri)) dm_save_tree_release(g_act, g_uri);
    snprintf(g_uri, sizeof g_uri, "%s", uri); g_last = 0; g_mine = g_uri[0] != 0; g_writing = 0; atomic_store(&g_state, DM_SYNC_OK); conf_save();
}
static _Atomic int g_busy;
static void *now_run(void *why) { pthread_mutex_lock(&g_mu); if (g_uri[0] && (g_mine || g_pushed != dm_fs_commit_count())) push(why); pthread_mutex_unlock(&g_mu); atomic_fetch_sub(&g_busy, 1); return NULL; }
void dm_sync_now(int wait) {
    if (!atomic_load(&g_on)) return;
    pthread_t t; atomic_fetch_add(&g_busy, 1);
    if (pthread_create(&t, NULL, now_run, wait ? "the game ended" : "the player left")) { atomic_fetch_sub(&g_busy, 1); LOG("[RED] [saves] sync folder: cannot start the copy"); return; }
    pthread_detach(t);
    for (int k = 0; wait && k < 80 && atomic_load(&g_busy); k++) usleep(50000);
}
void dm_sync_set(const char *uri) { pthread_mutex_lock(&g_mu); take(uri); pthread_mutex_unlock(&g_mu); dm_sync_now(0); }
int dm_sync_use(const char *uri) {
    if (dm_saves_request_import(DM_SAVES_PICKED)) return -1;
    pthread_mutex_lock(&g_mu); take(uri); g_mine = 0; g_pushed = dm_fs_commit_count(); conf_save(); pthread_mutex_unlock(&g_mu); return 0;
}
void dm_sync_drop(const char *uri) { pthread_mutex_lock(&g_mu); int same = !strcmp(uri, g_uri); pthread_mutex_unlock(&g_mu); if (!same) dm_save_tree_release(g_act, uri); }
void dm_sync_off(void) { pthread_mutex_lock(&g_mu); take(""); pthread_mutex_unlock(&g_mu); LOG("[saves] sync folder: off"); }

// Android port: the sync folder. The player chooses a folder (save_picker_android.c); the game's save lies in it as <title ID>/ with the save's
// own files (a device save as <title ID>.device/) and nothing else: the layout Switch emulators read their saves from, so with a sync app an emulator on a PC goes on
// where the player stopped here, and the other way round. Only this side of it (SavePicker.java) knows the loose files; here the folder's save is a .zip as an export
// makes, packed from it and written back to it. A half transferred folder cannot be told from a whole one, but for the files Syncthing and rclone name as unfinished:
// with one of these it is left alone. So a save that gives way is always kept as a .zip in the app, never in the folder.
//   At the start, before the host mounts the save, the folder's save is loaded when another device wrote it since the last sync (the save in the app is packed
//   first, saves/<Game>_<stamp>-before-sync.zip). While the game runs its save is copied there some seconds after a commit, when the player leaves, and at the end.
//   A folder that does not answer in REACH_S counts as not reached: the game starts with the app's save, and what arrives later is not used.
//   Played on two devices without a sync between: the folder's save wins at the next start, the other is that backup.
// saves/sync.txt keeps the folder (KEY=VALUE): uri; last, the fingerprint both had at the last sync; sent, that of the save the app last
// wrote or tried to write there (it may have arrived after the time was up); mine, this device's save is to replace the folder's whatever
// it is (the player said so; that one is kept as …-from-folder.zip); writing, the app is writing there (a save neither side knows is then taken
// for its own unfinished one: it is kept too, and written again)
#include "save_sync_android.h"
#include "dm.h"
#include "save_picker_android.h"
#include "saves_android.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define QUIET_S 2    // one save in the game is a burst of commits
#define GAP_S 15     // a game that saves at every door is not copied each time
#ifndef REACH_S
#define REACH_S 8    // the folder's provider (a network, a cloud app) may take this long; the start of the game and the menu wait for it
#endif

uint64_t dm_fs_commit_count(void);   // hle_fs.c: commits so far
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // orders the syncs; guards what follows
static ANativeActivity *g_act;
static char g_uri[1024]; static uint64_t g_last, g_sent, g_pushed; static int g_mine, g_writing;
static _Atomic int g_on, g_state;
static pthread_mutex_t g_label_mu = PTHREAD_MUTEX_INITIALIZER; static char g_label[128];   // of its own: the menu draws it while a slow place holds g_mu

static void conf_path(char *p, int cap) { snprintf(p, (size_t)cap, "%s/sync.txt", dm_saves_dir()); }
static void label_set(void);
static void conf_save(void) {
    char p[700], tmp[710]; conf_path(p, sizeof p); snprintf(tmp, sizeof tmp, "%s.new", p); atomic_store(&g_on, g_uri[0] != 0); label_set();
    if (!g_uri[0]) { unlink(p); return; }
    FILE *f = fopen(tmp, "w"); int bad = !f || fprintf(f, "uri=%s\nlast=%016llx\nsent=%016llx\nmine=%d\nwriting=%d\n", g_uri, (unsigned long long)g_last, (unsigned long long)g_sent, g_mine, g_writing) < 0;
    if (f) bad |= fclose(f) != 0;
    if (bad || rename(tmp, p)) LOG("[RED] [saves] sync folder: cannot write %s", p);
}
static void conf_load(void) {
    char p[700], line[1100]; conf_path(p, sizeof p); FILE *f = fopen(p, "r"); if (!f) return;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "uri=", 4)) snprintf(g_uri, sizeof g_uri, "%s", line + 4);
        else if (!strncmp(line, "last=", 5)) g_last = strtoull(line + 5, NULL, 16);
        else if (!strncmp(line, "sent=", 5)) g_sent = strtoull(line + 5, NULL, 16);
        else if (!strncmp(line, "mine=", 5)) g_mine = atoi(line + 5);
        else if (!strncmp(line, "writing=", 8)) g_writing = atoi(line + 8);
    }
    fclose(f); atomic_store(&g_on, g_uri[0] != 0); label_set();
}
static int state(int st, const char *why) {   // -1 unless all is well; a failure is logged once
    static const char *const T[] = {"", "it could not be read or written", "the app has no access to it any more: choose it again", "its save is damaged or still being transferred: it is left alone",
                                    "another device's save is there: it is loaded at the next start"};
    if (atomic_exchange(&g_state, st) != st && st) LOG("%s[saves] sync folder (%s): %s", st == DM_SYNC_NEWER ? "" : "[RED] ", why, T[st]);
    return st ? -1 : 0;
}
// The folder read or written on a thread of its own, because Android gives such a call no time limit. The request and its file belong to that thread once the time is up:
// a late copy is deleted, and until the thread has ended the folder counts as not reached (one stuck thread at most, and never two writers)
typedef struct { ANativeActivity *act; char uri[1024], path[700]; int push, r, done, late; } reach;
static pthread_mutex_t g_reach_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_reach_cv = PTHREAD_COND_INITIALIZER; static int g_stuck;
static void *reach_run(void *a) {
    reach *q = a; int r = q->push ? dm_save_tree_push(q->act, q->uri, q->path) : dm_save_tree_pull(q->act, q->uri, q->path);
    pthread_mutex_lock(&g_reach_mu); q->r = r; q->done = 1; int late = q->late; if (late) g_stuck = 0; pthread_cond_signal(&g_reach_cv); pthread_mutex_unlock(&g_reach_mu);
    if (late) { unlink(q->path); LOG("[saves] sync folder: it answered after the time was up"); free(q); }
    return NULL;
}
static int reach_folder(int push, const char *path) {   // g_mu held; path: written by a pull; read by a push, which takes it away
    reach *q = calloc(1, sizeof *q); if (!q) return -1;
    q->act = g_act; q->push = push; snprintf(q->uri, sizeof q->uri, "%s", g_uri); snprintf(q->path, sizeof q->path, "%s/.sync-%s.zip", dm_saves_dir(), push ? "write" : "read");
    pthread_mutex_lock(&g_reach_mu); int stuck = g_stuck; pthread_mutex_unlock(&g_reach_mu);
    if (stuck) { free(q); return -1; }
    unlink(q->path); if (push && rename(path, q->path)) { free(q); return -1; }
    pthread_t t; if (pthread_create(&t, NULL, reach_run, q)) { unlink(q->path); free(q); return -1; }
    pthread_detach(t); struct timeval now; gettimeofday(&now, NULL); struct timespec end = {now.tv_sec + REACH_S, now.tv_usec * 1000}; int r = -1;
    pthread_mutex_lock(&g_reach_mu); while (!q->done && !pthread_cond_timedwait(&g_reach_cv, &g_reach_mu, &end)) {}
    if (!q->done) q->late = g_stuck = 1;
    int late = q->late; pthread_mutex_unlock(&g_reach_mu);
    if (late) { LOG("[RED] [saves] sync folder: no answer in %d s", REACH_S); return -1; }
    r = q->r; if (!push && r == 1 && rename(q->path, path)) r = -1;
    unlink(q->path); free(q); return r;
}
static int known(uint64_t h) { return h == g_last || h == g_sent; }   // the save in the folder is this app's or was seen by it
static int fetch(const char *path, uint64_t *h) {   // the folder's save into path: 1, 0 none there, -1 not reached, -2 no access, -3 damaged or not all there yet
    unlink(path); int r = reach_folder(0, path); if (r != 1) return r;
    dm_save_entry s; char other[17], err[300];
    if (dm_saves_check_all(path, &s, other, err, sizeof err) || other[0] || dm_saves_fingerprint(path, h)) return -3;
    return 1;
}
static int push(const char *why) {   // the app's save to the folder, unless another device's is there; g_mu held
    char out[700], in[700], name[128]; uint64_t h = 0, there = 0; snprintf(out, sizeof out, "%s/.sync-out.zip", dm_saves_dir()); snprintf(in, sizeof in, "%s/.sync-in.zip", dm_saves_dir());
    uint64_t commits = dm_fs_commit_count(); char err[600];
    if (!dm_saves_exist()) return 0;   // never nothing over the folder's save
    if (dm_saves_export_to(out, err, sizeof err) || dm_saves_fingerprint(out, &h)) { unlink(out); return state(DM_SYNC_FAILED, why); }
    int r = fetch(in, &there);
    if (r < 0) r = state(r == -3 ? DM_SYNC_DAMAGED : r == -2 ? DM_SYNC_NO_ACCESS : DM_SYNC_FAILED, why);
    else if (r == 1 && there != h && !known(there) && !g_mine && !g_writing) r = state(DM_SYNC_NEWER, why);
    else if (r == 1 && there == h) r = 0;
    else {
        if (r == 1 && !known(there)) {   // the player chose this device's save, or it is this app's unfinished one: never over the other one without a copy of it
            if (dm_saves_keep(in, "-from-folder", name, sizeof name)) { LOG("[RED] [saves] sync folder: its save could not be kept and is not replaced"); unlink(out); unlink(in); return state(DM_SYNC_FAILED, why); }
            LOG("[saves] sync folder: its save was kept as %s", name);
        }
        g_writing = 1; g_sent = h; conf_save();
        r = reach_folder(1, out);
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
        if (applied & DM_SAVES_IMPORTED) { g_mine = 1; conf_save(); }
        int r = fetch(in, &there);
        if (dm_saves_exist() && !dm_saves_export_to(out, err, sizeof err)) dm_saves_fingerprint(out, &own);
        unlink(out);
        if (r < 0) state(r == -3 ? DM_SYNC_DAMAGED : r == -2 ? DM_SYNC_NO_ACCESS : DM_SYNC_FAILED, "the start");
        else if (r == 1 && applied & DM_SAVES_DELETED && !(applied & DM_SAVES_IMPORTED)) {
            char name[128];   // one this device never loaded is kept first, else the next save would go over the only copy of it
            if (!known(there) && dm_saves_keep(in, "-from-folder", name, sizeof name)) { LOG("[RED] [saves] sync folder: its save could not be kept"); state(DM_SYNC_FAILED, "the start"); }
            else {
                if (!known(there)) LOG("[saves] sync folder: its save was kept as %s", name);
                g_last = there; g_mine = g_writing = 0; conf_save(); LOG("[saves] sync folder: the save was deleted: the folder's stays until the game saves again");
            }
        }
        else switch (dm_sync_decide(r, there, own, r == 1 && known(there) ? there : g_last, g_mine || (g_writing && r == 1 && !known(there)))) {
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
    snprintf(g_uri, sizeof g_uri, "%s", uri); g_last = g_sent = 0; g_mine = g_uri[0] != 0; g_writing = 0; atomic_store(&g_state, DM_SYNC_OK); conf_save();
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

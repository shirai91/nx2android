// Android port: the save manager (the pause menu's Export save / Import save, and porter saves on the PC). The game's committed save ($DM_SAVE in internal
// storage, and <DM_SAVE>_device when the game mounts a device save too: hle_fs.c) goes out and comes in as one .zip:
//   <Game>_<YYYY_MM_DD_HH_MM_SS>.zip
//     <title ID>/          the save's files as they are: the layout Switch emulators export and import, so their zips import here and these there
//     <title ID>.device/   the device save, when the game has one
// The menu's export and import go through Android's file picker (save_picker_android.c), so the player chooses the place. The app's own files folder's saves/, which
// adb and porter reach without a permission (internal storage is out of adb's reach in a release build, which is not debuggable), holds the backups made before an
// import, porter's exports, and save folders of earlier versions or put there by hand (<name>/, <name>.device/), which import too.
// The files are copied byte for byte. A save made on a console belongs to that console's user, and a game that keeps its user's id inside its own files (Animal
// Crossing: New Horizons, issue #16) reads such a save as another user's: the host's one user (hle_account.c k_uid) is not mapped into it.
// An export packs the committed tree (never <DM_SAVE>.work: a transaction in flight is not a save) into a hidden .part file, renamed to its name once whole;
// a commit while it copies (dm_fs_commit_count moved) starts it again. An import is applied at the next start, before the host mounts anything
// (ANativeActivity_onCreate → dm_saves_start), so it never meets a commit: the menu or porter names the zip or folder in saves/import.txt and the app ends; at the start
// the current save is exported first (<Game>_<stamp>-before-import.zip), the new one is unpacked to <DM_SAVE>.import and swapped with the save in one step (renameat2
// RENAME_EXCHANGE), and the old tree is removed. The menu's Delete save works the same way (saves/delete.txt, <Game>_<stamp>-before-delete.zip). saves/export.txt asks for an export at the next start (porter saves export); "quit" in it ends the app after it, without
// starting the game. Each request's outcome is saves/result.txt (KEY=VALUE lines: request, the token the request carried; result, ok or error; name, backup or error)
#include "dm.h"
#include "saves_android.h"
#include "zip_android.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/clonefile.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

uint64_t dm_fs_commit_count(void);   // hle_fs.c: commits so far
static char g_dir[600], g_save[600], g_dev[620];   // saves/, the save, the device save
static char g_name[64] = "Save";                   // the game's name in a zip's name

static int is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }
static int has_entries(const char *p) {
    DIR *d = opendir(p); struct dirent *e; int n = 0; if (!d) return 0;
    while (!n && (e = readdir(d))) n = strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    closedir(d); return n;
}
static void rm_tree(const char *p) {
    struct stat st; if (lstat(p, &st)) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p); struct dirent *e;
        while (d && (e = readdir(d))) { if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue; char c[1200]; snprintf(c, sizeof c, "%s/%s", p, e->d_name); rm_tree(c); }
        if (d) closedir(d);
        rmdir(p);
    } else unlink(p);
}
static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY | O_CLOEXEC); if (in < 0) return -errno;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0660);   // (EEXIST: two names that differ only by case, on the case-insensitive external storage)
    if (out < 0) { int e = errno; close(in); return -e; }
    char buf[1 << 16]; ssize_t n; int r = 0;
    while (!r && (n = read(in, buf, sizeof buf)) > 0) for (ssize_t o = 0; o < n && !r;) { ssize_t w = write(out, buf + o, (size_t)(n - o)); if (w < 0) r = -errno; else o += w; }
    if (!r && n < 0) r = -errno;
    if (!r && fsync(out)) r = -errno;
    close(in); if (close(out) && !r) r = -errno;
    return r;
}
// src's tree into dst (made here: it must not exist); *files and *bytes add up what was copied; the first failure's -errno, its path in err
static int copy_tree(const char *src, const char *dst, long *files, long long *bytes, char *err, int ecap) {
    if (mkdir(dst, 0770) && errno != EEXIST) { int e = errno; snprintf(err, (size_t)ecap, "%s", dst); return -e; }
    DIR *d = opendir(src); if (!d) { int e = errno; snprintf(err, (size_t)ecap, "%s", src); return -e; }
    struct dirent *e; int r = 0;
    while (!r && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char a[1200], b[1200]; struct stat st; snprintf(a, sizeof a, "%s/%s", src, e->d_name); snprintf(b, sizeof b, "%s/%s", dst, e->d_name);
        if (lstat(a, &st)) { r = -errno; snprintf(err, (size_t)ecap, "%s", a); }
        else if (S_ISDIR(st.st_mode)) r = copy_tree(a, b, files, bytes, err, ecap);
        else if (S_ISREG(st.st_mode)) { if ((r = copy_file(a, b))) snprintf(err, (size_t)ecap, "%s", b); else { ++*files; *bytes += st.st_size; } }
    }
    closedir(d); return r;
}
static void tree_size(const char *p, long *files, long long *bytes) {
    DIR *d = opendir(p); struct dirent *e; if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[1200]; struct stat st; snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        if (lstat(c, &st)) continue;
        if (S_ISDIR(st.st_mode)) tree_size(c, files, bytes); else if (S_ISREG(st.st_mode)) { ++*files; *bytes += st.st_size; }
    }
    closedir(d);
}
static int swap_in(const char *neu, const char *dst) {   // neu takes dst's place in one step; the old tree goes
    if (!is_dir(dst)) return rename(neu, dst) ? -errno : 0;
    if (renamex_np(neu, dst, RENAME_SWAP)) return -errno;   // (three plain renames on a kernel before 4.14: darwin_compat.c dm_swap_plain)
    rm_tree(neu); return 0;
}
static void result(const char *req, const char *fmt, ...) {   // saves/result.txt: this request's outcome (also the log's)
    char body[700]; va_list ap; va_start(ap, fmt); vsnprintf(body, sizeof body, fmt, ap); va_end(ap);
    char p[640], tmp[650]; snprintf(p, sizeof p, "%s/result.txt", g_dir); snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = req ? fopen(tmp, "w") : NULL; if (f) { fprintf(f, "request=%s\n%s\n", req, body); fclose(f); rename(tmp, p); }
    for (char *s = body; *s; s++) if (*s == '\n') *s = ' ';
    LOG("%s[saves] %s", strstr(body, "result=error") ? "[RED] " : "", body);
}

void dm_saves_paths(const char *files_root) {
    snprintf(g_dir, sizeof g_dir, "%s/saves", files_root); mkdir(g_dir, 0770);
    const char *s = getenv("DM_SAVE"); snprintf(g_save, sizeof g_save, "%s", s ? s : "");
    size_t L = strlen(g_save); while (L > 1 && g_save[L - 1] == '/') g_save[--L] = 0;   // as hle_fs.c strips it before appending _device
    snprintf(g_dev, sizeof g_dev, "%s_device", g_save);
}
const char *dm_saves_dir(void) { return g_dir; }

void dm_saves_game_name(const char *label) {   // the app's name with '_' for blanks and for what a file name cannot hold on some file system
    size_t n = 0; int gap = 0;
    for (const unsigned char *p = (const unsigned char *)label; *p;) {
        size_t k = *p < 0x80 ? 1 : *p >= 0xf0 ? 4 : *p >= 0xe0 ? 3 : 2;   // a character is kept whole
        for (size_t i = 1; i < k; i++) if ((p[i] & 0xc0) != 0x80) k = i;
        if (*p <= ' ' || *p == 0x7f || strchr("\\/:*?\"<>|_", *p)) { gap = n > 0; p += k; continue; }
        if (n + gap + k >= sizeof g_name - 3) break;
        if (gap) g_name[n++] = '_';
        gap = 0; memcpy(g_name + n, p, k); n += k; p += k;
    }
    if (n) g_name[n] = 0;
}
const char *dm_saves_short(const char *name) {   // name without the game's own name in front, for the menu's list
    size_t n = strlen(g_name); return !strncmp(name, g_name, n) && name[n] == '_' && name[n + 1] ? name + n + 1 : name;
}
static int zip_tree(dm_zipw *w, const char *src, const char *name, long *files, long long *bytes, char *err, int ecap) {   // src's tree as name/…
    char a[1200], b[600]; struct dirent *e; int r;
    if (snprintf(b, sizeof b, "%s/", name) >= (int)sizeof b) return -ENAMETOOLONG;
    if ((r = dm_zipw_add(w, b, NULL))) { snprintf(err, (size_t)ecap, "%s", name); return r; }
    DIR *d = opendir(src); if (!d) { r = -errno; snprintf(err, (size_t)ecap, "%s", src); return r; }
    while (!r && (e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st; snprintf(a, sizeof a, "%s/%s", src, e->d_name);
        if (snprintf(b, sizeof b, "%s/%s", name, e->d_name) >= (int)sizeof b) r = -ENAMETOOLONG;
        else if (lstat(a, &st)) r = -errno;
        else if (S_ISDIR(st.st_mode)) { r = zip_tree(w, a, b, files, bytes, err, ecap); if (r) break; }
        else if (S_ISREG(st.st_mode) && !(r = dm_zipw_add(w, b, a))) { ++*files; *bytes += st.st_size; }
        if (r) snprintf(err, (size_t)ecap, "%s", a);
    }
    closedir(d); return r;
}
int dm_saves_export_to(const char *path, char *err, int ecap) {
    err[0] = 0;
    if (!g_save[0]) { snprintf(err, (size_t)ecap, "DM_SAVE is not set"); return -EINVAL; }
    int dev = is_dir(g_dev) && has_entries(g_dev);
    if (!has_entries(g_save) && !dev) { snprintf(err, (size_t)ecap, "the game has not saved yet"); return -ENOENT; }
    char id[24], idd[32]; snprintf(id, sizeof id, "%016llX", (unsigned long long)DM_GAME_PROGRAM_ID); snprintf(idd, sizeof idd, "%s.device", id);
    long files = 0; long long bytes = 0; int r = -EAGAIN;
    for (int attempt = 0; attempt < 3 && r == -EAGAIN; attempt++) {   // a commit swaps the tree being copied: copy it again
        uint64_t c0 = dm_fs_commit_count(); files = 0; bytes = 0; err[0] = 0; dm_zipw w;
        if ((r = dm_zipw_open(&w, path))) { snprintf(err, (size_t)ecap, "%s", path); break; }
        if (has_entries(g_save)) r = zip_tree(&w, g_save, id, &files, &bytes, err, ecap);
        if (!r && dev) r = zip_tree(&w, g_dev, idd, &files, &bytes, err, ecap);
        int c = dm_zipw_close(&w, !r); if (!r && (r = c)) snprintf(err, (size_t)ecap, "%s", path);
        if (dm_fs_commit_count() != c0) r = -EAGAIN;
    }
    if (r) { unlink(path);
        if (r == -EAGAIN) snprintf(err, (size_t)ecap, "the game kept saving while it was copied");
        else { char e2[400]; snprintf(e2, sizeof e2, "%s (%s)", err, strerror(-r)); snprintf(err, (size_t)ecap, "%s", e2); }
        LOG("[RED] [saves] export failed: %s", err); return r; }
    LOG("[saves] packed the save: %ld files, %lld bytes%s", files, bytes, dev ? " (with the device save)" : "");
    return 0;
}
void dm_saves_new_name(const char *suffix, char *name, int cap) {
    char stamp[64]; time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); strftime(stamp, sizeof stamp, "%Y_%m_%d_%H_%M_%S", &tm);
    snprintf(name, (size_t)cap, "%s_%s%s.zip", g_name, stamp, suffix);
}
int dm_saves_export(const char *suffix, char *name, int cap, char *err, int ecap) {
    char fin[760], part[770], more[48]; struct stat st; dm_saves_new_name(suffix, name, cap);
    for (int k = 2; snprintf(fin, sizeof fin, "%s/%s", g_dir, name), !stat(fin, &st) && k < 100; k++) { snprintf(more, sizeof more, "%s-%d", suffix, k); dm_saves_new_name(more, name, cap); }
    mkdir(g_dir, 0770); snprintf(part, sizeof part, "%s/.%s.part", g_dir, name);
    int r = dm_saves_export_to(part, err, ecap); if (r) return r;
    if (rename(part, fin)) { r = -errno; snprintf(err, (size_t)ecap, "%s (%s)", fin, strerror(-r)); unlink(part); LOG("[RED] [saves] export failed: %s", err); return r; }
    LOG("[saves] exported the save to %s", fin);
    return 0;
}

// ---- a zip to import: which of its entries are this game's save ----
static int id_part(const char *p, size_t n) { if (n != 16 && !(n == 23 && !strncmp(p + 16, ".device", 7))) return 0; for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)p[i])) return 0; return 1; }   // a title ID's folder
static int junk(const char *name) {   // what archivers and save tools add
    if (!strncmp(name, "__MACOSX/", 9)) return 1;
    const char *b = strrchr(name, '/'); b = b ? b + 1 : name; return !strcmp(b, ".DS_Store") || !strcmp(b, "Thumbs.db") || !strcmp(b, "desktop.ini") || !strcmp(b, ".nx_save_meta.bin");
}
typedef struct { char root[600], dev[620], other[17]; } zip_pick;   // the save's and the device save's folder in the zip ("" root: the zip itself), another game's title ID
// The folder named by this game's title ID, wherever it is in the zip (an emulator's export, one of its user folders packed whole); else the only one of another title ID
// (another region's release: the caller tells the player); else the one folder that holds everything, unless the game's save has a folder of that name; else the zip itself
static int zip_choose(const dm_zip *z, zip_pick *k, char *err, int ecap) {
    char own[24], first[600] = "", top[600] = ""; int mine = 0, others = 0, loose = 0; memset(k, 0, sizeof *k);
    snprintf(own, sizeof own, "%016llX", (unsigned long long)DM_GAME_PROGRAM_ID);
    for (int i = 0; i < z->n; i++) {
        const char *s = z->e[i].name; if (junk(s)) continue;
        for (const char *p = s, *q; (q = strchr(p, '/')); p = q + 1) {
            if (!id_part(p, (size_t)(q - p))) continue;
            char at[600]; snprintf(at, sizeof at, "%.*s", (int)(p - s) + 16, s); int is = !strncasecmp(p, own, 16);
            if (is) { if (mine && strcmp(k->root, at)) { snprintf(err, (size_t)ecap, "it holds several saves of this game"); return -EINVAL; } mine = 1; snprintf(k->root, sizeof k->root, "%s", at); }
            else if (!others || strcmp(first, at)) { others++; snprintf(first, sizeof first, "%s", at); }
            break;
        }
        const char *q = strchr(s, '/'); size_t n = q ? (size_t)(q - s) : 0;
        if (n > 7 && !strncmp(s + n - 7, ".device", 7)) n -= 7;
        if (!n || (top[0] && (strlen(top) != n || strncmp(top, s, n)))) loose = 1; else snprintf(top, sizeof top, "%.*s", (int)n, s);
    }
    if (!mine && others > 1) { snprintf(err, (size_t)ecap, "it holds saves of other games only"); return -EINVAL; }
    if (!mine && others) { snprintf(k->root, sizeof k->root, "%s", first); snprintf(k->other, sizeof k->other, "%s", first + strlen(first) - 16); }
    if (!mine && !others && !loose) { char p[1300]; snprintf(p, sizeof p, "%s/%s", g_save, top); if (!is_dir(p)) snprintf(k->root, sizeof k->root, "%s", top); }
    if (k->root[0]) snprintf(k->dev, sizeof k->dev, "%s.device/", k->root), strcat(k->root, "/");
    return 0;
}
static const char *zip_rel(const zip_pick *k, const char *name, int *dev) {   // name's path in the save or the device save, NULL: neither's
    if (junk(name)) return NULL;
    size_t r = strlen(k->root), d = strlen(k->dev); *dev = 0;
    if (d && !strncmp(name, k->dev, d)) { *dev = 1; return name + d; }
    return strncmp(name, k->root, r) ? NULL : name + r;
}
int dm_saves_check(const char *path, dm_save_entry *s, char other[17], char *err, int ecap) {
    dm_zip z; zip_pick k; int r = dm_zip_open(&z, path), dev; other[0] = 0; s->files = 0; s->bytes = 0; s->device = 0;
    if (r) { snprintf(err, (size_t)ecap, "%s", r == -EBADMSG ? "it is damaged or no .zip" : r == -ENOTSUP ? "it is encrypted or an unusual .zip" : strerror(-r)); return r; }
    if (!(r = zip_choose(&z, &k, err, ecap))) {
        snprintf(other, 17, "%s", k.other);
        for (int i = 0; i < z.n; i++) { const char *p = zip_rel(&k, z.e[i].name, &dev); if (!p || !*p || p[strlen(p) - 1] == '/') continue; s->files++; s->bytes += z.e[i].size; s->device |= dev; }
        if (!s->files) { snprintf(err, (size_t)ecap, "there is no save in it"); r = -ENOENT; }
    }
    dm_zip_close(&z); return r;
}
int dm_saves_check_all(const char *path, dm_save_entry *s, char other[17], char *err, int ecap) {
    dm_zip z; zip_pick k; int dev, r = dm_saves_check(path, s, other, err, ecap); if (r) return r;
    if (!(r = dm_zip_open(&z, path))) {
        r = zip_choose(&z, &k, err, ecap);
        for (int i = 0; i < z.n && !r; i++) { const char *p = zip_rel(&k, z.e[i].name, &dev); if (p && *p && p[strlen(p) - 1] != '/') r = dm_zip_extract(&z, i, NULL); }
        dm_zip_close(&z);
    }
    if (r) snprintf(err, (size_t)ecap, "%s", r == -EBADMSG ? "it is damaged" : strerror(-r));
    return r;
}
static int make_parents(char *p, size_t from) {   // the folders of p after its first from characters
    for (char *q = p + from; (q = strchr(q, '/')); q++) { *q = 0; int bad = mkdir(p, 0770) && errno != EEXIST; int e = errno; *q = '/'; if (bad) return -e; }
    return 0;
}
static int unzip_save(const char *path, char to[2][640], long *files, long long *bytes, char *err, int ecap) {   // the zip's save into to[0], its device save into to[1]; made only when it has one
    dm_zip z; zip_pick k; dm_save_entry s; char other[17]; int dev, r = dm_saves_check(path, &s, other, err, ecap); if (r) return r;
    if ((r = dm_zip_open(&z, path))) { snprintf(err, (size_t)ecap, "%s", path); return r; }
    r = zip_choose(&z, &k, err, ecap);
    for (int i = 0; i < z.n && !r; i++) {
        const char *p = zip_rel(&k, z.e[i].name, &dev); if (!p || !*p) continue;
        char dst[1300]; snprintf(dst, sizeof dst, "%s/%s", to[dev], p);
        if (!(r = make_parents(dst, strlen(to[dev]))) && dst[strlen(dst) - 1] != '/' && !(r = dm_zip_extract(&z, i, dst))) { ++*files; *bytes += z.e[i].size; }
        if (r) snprintf(err, (size_t)ecap, "%s%s", z.e[i].name, r == -EBADMSG ? " is damaged in the .zip" : "");
    }
    dm_zip_close(&z); return r;
}

static int by_newest(const void *a, const void *b) {
    const dm_save_entry *x = a, *y = b;
    return x->mtime != y->mtime ? (x->mtime < y->mtime ? 1 : -1) : strcmp(y->name, x->name);
}
int dm_saves_list(dm_save_entry *out, int max) {
    DIR *d = opendir(g_dir); struct dirent *e; int n = 0, all = 0, cap = 0; dm_save_entry *v = NULL; if (!d) return 0;
    while ((e = readdir(d))) {   // all of them, by time first: with many backups the newest is not among the folder's first
        size_t L = strlen(e->d_name);
        if (e->d_name[0] == '.' || L >= sizeof v->name || (L > 7 && !strcmp(e->d_name + L - 7, ".device"))) continue;   // hidden (.part), and device saves go with theirs
        char p[1200]; struct stat st; snprintf(p, sizeof p, "%s/%s", g_dir, e->d_name);
        if (stat(p, &st) || (!S_ISDIR(st.st_mode) && !(S_ISREG(st.st_mode) && L > 4 && !strcasecmp(e->d_name + L - 4, ".zip")))) continue;
        if (all == cap) { dm_save_entry *g = realloc(v, (size_t)(cap = cap ? 2 * cap : 64) * sizeof *g); if (!g) break; v = g; }
        dm_save_entry *s = &v[all++]; memset(s, 0, sizeof *s); memcpy(s->name, e->d_name, L + 1); s->mtime = st.st_mtime;
    }
    closedir(d);
    if (all) qsort(v, (size_t)all, sizeof *v, by_newest);
    for (int i = 0; i < all && n < max; i++) {   // then what is in them, until the list is full
        dm_save_entry *s = &out[n]; char p[1200], dp[1220]; snprintf(p, sizeof p, "%s/%s", g_dir, v[i].name); *s = v[i];
        if (!is_dir(p)) { char other[17], err[200]; if (!dm_saves_check(p, s, other, err, sizeof err)) { snprintf(s->name, sizeof s->name, "%s", v[i].name); s->mtime = v[i].mtime; n++; } continue; }
        tree_size(p, &s->files, &s->bytes);
        snprintf(dp, sizeof dp, "%s.device", p); if ((s->device = is_dir(dp))) tree_size(dp, &s->files, &s->bytes);
        n++;
    }
    free(v); return n;
}

static int write_request(const char *file, const char *line) {
    char p[640], tmp[650]; snprintf(p, sizeof p, "%s/%s", g_dir, file); snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w"); if (!f) { LOG("[RED] [saves] cannot write %s (errno %d)", tmp, errno); return -1; }
    int bad = fprintf(f, "%s\nrequest=menu\n", line) < 0; bad |= fclose(f) != 0;
    if (bad || rename(tmp, p)) { LOG("[RED] [saves] cannot write %s (errno %d)", p, errno); return -1; }
    return 0;
}
int dm_saves_request_import(const char *name) { if (write_request("import.txt", name)) return -1; LOG("[saves] %s will be imported at the next start", name); return 0; }
int dm_saves_request_delete(void) { if (write_request("delete.txt", "delete")) return -1; LOG("[saves] the save will be deleted at the next start"); return 0; }
int dm_saves_exist(void) { return has_entries(g_save) || (is_dir(g_dev) && has_entries(g_dev)); }

static int delete_apply(const char *req) {
    char err[600] = "", bk[128]; int r = dm_saves_export("-before-delete", bk, sizeof bk, err, sizeof err);   // so a deletion can be taken back
    if (r) { result(req, "result=error\nerror=%s: nothing was deleted", r == -ENOENT ? err : "the save could not be backed up first"); return -1; }
    const char *dir[2] = {g_save, g_dev}; char tmp[640];
    for (int k = 0; k < 2; k++) {   // an empty folder takes the save's place in one step, as an import does
        if (!is_dir(dir[k])) continue;
        snprintf(tmp, sizeof tmp, "%s.import", dir[k]); rm_tree(tmp);
        if (mkdir(tmp, 0770) || (r = swap_in(tmp, dir[k]))) { result(req, "result=error\nerror=emptying %s failed (%s)", dir[k], strerror(r ? -r : errno)); return -1; }
    }
    result(req, "result=ok\ndeleted=1\nbackup=%s", bk);
    return 0;
}
const char *dm_saves_picked(void) { static char p[640]; snprintf(p, sizeof p, "%s/%s", g_dir, DM_SAVES_PICKED); return p; }
// name (in saves/) becomes the save; the one it replaces is packed first (its name ends with suffix; bk). req NULL: no request, only the log hears of it
static int import_apply(const char *name, const char *req, const char *suffix, char *bk, int bcap) {
    char src[700], srcd[720], err[600] = ""; bk[0] = 0; snprintf(src, sizeof src, "%s/%s", g_dir, name); snprintf(srcd, sizeof srcd, "%s.device", src);
    struct stat st; size_t L = strlen(name); int zip = L > 4 && !strcasecmp(name + L - 4, ".zip") && !stat(src, &st) && S_ISREG(st.st_mode);
    if (!name[0] || strchr(name, '/') || (name[0] == '.' && strcmp(name, DM_SAVES_PICKED)) || (!zip && !is_dir(src))) { result(req, "result=error\nerror=no save %s in %s", name, g_dir); return -1; }
    if (!zip && !has_entries(src) && !is_dir(srcd)) { result(req, "result=error\nerror=%s is empty", name); return -1; }
    dm_save_entry s; char other[17] = "";
    if (zip && dm_saves_check(src, &s, other, err, sizeof err)) { result(req, "result=error\nerror=%s: %s; the save is unchanged", name, err); return -1; }
    int r = dm_saves_export(suffix, bk, bcap, err, sizeof err);   // the current save first, so an import can be taken back
    if (r && r != -ENOENT) { result(req, "result=error\nerror=the current save could not be backed up first (%s): nothing was imported", err); return -1; }
    if (r) bk[0] = 0;
    const char *from[2] = {src, srcd}, *to[2] = {g_save, g_dev}; char tmp[2][640]; long files = 0; long long bytes = 0; r = 0;
    for (int k = 0; k < 2; k++) { snprintf(tmp[k], sizeof tmp[k], "%s.import", to[k]); rm_tree(tmp[k]); }
    if (zip) r = unzip_save(src, tmp, &files, &bytes, err, sizeof err);   // both copies first, then both swaps
    else for (int k = 0; k < 2 && !r; k++) if (!k || is_dir(srcd)) r = copy_tree(from[k], tmp[k], &files, &bytes, err, sizeof err);   // no device save in it: the game's own stays
    if (r) { rm_tree(tmp[0]); rm_tree(tmp[1]); result(req, "result=error\nerror=copying %s failed: %s (%s); the save is unchanged", name, err, strerror(-r)); return -1; }
    for (int k = 0; k < 2; k++) if (is_dir(tmp[k]) && (r = swap_in(tmp[k], to[k]))) {
        result(req, "result=error\nerror=swapping in %s failed (%s)%s", to[k], strerror(-r), k ? "; the save itself was imported" : ": the save is unchanged"); return -1; }
    result(req, "result=ok\nname=%s\nbackup=%s\nfiles=%ld\nbytes=%lld%s%s", name, bk, files, bytes, other[0] ? "\nother=" : "", other);
    return 0;
}
int dm_saves_load(const char *name, const char *suffix, char *backup, int cap) { return import_apply(name, NULL, suffix, backup, cap); }
int dm_saves_fingerprint(const char *path, uint64_t *h) {   // over the save's names, sizes and CRCs, in any order; never 0
    dm_zip z; zip_pick k; char err[300]; int dev, r = dm_zip_open(&z, path); if (r) return r;
    uint64_t sum = 0; r = zip_choose(&z, &k, err, sizeof err);
    for (int i = 0; i < z.n && !r; i++) {
        const char *p = zip_rel(&k, z.e[i].name, &dev); if (!p || !*p || p[strlen(p) - 1] == '/') continue;
        uint64_t x = 0xcbf29ce484222325ull ^ (uint64_t)dev; for (; *p; p++) x = (x ^ (unsigned char)*p) * 0x100000001b3ull;
        x = (x ^ z.e[i].crc) * 0x100000001b3ull; x = (x ^ z.e[i].size) * 0x100000001b3ull; sum += x ^ x >> 29;
    }
    dm_zip_close(&z); *h = sum ? sum : 1; return r;
}
int dm_saves_keep(const char *path, const char *suffix, char *name, int cap) {   // path moves into saves/ as a backup
    char to[760]; dm_saves_new_name(suffix, name, cap); snprintf(to, sizeof to, "%s/%s", g_dir, name); return rename(path, to) ? -errno : 0;
}
static int g_applied;
int dm_saves_applied(void) { return g_applied; }
static int read_request(const char *file, char *first, int fcap, char *req, int rcap, int *quit) {   // saves/<file>: its first line, its request= token; removed
    char p[640], line[256]; snprintf(p, sizeof p, "%s/%s", g_dir, file);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    first[0] = 0; snprintf(req, (size_t)rcap, "-"); *quit = 0;
    for (int i = 0; fgets(line, sizeof line, f); i++) {
        char *e = line + strlen(line); while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (!strncmp(line, "request=", 8)) snprintf(req, (size_t)rcap, "%s", line + 8);
        else if (!strcmp(line, "quit")) *quit = 1;
        else if (!first[0]) snprintf(first, (size_t)fcap, "%s", line);
    }
    fclose(f); unlink(p); return 1;
}
int dm_saves_start(const char *files_root) {
    dm_saves_paths(files_root);
    char name[256], req[96]; int quit = 0, q;
    if (read_request("delete.txt", name, sizeof name, req, sizeof req, &q)) { quit |= q; if (!delete_apply(req)) g_applied |= DM_SAVES_DELETED; }
    if (read_request("import.txt", name, sizeof name, req, sizeof req, &q)) { quit |= q; char bk[128]; if (!import_apply(name, req, "-before-import", bk, sizeof bk)) g_applied |= DM_SAVES_IMPORTED; }
    unlink(dm_saves_picked());   // the file picker's copy: imported now, or left by a start that ended first
    if (read_request("export.txt", name, sizeof name, req, sizeof req, &q)) {
        quit |= q; char out[128], err[600]; int r = dm_saves_export("", out, sizeof out, err, sizeof err);
        if (r) result(req, "result=error\nerror=%s", err); else result(req, "result=ok\nname=%s", out);
    }
    return quit;
}

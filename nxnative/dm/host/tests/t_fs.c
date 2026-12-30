// Save write and save transaction unit test (takes seconds): includes hle_fs.c directly and calls its static implementation; pwrite is replaced by a scriptable fake.
// All expected values are hand-written from the semantics, not computed by calling the implementation under test:
//   (1) pwrite returns 0 (can happen when the disk is full) -> WriteFile returns failure after one call (it used to loop forever here);
//   (2) pwrite writes in pieces (3 bytes first, then the rest) -> success and the file content is complete;
//   (3) transaction: the failure in (1) causes this transaction's Commit to be rejected and the working directory to return to the committed version; the next transaction writes in the working directory, the committed directory is still the old version before Commit and the new version after Commit;
//   (4) DM_TEST_FS_FAIL=write:N:errno makes only the Nth save write fail, with writes before and after proceeding normally; that transaction's Commit is rejected, the committed version is unchanged, and the front end receives one notification;
//      the next transaction commits normally, and the final save = the content of the next transaction;
//   (5) remounting discards uncommitted content.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
static ssize_t fake_pwrite(int fd, const void *buf, size_t n, off_t off);
#define pwrite fake_pwrite
#include "../hle_fs.c"
#undef pwrite
ssize_t pwrite(int, const void *, size_t, off_t);

struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { return 0; }   // stubs for log timestamps and the read path (not used by the write path)
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
extern int g_nfail, g_lasterr;                                        // front-end notification count (the strong implementation in t_fs_stub.c replaces the weak one in hle_fs.c)
static int g_mode, g_calls;                   // 0 write normally; 1 always return 0; 2 write only 3 bytes the first time
static ssize_t fake_pwrite(int fd, const void *buf, size_t n, off_t off) {
    g_calls++;
    if (g_mode == 1) { if (g_calls > 1000) { printf("  ✗ pwrite retried over 1000 times after returning 0 (endless loop)\n"); exit(1); } return 0; }
    if (g_mode == 2 && g_calls == 1 && n > 3) n = 3;
    return pwrite(fd, buf, n, off);
}
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  ✗ "); } else printf("  ✓ "); printf(__VA_ARGS__); printf("\n"); } while (0)
static void put(const char *p, const char *s) { FILE *f = fopen(p, "w"); fputs(s, f); fclose(f); }
static int same(const char *p, const char *s) {
    char b[64] = {0}; FILE *f = fopen(p, "r"); if (!f) return 0; size_t k = fread(b, 1, sizeof b - 1, f); fclose(f);
    return k == strlen(s) && !memcmp(b, s, k);
}
static Result write_save(const char *path, const char *s) {           // open -> set size -> write -> close
    uint64_t h; Result r = h_fs_OpenFile(&h, path, MODE_WRITE); if (r) return r;
    h_fs_SetFileSize(h, (int64_t)strlen(s));
    r = h_fs_WriteFile(h, 0, s, strlen(s), NULL); h_fs_CloseFile(h); return r;
}
static int read_fs(const char *path, char *out, size_t n) { uint64_t h; size_t got = 0; if (h_fs_OpenFile(&h, path, MODE_READ)) return 0; Result r = h_fs_ReadFile(&got, h, 0, out, n - 1); h_fs_CloseFile(h); out[got] = 0; return !r; }

int main(void) {
    char root[1024], save[1100], work[1200], p[1200];
    const char *sp = getenv("TMPDIR"); snprintf(root, sizeof root, "%s/t_fs.XXXXXX", sp ? sp : "/private/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }
    char rom[1100], overlay[1100], rdata[1200], odata[1200], fn[1300], got[64];
    snprintf(rom, sizeof rom, "%s/rom", root); snprintf(overlay, sizeof overlay, "%s/overlay", root); snprintf(rdata, sizeof rdata, "%s/data", rom); snprintf(odata, sizeof odata, "%s/data", overlay);
    mkdir(rom, 0755); mkdir(overlay, 0755); mkdir(rdata, 0755); mkdir(odata, 0755);
    snprintf(fn, sizeof fn, "%s/same", rdata); put(fn, "base"); snprintf(fn, sizeof fn, "%s/same", odata); put(fn, "overlay"); snprintf(fn, sizeof fn, "%s/base", rdata); put(fn, "only-base"); snprintf(fn, sizeof fn, "%s/over", odata); put(fn, "only-overlay");
    enum { MANY = 5000 }; for (int i = 0; i < MANY; i++) { snprintf(fn, sizeof fn, "%s/n%04d", rdata, i); put(fn, "x"); }   // (before the mount: the RomFS is indexed at its first use)
    // a directory the installer split: files in .dm-split-NN, a subdirectory of the game's own beside them
    char sdata[1200]; snprintf(sdata, sizeof sdata, "%s/big", rom); mkdir(sdata, 0755); snprintf(fn, sizeof fn, "%s/sub", sdata); mkdir(fn, 0755); snprintf(fn, sizeof fn, "%s/sub/in", sdata); put(fn, "in-sub"); snprintf(fn, sizeof fn, "%s/own", sdata); put(fn, "own");
    enum { SPLIT = 300 }; for (int i = 0; i < SPLIT; i++) { snprintf(fn, sizeof fn, "%s/.dm-split-%02x", sdata, i % 7); mkdir(fn, 0755); snprintf(fn, sizeof fn, "%s/.dm-split-%02x/s%04d", sdata, i % 7, i); put(fn, "split"); }
    snprintf(fn, sizeof fn, "%s/s0011", sdata); put(fn, "old"); snprintf(fn, sizeof fn, "%s/.dm-split-00/s0012", sdata); put(fn, "old");   // an install that stopped: a name in the folder too, one in two subdirectories
    snprintf(fn, sizeof fn, "%s/big", overlay); mkdir(fn, 0755); snprintf(fn, sizeof fn, "%s/big/s0007", overlay); put(fn, "modded");
    snprintf(sdata, sizeof sdata, "%s/shut", rom); mkdir(sdata, 0755); snprintf(fn, sizeof fn, "%s/.dm-split-00", sdata); mkdir(fn, 0755);
      snprintf(fn, sizeof fn, "%s/.dm-split-03", sdata); mkdir(fn, 0755); snprintf(fn, sizeof fn, "%s/.dm-split-03/voice.bnk", sdata); put(fn, "found"); snprintf(fn, sizeof fn, "%s/whole", sdata); put(fn, "whole");
    setenv("DM_ROMFS", rom, 1); setenv("DM_ROMFS_OVERLAY", overlay, 1); CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "mount RomFS with two layers (base + overlay)");
    CHECK(read_fs("rom:/data/same", got, sizeof got) && !strcmp(got, "overlay"), "the overlay file wins"); CHECK(read_fs("rom:/data/base", got, sizeof got) && !strcmp(got, "only-base"), "falls back to the base when the overlay lacks the file");
    uint64_t rh; CHECK(h_fs_OpenFile(&rh, "rom:/data/same", MODE_WRITE) == RES_FAIL, "the two-layer mount refuses writes");
    // a directory listing under an overlay (a mod) has every file of the game's own RomFS, however many, and a file both have once
    { uint64_t dh; int64_t cnt = 0, got_n = 0, k = 0; int same_n = 0, base_n = 0, over_n = 0, many = 0; static DirectoryEntry de[64];
      CHECK(h_fs_OpenDirectory(&dh, "rom:/data", DIRMODE_FILE) == RES_OK && h_fs_DirCount(&cnt, dh) == RES_OK, "list a directory of two layers");
      while (h_fs_ReadDirectory(&k, de, dh, 64) == RES_OK && k) for (int64_t i = 0; i < k; i++) { got_n++; same_n += !strcmp(de[i].name, "same") && de[i].size == 7; base_n += !strcmp(de[i].name, "base"); over_n += !strcmp(de[i].name, "over"); many += de[i].name[0] == 'n' && de[i].size == 1; }
      h_fs_CloseDirectory(dh);
      CHECK(cnt == MANY + 3 && got_n == cnt && many == MANY && same_n == 1 && base_n == 1 && over_n == 1, "every name once (%lld counted, %lld read, %d of %d), the overlay's file with its own size", (long long)cnt, (long long)got_n, many, MANY); }
    CHECK(mount("plain", rom, 1) == RES_OK, "mount the same RomFS without an overlay");
    for (int o = 0; o < 2; o++) { const char *mn = o ? "rom" : "plain"; char gp[64]; uint64_t dh; int64_t cnt = 0, k = 0; int files = 0, dirs = 0, leak = 0, sizes = 0; int32_t ty = -1; static DirectoryEntry de[7];
      snprintf(gp, sizeof gp, "%s:/big/s0299", mn); CHECK(read_fs(gp, got, sizeof got) && !strcmp(got, "split"), "%s: a split directory's file opens by the game's path", mn);
      CHECK(h_fs_GetEntryType(&ty, gp) == RES_OK && ty == ENT_FILE, "%s: and is a file", mn);
      snprintf(gp, sizeof gp, "%s:/big/s0007", mn); CHECK(read_fs(gp, got, sizeof got) && !strcmp(got, o ? "modded" : "split"), "%s: %s", mn, o ? "a mod's file wins over a split one" : "the game's own file without the mod");
      snprintf(gp, sizeof gp, "%s:/big/sub/in", mn); CHECK(read_fs(gp, got, sizeof got) && !strcmp(got, "in-sub"), "%s: its own subdirectory is unchanged", mn);
      for (int i = 11; i < 13; i++) { snprintf(gp, sizeof gp, "%s:/big/s%04d", mn, i); CHECK(read_fs(gp, got, sizeof got) && !strcmp(got, "split"), "%s: the newer copy of a name in two places", mn); }
      snprintf(gp, sizeof gp, "%s:/big/s9999", mn); CHECK(h_fs_GetEntryType(&ty, gp) == RES_PATH_NOT_FOUND, "%s: a missing name is not found", mn);
      snprintf(gp, sizeof gp, "%s:/big/.dm-split-00", mn); CHECK(h_fs_GetEntryType(&ty, gp) == RES_PATH_NOT_FOUND, "%s: the split directories are not the game's", mn);
      snprintf(gp, sizeof gp, "%s:/big", mn); CHECK(h_fs_OpenDirectory(&dh, gp, DIRMODE_FILE | DIRMODE_DIR) == RES_OK && h_fs_DirCount(&cnt, dh) == RES_OK, "%s: list it", mn);
      while (h_fs_ReadDirectory(&k, de, dh, 7) == RES_OK && k) for (int64_t i = 0; i < k; i++) { leak += strstr(de[i].name, "dm-split") || strchr(de[i].name, '/'); if (de[i].type == ENT_DIR) dirs++; else { files++; sizes += de[i].name[0] == 's' && de[i].size == 5; } }
      h_fs_CloseDirectory(dh);
      CHECK(cnt == SPLIT + 2 && files == SPLIT + 1 && dirs == 1 && !leak && sizes == SPLIT - o, "%s: every file once, the split directories hidden (%lld counted, %d files, %d directories)", mn, (long long)cnt, files, dirs); }
    // a split directory that cannot be listed: found by the installer's hash of the name (porter/datapack.py split_path, 8 subdirectories)
    if (geteuid()) {
      snprintf(sdata, sizeof sdata, "%s/shut", rom);
      chmod(sdata, 0311);
      CHECK(read_fs("plain:/shut/voice.bnk", got, sizeof got) && !strcmp(got, "found"), "a split file in a directory that cannot be listed"); CHECK(read_fs("plain:/shut/whole", got, sizeof got) && !strcmp(got, "whole"), "and an unsplit one");
      CHECK(!read_fs("plain:/shut/none", got, sizeof got), "and a missing one is not found"); chmod(sdata, 0755); }
    g_nmnt = 0;
    snprintf(save, sizeof save, "%s/save", root); snprintf(work, sizeof work, "%s.work", save);
    mkdir(save, 0755); snprintf(p, sizeof p, "%s/a", save); put(p, "old");
    setenv("DM_SAVE", save, 1); setenv("DM_TEST_FS_FAIL", "write:5:28", 1);   // the 5th save write fails, errno 28 = ENOSPC
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "mount the save");

    // Save write count: (1)=1st (2)=2nd (3)=3rd (4)=4th/5th/6th/7th (5)=8th
    printf("① pwrite returns 0\n");
    g_mode = 1; g_calls = 0;
    CHECK(write_save("save:/a", "xyz") == RES_FAIL, "WriteFile returns failure 0x2A2");
    CHECK(g_calls == 1, "pwrite called only once (actually %d times; it used to retry forever)", g_calls);

    printf("② pwrite writes in pieces\n");
    g_mode = 2; g_calls = 0;
    CHECK(write_save("save:/a", "abcdefg") == RES_OK, "WriteFile succeeds");
    CHECK(g_calls == 2, "pwrite called twice (3 bytes + 4 bytes; actually %d)", g_calls);
    snprintf(p, sizeof p, "%s/a", work); CHECK(same(p, "abcdefg"), "the work directory holds the complete abcdefg");
    g_mode = 0;

    printf("③ transaction\n");
    CHECK(h_fs_Commit("save") == RES_FAIL && g_nfail == 1 && g_lasterr == ENOSPC, "the Commit of the transaction holding ①② is refused, front end notified once errno=ENOSPC (actually %d times errno=%d)", g_nfail, g_lasterr);
    snprintf(p, sizeof p, "%s/a", work); CHECK(same(p, "old"), "work directory discarded, back to the committed version old");
    CHECK(write_save("save:/a", "new") == RES_OK, "next transaction: write new");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "old"), "before Commit the committed directory is still old");
    CHECK(h_fs_Commit("save") == RES_OK, "Commit");
    CHECK(same(p, "new"), "after Commit the committed directory is new");
    snprintf(p, sizeof p, "%s.new", save); CHECK(access(p, F_OK) != 0, "the swapped-out old version is deleted (no .new left)");

    printf("④ DM_TEST_FS_FAIL=write:5:28\n");
    CHECK(write_save("save:/b", "4") == RES_PATH_NOT_FOUND, "(b does not exist: open fails, not counted as a write)");
    h_fs_CreateFile("save:/b", 0);
    CHECK(write_save("save:/b", "4") == RES_OK, "4th write succeeds");
    errno = 0; CHECK(write_save("save:/b", "5") == RES_FAIL && errno == 28, "5th write fails errno=28 (actually errno=%d)", errno);
    CHECK(write_save("save:/b", "6") == RES_OK, "6th write succeeds");
    CHECK(h_fs_Commit("save") == RES_FAIL && g_nfail == 2 && g_lasterr == 28, "that transaction's Commit is refused, front end notified errno=28 (%d times in total)", g_nfail);
    snprintf(p, sizeof p, "%s/b", save); CHECK(access(p, F_OK) != 0, "committed directory unchanged (no b)");
    snprintf(p, sizeof p, "%s/b", work); CHECK(access(p, F_OK) != 0, "work directory discarded (no b)");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "new"), "committed directory a is still new");
    h_fs_CreateFile("save:/b", 0);
    CHECK(write_save("save:/b", "7") == RES_OK && h_fs_Commit("save") == RES_OK, "next transaction: write b=7, Commit succeeds");
    snprintf(p, sizeof p, "%s/b", save); CHECK(same(p, "7"), "final committed b = 7 (the next transaction's content)");
    CHECK(g_nfail == 2, "a successful transaction sends no notification (still %d times in total)", g_nfail);

    printf("⑤ remounting discards uncommitted content\n");
    CHECK(write_save("save:/a", "v9") == RES_OK, "write a=v9 without committing");
    g_nmnt = 0;                                                        // simulate a process restart: clear the mount table
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "remount");
    snprintf(p, sizeof p, "%s/a", work); CHECK(same(p, "new"), "work directory a is back to the committed version new");
    snprintf(p, sizeof p, "%s/b", work); CHECK(same(p, "7"), "work directory b = the committed 7");

    printf("⑥ failed writes are handled without exiting (DM_TEST_FS_FAILAT)\n");
    unsetenv("DM_TEST_FS_FAIL");
    // 6a Recloning after a refused commit fails: do not exit, the work directory is untouched and the committed version unchanged; the next commit is refused again and the reclone succeeds; the transaction after that commits normally
    setenv("DM_TEST_FS_FAILAT", "reclone:1", 1);
    CHECK(write_save("save:/a", "bad") == RES_OK, "write a=bad");
    save_poison(ENOSPC); int nf0 = g_nfail;   // a save write of this transaction failed
    CHECK(h_fs_Commit("save") == RES_FAIL && g_nfail == nf0 + 1, "this transaction is refused (injected reclone failure), the process is still alive, front end notified once");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "new"), "committed directory a is still new");
    snprintf(p, sizeof p, "%s/a", work); CHECK(same(p, "bad"), "work directory not deleted (a is still bad)");
    CHECK(h_fs_Commit("save") == RES_FAIL && g_nfail == nf0 + 2, "still tainted: the next commit is refused too");
    snprintf(p, sizeof p, "%s/a", work); CHECK(same(p, "new"), "this time the reclone works: work directory a is back to new");
    snprintf(p, sizeof p, "%s.re", work); CHECK(access(p, F_OK) != 0, "no .re left");
    CHECK(write_save("save:/a", "good") == RES_OK && h_fs_Commit("save") == RES_OK, "next transaction writes a=good, commit succeeds");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "good"), "committed a = good");
    // 6b Writing the guest name after a rename fails and the rollback fails too: do not exit; the file is in a transactional save, so this transaction's commit is refused and the committed version is unchanged; after recloning everything works
    setenv("DM_TEST_FS_FAILAT", "guestname:1,renameback:1", 1);
    h_fs_CreateFile("save:/c", 0); CHECK(write_save("save:/c", "c") == RES_OK, "write c");
    CHECK(h_fs_RenameFile("save:/c", "save:/d") != RES_OK, "rename c → d returns failure (both steps injected to fail), the process is still alive");
    nf0 = g_nfail; CHECK(h_fs_Commit("save") == RES_FAIL && g_nfail == nf0 + 1, "this transaction's commit is refused");
    snprintf(p, sizeof p, "%s/c", save); CHECK(access(p, F_OK) != 0, "committed directory has no c");
    snprintf(p, sizeof p, "%s/d", save); CHECK(access(p, F_OK) != 0, "committed directory has no d");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "good"), "committed a is still good");
    CHECK(write_save("save:/a", "ok2") == RES_OK && h_fs_Commit("save") == RES_OK, "the next transaction commits as usual");
    // 6c Cloning the work directory at mount fails: do not exit; mount the committed directory read-only instead. Reads work, writes fail, commits are no-ops, the committed version is unchanged, and the front end is notified once; the next normal mount works as before
    setenv("DM_TEST_FS_FAILAT", "mountclone:1", 1); g_nmnt = 0; nf0 = g_nfail;
    snprintf(p, sizeof p, "rm -rf '%s'", work); system(p);
    CHECK(h_fs_MountSave("save", NULL) == RES_OK && g_nfail == nf0 + 1, "mount returns success, front end notified once (actually %d times)", g_nfail - nf0);
    CHECK(read_fs("save:/a", got, sizeof got) && !strcmp(got, "ok2"), "the read-only mount reads the committed a=ok2 (read %s)", got);
    CHECK(write_save("save:/a", "zzz") != RES_OK, "writes fail");
    CHECK(h_fs_Commit("save") == RES_OK, "commit is a no-op");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "ok2"), "committed a is still ok2");
    unsetenv("DM_TEST_FS_FAILAT"); g_nmnt = 0;
    CHECK(h_fs_MountSave("save", NULL) == RES_OK && write_save("save:/a", "ok3") == RES_OK && h_fs_Commit("save") == RES_OK, "remount without injection: transactional as usual, writing a=ok3 and committing succeed");
    snprintf(p, sizeof p, "%s/a", save); CHECK(same(p, "ok3"), "committed a = ok3");


    char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); system(cmd);
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}

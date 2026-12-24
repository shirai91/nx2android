// Exercise the same guest entry points as a game, including mount aliases and mod directories.
#include <assert.h>
#include "hle_fs.c"
struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { return 0; }
double dm_log_elapsed(void) { return 0; }
void dm_guest_write_prepare(void *p, size_t n) { (void)p; (void)n; }

static void *reader(void *arg) {
    uint64_t h = *(uint64_t *)arg;
    for (int i = 0; i < 1000; ++i) {
        char b[4]; size_t got;
        assert(!h_fs_ReadFile(&got, h, i % 3, b, 2));
        assert(got == 2 && !memcmp(b, &"base"[i % 3], 2));
    }
    return NULL;
}

int main(int argc, char **argv) {
    assert(argc == 4);
    setenv("DM_ROMFS", argv[1], 1);
    setenv("DM_ROMFS_IMAGE", argv[2], 1);
    setenv("DM_ROMFS_OVERLAY", argv[3], 1);
    assert(!h_fs_MountRom1("rom"));
    assert(!h_fs_MountRom1("alias"));
    int32_t type;
    assert(!h_fs_GetEntryType(&type, "rom:/") && type == ENT_DIR);
    assert(!h_fs_GetEntryType(&type, "rom:/D/../D/a") && type == ENT_FILE);
    assert(h_fs_GetEntryType(&type, "rom:/../D/a") == RES_PATH_NOT_FOUND);
    assert(h_fs_GetEntryType(&type, "rom:/D/A") == RES_PATH_NOT_FOUND);
    uint64_t h, second; int64_t n; size_t got; char b[16] = {0};
    assert(h_fs_OpenFile(&h, "rom:/D", MODE_READ) == RES_PATH_NOT_FOUND);
    assert(h_fs_OpenFile(&h, "rom:/D/a", MODE_WRITE) == RES_FAIL);
    assert(h_fs_CreateFile("rom:/D/a", 2) == RES_PATH_EXISTS);
    assert(!h_fs_OpenFile(&h, "alias:/D//./a", MODE_READ));
    assert(!h_fs_GetFileSize(&n, h) && n == 4);
    assert(h_fs_GetFileOpenMode(h) == MODE_READ);
    assert(!h_fs_ReadFile(&got, h, 1, b, sizeof b) && got == 3 && !memcmp(b,"ase",3) && !b[3]);
    assert(!h_fs_ReadFile(&got, h, INT64_MAX, b, 1) && got == 0);
    assert(h_fs_ReadFile(&got, h, -1, b, 1) == RES_FAIL);
    assert(h_fs_ReadFileExact(h, 3, b, 2) == RES_FAIL);
    assert(h_fs_WriteFile(h, 0, "x", 1, NULL) != RES_OK && h_fs_SetFileSize(h, 0) != RES_OK);
    pthread_t t; assert(!pthread_create(&t, NULL, reader, &h)); reader(&h); pthread_join(t, NULL);
    assert(!h_fs_OpenFile(&second, "rom:/D/b", MODE_READ));
    assert(!h_fs_ReadFileExact(second, 0, b, 3) && !memcmp(b, "mod", 3));
    h_fs_CloseFile(second); h_fs_CloseFile(h);
    assert(!h_fs_OpenFile(&h, "rom:/empty", MODE_READ));
    assert(!h_fs_ReadFile(&got, h, 0, b, sizeof b) && !got); h_fs_CloseFile(h);
    assert(!h_fs_OpenDirectory(&h, "rom:/D", DIRMODE_FILE));
    DirectoryEntry entries[3]; int64_t count;
    assert(!h_fs_DirCount(&count, h) && count == 3);
    assert(!h_fs_ReadDirectory(&n, entries, h, 1) && n == 1);
    assert(!h_fs_DirCount(&count, h) && count == 3);
    assert(!h_fs_ReadDirectory(&n, entries+1, h, 2) && n == 2);
    unsigned mask = 0;
    for (int i=0; i<3; ++i) {
        assert(entries[i].type == ENT_FILE);
        if (!strcmp(entries[i].name,"a") && entries[i].size == 4) mask |= 1;
        if (!strcmp(entries[i].name,"b") && entries[i].size == 3) mask |= 2;
        if (!strcmp(entries[i].name,"c") && entries[i].size == 5) mask |= 4;
    }
    assert(mask == 7);
    assert(!h_fs_ReadDirectory(&n, entries, h, 3) && !n);
    h_fs_CloseDirectory(h);
    assert(!h_fs_OpenDirectory(&h, "rom:/D", DIRMODE_DIR));
    assert(!h_fs_DirCount(&count, h) && count == 1);
    assert(!h_fs_ReadDirectory(&n, entries, h, 3) && n == 1 && !strcmp(entries[0].name, "child"));
    h_fs_CloseDirectory(h);
    assert(!h_fs_OpenDirectory(&h, "rom:/D/child", DIRMODE_FILE));
    assert(!h_fs_DirCount(&count, h) && !count); h_fs_CloseDirectory(h);
    return 0;
}

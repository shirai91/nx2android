// Android port: clonefile = a recursive copy (no copy-on-write clones on ext4 / f2fs; save directories are small), renamex_np(RENAME_SWAP) =
// renameat2(RENAME_EXCHANGE), which swaps two directory entries atomically as APFS does (three plain renames on a kernel before 4.14: darwin_compat.c dm_swap_plain)
#pragma once
#include <stdint.h>
#define CLONE_NOFOLLOW 0x1
#define RENAME_SWAP 0x2
#define RENAME_EXCL 0x4
int clonefile(const char *src, const char *dst, uint32_t flags);
int renamex_np(const char *from, const char *to, unsigned flags);
int dm_swap_plain(void);                                              // 1: swaps are three plain renames through "<to>.swp"
int dm_swap_recover(const char *dir);   // puts right what a cut plain swap of dir left; → 1 the old version was put back, -1 it could not

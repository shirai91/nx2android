// Zip files for the save manager (saves_android.c): written so every unzip tool reads them (sizes in the local headers, deflate, UTF-8 names), read through the
// central directory with every entry's CRC checked. No zip64 (4 GB, 65,535 entries) and no encryption: a save has neither
#pragma once
#include <stdint.h>
#include <stdio.h>

typedef struct { char name[512]; uint16_t method, flags; uint32_t crc, csize, size, off; } dm_zip_entry;   // a folder's name ends with '/'
typedef struct { FILE *f; dm_zip_entry *e; int n; } dm_zip;
// each returns 0 or -errno (-EBADMSG: damaged or no zip, -ENOTSUP: a kind this reader does not take)
int dm_zip_open(dm_zip *z, const char *path);   // reads the list of entries; a name that points outside the archive is refused
void dm_zip_close(dm_zip *z);
int dm_zip_extract(dm_zip *z, int i, const char *dst);   // entry i into the new file dst, its size and CRC checked; dst NULL: only the check

typedef struct { FILE *f; uint8_t *dir; size_t ndir, cap; int n; } dm_zipw;
int dm_zipw_open(dm_zipw *w, const char *path);
int dm_zipw_add(dm_zipw *w, const char *name, const char *src);   // the file src as name; src NULL: a folder (name ends with '/')
int dm_zipw_close(dm_zipw *w, int ok);   // the central directory, fsync; ok 0: only closes the file

// NXRF v1 (porter/romfs_image.py). One immutable index per process, one pread range per file.
// Android arm64 and the Darwin host are little-endian. Read the index into private memory so
// removing a card or truncating an image cannot fault the game on an index access.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct { char magic[4]; uint32_t version, count, strings; uint64_t data, end; } nxrf_header;
typedef struct { uint32_t name, file; uint64_t start, size; } nxrf_entry; // byte range or range of direct children
typedef struct { int fd; nxrf_entry *entries; const char *names; } nxrf_image;
_Static_assert(sizeof(nxrf_header) == 32 && sizeof(nxrf_entry) == 24, "NXRF layout");

static int nxrf_read(int fd, void *buf, size_t len, off_t pos) {
    while (len) {
        ssize_t n = pread(fd, buf, len, pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        buf = (char *)buf + n; pos += n; len -= n;
    }
    return 1;
}

// Entries are breadth-first. Check that children partition all non-root entries once, names
// are strictly sorted within each parent, and payloads are contiguous and inside the file.
static int nxrf_validate(const nxrf_header *h, const nxrf_entry *a, const char *s) {
    uint64_t next = 1, pos = h->data, name = 0;
    if (a[0].file || s[0]) return 0;
    for (uint32_t i = 0; i < h->count; ++i) {
        const nxrf_entry *e = a + i;
        if (name >= h->strings || e->name != name || e->file > 1) return 0;
        const char *p = s + name, *end = memchr(p, 0, h->strings - name);
        if (!end || end - p > 0x300 || (i && !*p) || strchr(p, '/') || !strcmp(p, ".") || !strcmp(p, "..")) return 0;
        name += end - p + 1;
        if (e->file) {
            if (e->start != pos || e->size > h->end - pos) return 0;
            pos += e->size;
        } else {
            if (e->start != next || next <= i || e->size > h->count - next) return 0;
            next += e->size;
        }
    }
    if (next != h->count || name != h->strings || pos != h->end) return 0;
    for (uint32_t i = 0; i < h->count; ++i) if (!a[i].file) {
        const nxrf_entry *dir = a + a[i].start;
        for (uint64_t j = 1; j < a[i].size; ++j)
            if (strcmp(s + dir[j-1].name, s + dir[j].name) >= 0) return 0;
    }
    return 1;
}

static int nxrf_load(nxrf_image *im, const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    nxrf_header h; struct stat st; nxrf_entry *a = NULL;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !nxrf_read(fd, &h, sizeof h, 0) ||
        memcmp(h.magic, "NXRF", 4) || h.version != 1 || !h.count || !h.strings ||
        h.data != sizeof h + (uint64_t)h.count * sizeof *a + h.strings ||
        h.data > (256u << 20) || h.end != (uint64_t)st.st_size || h.end < h.data) goto bad;
    a = malloc(h.data - sizeof h);
    if (!a || !nxrf_read(fd, a, h.data - sizeof h, sizeof h) ||
        !nxrf_validate(&h, a, (const char *)(a + h.count))) goto bad;
    *im = (nxrf_image){fd, a, (const char *)(a + h.count)};
    return 1;
bad:
    free(a); close(fd); errno = EINVAL; return 0;
}

static const nxrf_entry *nxrf_find(const nxrf_image *im, const char *path) {
    const nxrf_entry *e = im->entries;
    while (*path) {
        if (*path == '/') { ++path; continue; }
        if (e->file) return NULL;
        size_t len = strcspn(path, "/");
        uint32_t lo = e->start, hi = lo + e->size;
        e = NULL;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            const nxrf_entry *x = im->entries + mid;
            const char *name = im->names + x->name;
            int cmp = strncmp(path, name, len);
            if (!cmp && name[len]) cmp = -1;
            if (!cmp) { e = x; break; }
            if (cmp < 0) hi = mid; else lo = mid + 1;
        }
        if (!e) return NULL;
        path += len;
    }
    return e;
}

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
#define XXH_INLINE_ALL
#include "../third_party/xxhash/xxhash.h"
#undef XXH_INLINE_ALL

typedef struct { char magic[4]; uint32_t version, count, strings; uint64_t data, end; } nxrf_header;
typedef struct { uint32_t name, parent_kind; uint64_t start, size; } nxrf_entry; // byte range or range of direct children
typedef struct { uint32_t node, fingerprint; } nxrf_slot;
static inline int nxrf_file(const nxrf_entry *e) { return e->parent_kind & 1; }
static inline uint32_t nxrf_parent(const nxrf_entry *e) { return e->parent_kind >> 1; }
typedef struct {
    int fd;
    nxrf_entry *entries;
    const char *names;
    uint32_t count, mask;
    const nxrf_slot *slots;
} nxrf_image;
_Static_assert(sizeof(nxrf_slot) == 8, "NXRF hash slot");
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
    if (a[0].parent_kind || s[0]) return 0;
    for (uint32_t i = 0; i < h->count; ++i) {
        const nxrf_entry *e = a + i;
        if (name >= h->strings || e->name != name) return 0;
        const char *p = s + name, *end = memchr(p, 0, h->strings - name);
        if (!end || end - p > 0x300 || (i && !*p) || strchr(p, '/') || !strcmp(p, ".") || !strcmp(p, "..")) return 0;
        name += end - p + 1;
        if (nxrf_file(e)) {
            if (e->start != pos || e->size > h->end - pos) return 0;
            pos += e->size;
        } else {
            if (e->start != next || next <= i || e->size > h->count - next) return 0;
            next += e->size;
        }
    }
    if (next != h->count || name != h->strings || pos != h->end) return 0;
    for (uint32_t i = 0; i < h->count; ++i) if (!nxrf_file(&a[i])) {
        const nxrf_entry *dir = a + a[i].start;
        for (uint64_t j = 0; j < a[i].size; ++j) {
            if (nxrf_parent(&dir[j]) != i) return 0;
            if (j && strcmp(s + dir[j-1].name, s + dir[j].name) >= 0) return 0;
        }
    }
    return 1;
}

static int nxrf_load(nxrf_image *im, const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    nxrf_header h; struct stat st; nxrf_entry *a = NULL;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !nxrf_read(fd, &h, sizeof h, 0) ||
        memcmp(h.magic, "NXRF", 4) || h.version != 1 || !h.count || !h.strings ||
        h.data > (256u << 20) || h.count > h.data / sizeof *a ||
        h.end != (uint64_t)st.st_size || h.end < h.data) goto bad;
    // Same power-of-two sizing as porter/romfs_image.py. The count bound above
    // also bounds all capacity arithmetic before the first allocation.
    uint32_t cap = 1;
    while (2 * cap < 3 * (h.count - 1)) cap *= 2;
    if (h.data != sizeof h + h.count * sizeof *a + cap * sizeof(nxrf_slot) + h.strings + sizeof(uint64_t)) goto bad;
    size_t bytes = h.data - sizeof h;
    a = malloc(bytes);
    if (!a || !nxrf_read(fd, a, bytes, sizeof h)) goto bad;
    const nxrf_slot *slots = (const nxrf_slot *)(a + h.count);
    const char *names = (const char *)(slots + cap);
    uint64_t checksum;
    memcpy(&checksum, names + h.strings, sizeof checksum);
    if (checksum != XXH3_64bits(a, bytes - sizeof checksum) || !nxrf_validate(&h, a, names)) goto bad;
    *im = (nxrf_image){fd, a, names, h.count, cap - 1, slots};
    return 1;
bad:
    free(a); close(fd); errno = EINVAL; return 0;
}

static const nxrf_entry *nxrf_find_tree(const nxrf_image *im, const char *path) {
    const nxrf_entry *e = im->entries;
    while (*path) {
        if (*path == '/') { ++path; continue; }
        if (nxrf_file(e)) return NULL;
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

// Compare the complete path backwards without allocating a path buffer. In particular,
// a matching fingerprint and basename are insufficient when two directories share a name.
static int nxrf_matches(const nxrf_image *im, uint32_t node, const char *path, size_t len) {
    while (node) {
        const char *name = im->names + im->entries[node].name;
        size_t n = strlen(name);
        if (n > len || memcmp(path + len - n, name, n)) return 0;
        len -= n;
        node = nxrf_parent(&im->entries[node]);
        if (node && (!len || path[--len] != '/')) return 0;
    }
    return len == 0;
}

// host_path_ex supplies a normalized path with at most one leading slash.
static const nxrf_entry *nxrf_find(const nxrf_image *im, const char *path) {
    if (*path == '/') ++path;
    if (!*path) return im->entries;
    size_t len = strlen(path);
    uint64_t hash = XXH3_64bits(path, len);
    uint32_t at = (uint32_t)hash & im->mask;
    // Bound probes even for a deliberately clustered table. No candidate can select an
    // unrelated file: both the node ID and the full original path must match.
    for (unsigned i = 0; i < 128; ++i, at = (at + 1) & im->mask) {
        nxrf_slot s = im->slots[at];
        if (!s.node) return NULL;
        if (s.node >= im->count) break;
        if (s.fingerprint == (uint32_t)(hash >> 32) && nxrf_matches(im, s.node, path, len))
            return im->entries + s.node;
    }
    return nxrf_find_tree(im, path);
}

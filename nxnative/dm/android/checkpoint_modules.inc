// Included in the Android module loader. Only opted-in launches reserve an
// arena and keep a baseline. Keep newly relocated host imports on restore by
// saving only words the guest changed after relocation.
#include "checkpoint_modules.h"
#include "checkpoint_io.h"
#include <limits.h>

enum { CHECKPOINT_FPS_BYTES = 0x40 };

typedef struct {
    char magic[8];
    uint64_t program, base, size;
    uint32_t count, page;
} modules_header;
typedef struct {
    char name[16], build[40];
    uint64_t base, data, length;
    uint32_t image_crc, reserved;
} module_identity;

#ifdef DM_CHECKPOINT_HEAP_CTORS
static const struct checkpoint_heap_ctor {
    const char *build;
    size_t offset;
    uint32_t instruction;
} heap_ctors[] = {DM_CHECKPOINT_HEAP_CTORS}, *checkpoint_ctor;
int dm_checkpoint_native_heap;
#endif

static modules_header arena;
static uint64_t arena_used;
static struct {
    uint64_t span;
    module_identity id;
    uint8_t *initial;
} tracked[MAX_MOD];

int dm_checkpoint_modules_begin(const char *dir, const char **names, int count, int fd) {
    if (g_nmod || arena.base) return -EBUSY;
    if (count <= 0 || count > MAX_MOD) return -EINVAL;
    char path[1024];
    if (snprintf(path, sizeof path, "%s/nro.tsv", dir) >= (int)sizeof path) return -ENAMETOOLONG;
    if (!access(path, F_OK)) {
        LOG("[snapshot] unsupported dynamic module layout (nro.tsv)");
        return -ENOTSUP;  // dynamic module lifetimes have a separate representation
    }
    if (errno != ENOENT) return -errno;
    modules_header h = {.magic = "NX2AMD1", .program = DM_GAME_PROGRAM_ID,
                        .count = count, .page = (uint32_t)getpagesize()};
    for (int i = 0; i < count; ++i) {
        module_t m = {0};
        strlcpy(m.name, names[i], sizeof m.name);
        read_layout(&m, dir);
        if (m.fps_state_off) memcpy(h.magic, "NX2AMD2", sizeof h.magic);
#ifdef DM_CHECKPOINT_HEAP_CTORS
        if (!strcmp(m.name, "main")) {
            for (size_t k = 0; k < sizeof heap_ctors / sizeof heap_ctors[0]; ++k)
                if (!strcmp(heap_ctors[k].build, m.build_id)) checkpoint_ctor = &heap_ctors[k];
            dm_checkpoint_native_heap = checkpoint_ctor != NULL;
        }
#endif
        if (strlen(m.build_id) != 32) return -ENOTSUP;
        struct stat st;
        if (snprintf(path, sizeof path, "%s/%s.patched.bin", dir, m.name) >= (int)sizeof path) return -ENAMETOOLONG;
        if (stat(path, &st)) return -errno;
        if (st.st_size <= 0 || (uint64_t)st.st_size > UINT32_MAX) return -EFBIG;
        uint64_t size = ((uint64_t)st.st_size + 0x3fff) & ~0x3fffull;
        if (m.patch_off < 0) {
            uint64_t before = 0 - (uint64_t)m.patch_off;
            if (m.image_size > UINT32_MAX || before > UINT32_MAX) return -EFBIG;
            size = before + m.image_size;
        }
        if (size & 0x3fff) return -EINVAL;
        tracked[i].span = size + MODULE_SLACK;
        h.size += tracked[i].span;
    }
    if (fd >= 0) {
        modules_header saved;
        checkpoint_stream reader = {.fd = fd, .loading = 1};
        int rc = checkpoint_io(&reader, &saved, sizeof saved);
        if (rc) return rc;
        h.base = saved.base;
        if (memcmp(&saved, &h, sizeof h) || !h.base || (h.base & 0x3fff) || h.base > UINTPTR_MAX - h.size) return -EINVAL;
    }
    // The heap, stack and alias reservation uses a separate range. Leave the
    // kernel's top-down mmap area for Android libraries, ART and the driver.
    unsigned first = arc4random_uniform(32);
    for (unsigned i = 0; i < (fd >= 0 ? 1u : 32u); ++i) {
        if (fd < 0) h.base = (4ull << 30) + ((uint64_t)((first + i) % 32) << 26);
        void *p = mmap((void *)(uintptr_t)h.base, h.size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return -errno;
        if ((uintptr_t)p == h.base) { arena = h; return 0; }
        munmap(p, h.size);
    }
    return -EADDRINUSE;
}

// Called before the normal loader has taken any pages from the reservation.
void dm_checkpoint_modules_cancel(void) {
    if (arena.base) munmap((void *)(uintptr_t)arena.base, arena.size);
    arena = (modules_header){0};
#ifdef DM_CHECKPOINT_HEAP_CTORS
    checkpoint_ctor = NULL;
    dm_checkpoint_native_heap = 0;
#endif
}

static void *module_pages(module_t *m, size_t size, const void *raw, size_t len) {
    if (!arena.base) return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    unsigned i = (unsigned)(m - g_mod);
    if (i >= arena.count || size != tracked[i].span || size > arena.size - arena_used) return MAP_FAILED;
    void *p = (void *)(uintptr_t)(arena.base + arena_used);
    if (mprotect(p, size, PROT_READ | PROT_WRITE)) return MAP_FAILED;
    tracked[i].id.image_crc = (uint32_t)crc32(0, raw, (uInt)len);
    arena_used += size;
    return p;
}

int dm_checkpoint_modules_baseline(void) {
    if (!arena.base || arena_used != arena.size || g_nmod != (int)arena.count || tracked[0].initial) return -EINVAL;
    int rc = 0;
    for (int i = 0; i < g_nmod; ++i) {
        module_t *m = &g_mod[i];
        if (m->key_page_off < m->data_off || m->key_page_off > m->size ||
            (m->data_off & 7) || (m->fps_state_off &&
            (m->fps_state_off < m->key_page_off + m->key_page_size ||
             m->fps_state_off > m->size || m->size - m->fps_state_off < CHECKPOINT_FPS_BYTES))) {
            LOG("[snapshot] %s: unsupported module baseline (data=%#lx, keys=%#lx, frame step=%#lx)",
                m->name, (unsigned long)m->data_off, (unsigned long)m->key_page_off, (unsigned long)m->fps_state_off);
            rc = -ENOTSUP;
            break;
        }
        module_identity *id = &tracked[i].id;
        strlcpy(id->name, m->name, sizeof id->name);
        strlcpy(id->build, m->build_id, sizeof id->build);
        id->base = (uintptr_t)m->base;
        id->data = m->data_off;
        id->length = m->key_page_off - m->data_off;
        tracked[i].initial = malloc(id->length ? id->length : 1);
        if (!tracked[i].initial) { rc = -ENOMEM; break; }
        memcpy(tracked[i].initial, m->base + id->data, id->length);
    }
    if (rc) for (int i = 0; i < g_nmod; ++i) { free(tracked[i].initial); tracked[i].initial = NULL; }
    return rc;
}

// One bitmap bit per eight bytes, followed by the marked words in ascending
// order. This also preserves counters and flags sharing a word. Dependency
// sections still have to rebuild objects referenced by changed pointers.
static int module_changes(checkpoint_stream *s, unsigned i, int apply) {
    module_identity id = tracked[i].id;
    int rc = checkpoint_io(s, &id, sizeof id);
    if (rc || memcmp(&id, &tracked[i].id, sizeof id)) return rc ? rc : -EINVAL;
    uint64_t *live = (uint64_t *)(g_mod[i].base + id.data);
    const uint64_t *initial = (const uint64_t *)tracked[i].initial;
    const size_t words = id.length / 8;
    for (size_t off = 0; off < words;) {
        uint64_t bits[64] = {0}, values[4096];
        size_t n = words - off < 4096 ? words - off : 4096, used = 0;
        if (!s->loading) {
            for (size_t k = 0; k < n; ++k) if (live[off+k] != initial[off+k]) {
                bits[k >> 6] |= UINT64_C(1) << (k & 63);
                values[used++] = live[off+k];
            }
        }
        size_t blocks = (n + 63) / 64;
        if ((rc = checkpoint_io(s, bits, blocks * sizeof *bits))) return rc;
        if (s->loading) {
            if ((n & 63) && (bits[blocks-1] >> (n & 63))) return -EBADMSG;
            for (size_t k = 0; k < blocks; ++k) used += __builtin_popcountll(bits[k]);
        }
        if ((rc = checkpoint_io(s, values, used * sizeof *values))) return rc;
        if (apply && used) {
            size_t j = 0;
            for (size_t k = 0; k < n; ++k) if ((bits[k >> 6] >> (k & 63)) & 1) live[off+k] = values[j++];
        }
        off += n;
    }
    return 0;
}

static int modules_io(int fd, int load, int apply) {
    if (!arena.base || !tracked[0].initial) return -EINVAL;
    struct stat st;
    if (fstat(fd, &st)) return -errno;
    if (!S_ISREG(st.st_mode) || (!load && st.st_size != 0)) return -EINVAL;
    checkpoint_stream s = {.fd = fd, .loading = load};
    modules_header h = arena;
    int rc = checkpoint_io(&s, &h, sizeof h);
    if (rc || memcmp(&h, &arena, sizeof h)) return rc ? rc : -EINVAL;
    for (unsigned i = 0; i < h.count; ++i) {
        if ((rc = module_changes(&s, i, apply))) return rc;
        const module_t *m = &g_mod[i];
        if (!m->fps_state_off) continue;
        uint8_t *page = m->base + m->fps_state_off;
        uint8_t state[CHECKPOINT_FPS_BYTES];
        if (!load) memcpy(state, page, sizeof state);
        if ((rc = checkpoint_io(&s, state, sizeof state))) return rc;
        if (apply) memcpy(page, state, sizeof state);
    }
    uint32_t expected = (uint32_t)s.crc, footer = expected;
    if ((rc = checkpoint_io(&s, &footer, sizeof footer))) return rc;
    return footer == expected && (!load || s.off == st.st_size) ? 0 : -EBADMSG;
}

int dm_checkpoint_modules_save(int fd) { return modules_io(fd, 0, 0); }
int dm_checkpoint_modules_restore(int fd) {
    // The coordinator owns this private, immutable section for the full call.
    int rc = modules_io(fd, 1, 0);
    if (!rc) rc = modules_io(fd, 1, 1);
    if (rc) return rc;
#ifdef DM_CHECKPOINT_SDK_CLOCKS
    static const struct { const char *build; size_t slot, tick; } clocks[] = {DM_CHECKPOINT_SDK_CLOCKS};
    for (int i = 0; i < g_nmod; ++i) {
        module_t *m = &g_mod[i];
        // The game's SDK copies a relocated time provider into writable data at
        // startup. Restoring the changed word would keep the previous PID's
        // pointer. Both initialized clock choices use h_time_timespec on the
        // host; the pre-initialization tick provider belongs to the guest.
        if (strcmp(m->name, "sdk")) continue;
        size_t k = 0;
        while (k < sizeof clocks / sizeof clocks[0] && strcmp(m->build_id, clocks[k].build)) ++k;
        if (k == sizeof clocks / sizeof clocks[0]) continue;
        const size_t clock_slot = clocks[k].slot;
        if (clocks[k].tick >= m->data_off) return -EBADMSG;
        if (clock_slot < m->data_off || clock_slot + sizeof(uintptr_t) > m->key_page_off) return -EBADMSG;
        uintptr_t *clock = (uintptr_t *)(m->base + clock_slot);
        if (*clock == (uintptr_t)(m->base + clocks[k].tick)) continue;
        void *provider = force_lookup("_ZN2nn4time41GetStandardUserSystemClockCurrentTimespecEP8timespec");
        if (!provider) return -ENOTSUP;
        *clock = (uintptr_t)provider;
        LOG("[snapshot] rebound SDK realtime clock");
    }
#endif
    if (dm_fps_state) {
        // Keep the guest's accumulated time and overrides. The new
        // process sets its own step, compensation and user settings.
        memset(dm_fps_state + 0x08, 0, sizeof(double));
        memset(dm_fps_state + 0x20, 0, sizeof(uint32_t));
        dm_fps_state_apply();
    }
    return 0;
}

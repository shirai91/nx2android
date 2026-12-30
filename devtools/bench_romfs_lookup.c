// Build twice with -O2 -I<reader-directory>, once with the original romfs_image.h
// (-DTREE_BASELINE), once with the current one. Run with <matching image> [payload image].
// For large packs the image may be sparse after its index. Both processes read the same
// real payload from the optional second image, with offsets relative to its data start.
// Read-only, warm cache. No file names or contents in the output.
#include "romfs_image.h"
#include <stdio.h>
#include <time.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
static double ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}
static uint32_t rng = 42;
static uint32_t next(void) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
}
#ifdef TREE_BASELINE
#define IS_FILE(e) ((e)->file)
#define METHOD "tree"
#else
#define IS_FILE(e) nxrf_file(e)
#define METHOD "hash"
#endif
enum { HIT, MISS, HOT, READ, TESTS };
static double sample(const nxrf_image *im, char **paths, unsigned count, int test, int fd_src, int64_t delta, uint64_t *sum) {
    unsigned char b[4096];
    uint64_t result = 0;
    double t = ms();
    for (unsigned i = 0; i < count; i++) {
        const char *p = paths[test == HOT ? i % 128 : i];
        const nxrf_entry *e = nxrf_find(im, p);
        CHECK((e == NULL) == (test == MISS));
        if (!e) continue;
        result += e - im->entries;
        if (test == READ) {
            size_t n = e->size < sizeof b ? e->size : sizeof b;
            int fd = fcntl(fd_src, F_DUPFD_CLOEXEC, 3);
            CHECK(fd >= 0 && nxrf_read(fd, b, n, (int64_t)e->start + delta));
            if (n) result += b[0] + b[n-1];
            close(fd);
        }
    }
    double elapsed = ms() - t;
    *sum = result;
    return elapsed;
}

int main(int argc, char **argv) {
    CHECK(argc == 2 || argc == 3);
    nxrf_image im;
    double t = ms();
    CHECK(nxrf_load(&im, argv[1]));
    double mount = ms() - t;
    int payload = argc == 3 ? open(argv[2], O_RDONLY) : im.fd;
    nxrf_header h, src;
    CHECK(nxrf_read(im.fd, &h, sizeof h, 0) && nxrf_read(payload, &src, sizeof src, 0));
    CHECK(h.count == src.count && h.end - h.data == src.end - src.data);
    int64_t delta = (int64_t)src.data - (int64_t)h.data;
    char **paths = calloc(h.count, sizeof *paths), **files = calloc(h.count, sizeof *files);
    unsigned n = 0;
    CHECK(paths && files);
    paths[0] = strdup("");
    for (uint32_t i = 0; i < h.count; ++i) {
        const nxrf_entry *dir = &im.entries[i];
        CHECK(nxrf_find(&im, paths[i]) == dir);
        if (IS_FILE(dir)) { files[n++] = paths[i]; continue; }
        for (uint32_t j = dir->start; j < dir->start + dir->size; ++j) {
            const char *name = im.names + im.entries[j].name;
            size_t len = strlen(paths[i]) + strlen(name) + 2;
            CHECK((paths[j] = malloc(len)));
            snprintf(paths[j], len, "%s/%s", paths[i], name);
        }
    }
    CHECK(n >= 128);
    for (unsigned i = n; i > 1; --i) {
        unsigned j = next() % i;
        char *s = files[i-1]; files[i-1] = files[j]; files[j] = s;
    }
    unsigned count = n < 100000 ? n : 100000, reads = count < 8192 ? count : 8192;
    char **miss = calloc(count, sizeof *miss);
    CHECK(miss);
    for (unsigned i = 0; i < count; i++) {
        size_t len = strlen(files[i]) + 2;
        CHECK((miss[i] = malloc(len)));
        snprintf(miss[i], len, "%s~", files[i]);
        CHECK(!nxrf_find(&im, miss[i]));
    }
    double times[TESTS];
    uint64_t sums[TESTS];
    for (int pass = 0; pass < 2; ++pass) for (int test = 0; test < TESTS; test++)
        times[test] = sample(&im, test == MISS ? miss : files, test == READ ? reads : count, test, payload, delta, &sums[test]);
    printf("%s nodes=%u files=%u queries=%u reads=%u check=%llu mount_ms=%.3f hit_ms=%.3f miss_ms=%.3f hot_ms=%.3f read_ms=%.3f\n",
           METHOD, h.count, n, count, reads, (unsigned long long)(sums[HIT] + sums[HOT] + sums[READ]),
           mount, times[HIT], times[MISS], times[HOT], times[READ]);
    if (payload != im.fd) close(payload);
    for (uint32_t i = 0; i < count; ++i) free(miss[i]);
    for (uint32_t i = 0; i < h.count; ++i) free(paths[i]);
    free(paths); free(files); free(miss); free(im.entries); close(im.fd);
}

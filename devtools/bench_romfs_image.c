// Build with cc -O2 devtools/bench_romfs_image.c -o bench. Run in a writable scratch directory.
// Warm-cache microbenchmark. Give tar its best case: sorted short names, regular files,
// no checksums or extensions. Both variants use the same binary search after mounting.
#include "../nxnative/dm/host/romfs_image.h"
#include <stdio.h>
#include <time.h>
#include <assert.h>

enum { N = 65536, SIZE = 768, SAMPLES = 32768, NAME = 16 };
static double ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}
static void label(char *s, unsigned i) { snprintf(s, NAME, "%011u.bin", i); }

static void generate(FILE *f, int tar) {
    nxrf_header h = {{'N','X','R','F'}, 1, N + 1, 1 + NAME * N, 0, 0};
    h.data = sizeof h + h.count * sizeof(nxrf_entry) + h.strings + 2 * N * sizeof(nxrf_slot) + sizeof(uint64_t);
    h.end = h.data + N * SIZE;
    if (!tar) {
        fwrite(&h, sizeof h, 1, f);
        size_t bytes = h.data - sizeof h - sizeof(uint64_t);
        nxrf_entry *entries = calloc(1, bytes); assert(entries);
        nxrf_slot *slots = (nxrf_slot *)(entries + h.count);
        char *names = (char *)(slots + 2 * N);
        entries[0] = (nxrf_entry){0, 0, 1, N};
        for (unsigned i = 0; i < N; i++) {
            entries[i+1] = (nxrf_entry){1 + NAME * i, 1, h.data + i * SIZE, SIZE};
            char *name = names + entries[i+1].name;
            label(name, i);
            uint64_t hash = XXH3_64bits(name, NAME - 1);
            unsigned slot = hash % (2 * N);
            while (slots[slot].node) slot = (slot + 1) % (2 * N);
            slots[slot] = (nxrf_slot){i + 1, hash >> 32};
        }
        uint64_t checksum = XXH3_64bits(entries, bytes);
        fwrite(entries, bytes, 1, f); fwrite(&checksum, sizeof checksum, 1, f);
        free(entries);
    }
    for (unsigned i = 0; i < N; i++) {
        if (tar) {
            unsigned char b[512] = {0}; label((char *)b, i);
            snprintf((char *)b + 124, 12, "%011o", SIZE);
            memset(b + 148, ' ', 8); b[156] = '0';
            unsigned sum = 0; for (int j = 0; j < 512; j++) sum += b[j];
            snprintf((char *)b + 148, 7, "%06o", sum);
            fwrite(b, sizeof b, 1, f);
        }
        char buf[1024]; memset(buf, i, sizeof buf); fwrite(buf, tar ? 1024 : SIZE, 1, f);
    }
    if (tar) { char end[1024] = {0}; fwrite(end, sizeof end, 1, f); }
    assert(!ferror(f) && !fflush(f));
}

static void scan_tar(nxrf_image *im, const char *path) {
    im->fd = open(path, O_RDONLY);
    im->entries = calloc(N + 1, sizeof(nxrf_entry));
    char *names = calloc(N, NAME); im->names = names;
    im->entries[0] = (nxrf_entry){0, 0, 1, N};
    uint64_t pos = 0;
    for (unsigned i = 0; i < N; i++) {
        char b[512]; assert(nxrf_read(im->fd, b, sizeof b, pos));
        unsigned size = strtoul(b + 124, NULL, 8);
        memcpy(names + NAME * i, b, NAME);
        im->entries[i + 1] = (nxrf_entry){NAME * i, 1, pos + 512, size};
        pos += 512 + ((size + 511) & ~511u);
    }
}
int main(void) {
    char files[][32] = {"nxrf.XXXXXX", "tar.XXXXXX"};
    for (int k = 0; k < 2; k++) {
        FILE *f = fdopen(mkstemp(files[k]), "wb"); assert(f);
        generate(f, k); printf("%s bytes %ld\n", k ? "tar" : "nxrf", ftell(f)); fclose(f);
    }
    for (int round = 0; round < 6; round++) for (int j = 0; j < 2; j++) {
        int k = (round + j) % 2;
        nxrf_image im = {0}; double start = ms();
        if (k) scan_tar(&im, files[k]); else assert(nxrf_load(&im, files[k]));
        double loaded = ms();
        for (unsigned i = 0; i < SAMPLES; i++) {
            unsigned id = (i * 40507u) % N;
            char name[NAME]; label(name, id);
            const nxrf_entry *e = nxrf_find_tree(&im, name);
            unsigned char b[SIZE]; assert(e && e->size == SIZE && nxrf_read(im.fd, b, SIZE, e->start) && b[0] == (unsigned char)id);
        }
        printf("%s mount_ms %.3f reads_ms %.3f\n", k ? "tar" : "nxrf", loaded-start, ms()-loaded);
        free(im.entries); if (k) free((void *)im.names); close(im.fd);
    }
    unlink(files[0]); unlink(files[1]);
}

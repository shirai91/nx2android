// Android port: zip files for the save manager (zip_android.h)
#include "zip_android.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

static void p16(uint8_t *b, unsigned v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *b, uint32_t v) { p16(b, v & 0xffff); p16(b + 2, v >> 16); }
static unsigned g16(const uint8_t *b) { return b[0] | (unsigned)b[1] << 8; }
static uint32_t g32(const uint8_t *b) { return g16(b) | (uint32_t)g16(b + 2) << 16; }
#define BUF (1 << 16)

// ---- reading ----
static int name_ok(char *s) {   // '\' as '/' (some Windows tools write it); no absolute path, no empty, "." or ".." part
    for (char *p = s; *p; p++) if (*p == '\\') *p = '/';
    if (!*s || *s == '/') return 0;
    for (const char *p = s; *p;) {
        size_t n = strcspn(p, "/");
        if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        p += n; if (*p) p++;
    }
    return 1;
}
void dm_zip_close(dm_zip *z) { if (z->f) fclose(z->f); free(z->e); memset(z, 0, sizeof *z); }
int dm_zip_open(dm_zip *z, const char *path) {
    memset(z, 0, sizeof *z);
    if (!(z->f = fopen(path, "rb"))) return -errno;
    uint8_t *t = NULL, *cd = NULL; int r = -EBADMSG; off_t size;
    if (fseeko(z->f, 0, SEEK_END) || (size = ftello(z->f)) < 22) goto out;
    size_t nt = size < 22 + 65535 ? (size_t)size : 22 + 65535, at = 0;   // the end record, before a comment of up to 65,535 bytes
    if (!(t = malloc(nt))) { r = -ENOMEM; goto out; }
    if (fseeko(z->f, size - (off_t)nt, SEEK_SET) || fread(t, 1, nt, z->f) != nt) { r = -EIO; goto out; }
    for (at = nt - 22 + 1; at-- > 0;) if (g32(t + at) == 0x06054b50 && at + 22 + g16(t + at + 20) <= nt) break;
    if (at == (size_t)-1) goto out;
    unsigned n = g16(t + at + 10); uint32_t len = g32(t + at + 12), off = g32(t + at + 16);
    if (n == 0xffff || len == 0xffffffffu || off == 0xffffffffu) { r = -ENOTSUP; goto out; }   // zip64
    if ((off_t)off + len > size) goto out;
    cd = malloc(len ? len : 1); z->e = calloc(n ? n : 1, sizeof *z->e);
    if (!cd || !z->e) { r = -ENOMEM; goto out; }
    if (fseeko(z->f, off, SEEK_SET) || fread(cd, 1, len, z->f) != len) { r = -EIO; goto out; }
    for (size_t o = 0; z->n < (int)n; z->n++) {
        if (o + 46 > len || g32(cd + o) != 0x02014b50) goto out;
        size_t nn = g16(cd + o + 28), skip = 46 + nn + g16(cd + o + 30) + g16(cd + o + 32); dm_zip_entry *e = &z->e[z->n];
        if (o + skip > len || nn >= sizeof e->name) goto out;
        e->flags = (uint16_t)g16(cd + o + 8); e->method = (uint16_t)g16(cd + o + 10); e->crc = g32(cd + o + 16); e->csize = g32(cd + o + 20); e->size = g32(cd + o + 24); e->off = g32(cd + o + 42);
        memcpy(e->name, cd + o + 46, nn); e->name[nn] = 0;
        if (strlen(e->name) != nn || !name_ok(e->name)) goto out;
        if (e->flags & 1 || (e->method && e->method != 8) || e->csize == 0xffffffffu || e->size == 0xffffffffu) { r = -ENOTSUP; goto out; }   // encrypted, another compression, zip64
        o += skip;
    }
    r = 0;
out:
    free(t); free(cd); if (r) dm_zip_close(z);
    return r;
}
int dm_zip_extract(dm_zip *z, int i, const char *dst) {
    const dm_zip_entry *e = &z->e[i]; uint8_t h[30], *in = malloc(BUF), *out = malloc(BUF); z_stream s = {0}; int r = -EBADMSG, fd = -1, zs = 0;
    if (!in || !out) { r = -ENOMEM; goto out; }
    if (fseeko(z->f, e->off, SEEK_SET) || fread(h, 1, 30, z->f) != 30 || g32(h) != 0x04034b50 || fseeko(z->f, (off_t)(g16(h + 26) + g16(h + 28)), SEEK_CUR)) goto out;
    if (e->method && inflateInit2(&s, -15) != Z_OK) { r = -ENOMEM; goto out; }
    zs = e->method != 0;
    if (dst && (fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0660)) < 0) { r = -errno; goto out; }
    uint32_t left = e->csize, crc = 0; uint64_t got = 0; int end = !e->method && !left;
    while (!end) {
        size_t n = left < BUF ? left : BUF;
        if (!n || fread(in, 1, n, z->f) != n) goto out;
        left -= (uint32_t)n; s.next_in = in; s.avail_in = (uInt)n;
        do {
            const uint8_t *p = in; size_t m = n;
            if (e->method) {
                s.next_out = out; s.avail_out = BUF; int q = inflate(&s, Z_NO_FLUSH);
                if (q == Z_STREAM_END) end = 1; else if (q != Z_OK && q != Z_BUF_ERROR) goto out;
                p = out; m = BUF - s.avail_out;
            }
            if ((got += m) > e->size) goto out;   // more than the list says
            crc = (uint32_t)crc32(crc, p, (uInt)m);
            for (size_t o = 0; dst && o < m;) { ssize_t w = write(fd, p + o, m - o); if (w < 0) { r = -errno; goto out; } o += (size_t)w; }
        } while (e->method && !end && !s.avail_out);
        if (!e->method && !left) end = 1;
    }
    if (got != e->size || crc != e->crc) goto out;
    r = dst && fsync(fd) ? -errno : 0;
out:
    if (zs) inflateEnd(&s);
    if (fd >= 0) { if (close(fd) && !r) r = -errno; if (r) unlink(dst); }
    free(in); free(out); return r;
}

// ---- writing ----
int dm_zipw_open(dm_zipw *w, const char *path) { memset(w, 0, sizeof *w); return (w->f = fopen(path, "wbe")) ? 0 : -errno; }
int dm_zipw_add(dm_zipw *w, const char *name, const char *src) {
    size_t nn = strlen(name); struct stat st = {.st_mtime = time(NULL)}; FILE *in = NULL; uint8_t *a = NULL, *b = NULL; z_stream s = {0}; int r = 0, zs = 0;
    if (nn >= sizeof ((dm_zip_entry *)0)->name) return -ENAMETOOLONG;
    if (w->n >= 65534) return -EFBIG;
    if (src && (!(in = fopen(src, "rbe")) || fstat(fileno(in), &st))) { r = -errno; goto out; }
    struct tm tm; localtime_r(&st.st_mtime, &tm); if (tm.tm_year < 80) { memset(&tm, 0, sizeof tm); tm.tm_year = 80; tm.tm_mday = 1; }
    off_t off = ftello(w->f), end; if (off < 0 || off > 0xf0000000ll) { r = off < 0 ? -errno : -EFBIG; goto out; }
    uint8_t h[46] = {0}; p32(h, 0x02014b50); p16(h + 4, 3 << 8 | 20); p16(h + 6, 20); p16(h + 8, 1 << 11); p16(h + 10, src ? 8 : 0);   // made on Unix, UTF-8 name
    p16(h + 12, (unsigned)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2)); p16(h + 14, (unsigned)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday));
    p16(h + 28, (unsigned)nn); p32(h + 38, src ? 0100644u << 16 : 040755u << 16 | 0x10); p32(h + 42, (uint32_t)off);
    uint8_t l[30] = {0}; p32(l, 0x04034b50); memcpy(l + 4, h + 6, 26 - 4);   // the local header: the same fields up to the name's length, the sizes and the CRC once they are known
    p16(l + 26, (unsigned)nn);
    if (fwrite(l, 1, 30, w->f) != 30 || fwrite(name, 1, nn, w->f) != nn) { r = -EIO; goto out; }
    if (src) {
        uint32_t crc = 0; uint64_t size = 0, csize = 0; int q;
        if (!(a = malloc(BUF)) || !(b = malloc(BUF)) || deflateInit2(&s, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) { r = -ENOMEM; goto out; }
        zs = 1;
        do {
            size_t n = fread(a, 1, BUF, in); if (ferror(in)) { r = -EIO; goto out; }
            crc = (uint32_t)crc32(crc, a, (uInt)n); size += n; s.next_in = a; s.avail_in = (uInt)n;
            do { s.next_out = b; s.avail_out = BUF; q = deflate(&s, n < BUF ? Z_FINISH : Z_NO_FLUSH); size_t m = BUF - s.avail_out; csize += m;
                 if (fwrite(b, 1, m, w->f) != m) { r = errno ? -errno : -EIO; goto out; } } while (!s.avail_out);
        } while (q != Z_STREAM_END);
        if (size > 0xf0000000u || csize > 0xf0000000u) { r = -EFBIG; goto out; }
        p32(h + 16, crc); p32(h + 20, (uint32_t)csize); p32(h + 24, (uint32_t)size);
        if ((end = ftello(w->f)) < 0 || fseeko(w->f, off + 14, SEEK_SET) || fwrite(h + 16, 1, 12, w->f) != 12 || fseeko(w->f, end, SEEK_SET)) { r = -EIO; goto out; }
    }
    if (w->ndir + 46 + nn > w->cap) { size_t cap = (w->ndir + 46 + nn) * 2; uint8_t *d = realloc(w->dir, cap); if (!d) { r = -ENOMEM; goto out; } w->dir = d; w->cap = cap; }
    memcpy(w->dir + w->ndir, h, 46); memcpy(w->dir + w->ndir + 46, name, nn); w->ndir += 46 + nn; w->n++;
out:
    if (zs) deflateEnd(&s);
    if (in) fclose(in);
    free(a); free(b); return r;
}
int dm_zipw_close(dm_zipw *w, int ok) {
    int r = 0;
    if (ok) {
        off_t off = ftello(w->f); uint8_t e[22] = {0}; p32(e, 0x06054b50); p16(e + 8, (unsigned)w->n); p16(e + 10, (unsigned)w->n); p32(e + 12, (uint32_t)w->ndir); p32(e + 16, (uint32_t)off);
        if (off < 0 || off + (off_t)w->ndir > 0xfffffffell) r = -EFBIG;
        else if (fwrite(w->dir, 1, w->ndir, w->f) != w->ndir || fwrite(e, 1, 22, w->f) != 22 || fflush(w->f) || fsync(fileno(w->f))) r = errno ? -errno : -EIO;
    }
    if (w->f && fclose(w->f) && !r && ok) r = -errno;
    free(w->dir); memset(w, 0, sizeof *w); return r;
}

// AAC's AudioSpecificConfig, for the movie decoder (hle_movie.c); tests/test_aac_config.py. From seedds/nxnative ffb899c0
#pragma once
#include <stddef.h>
#include <stdint.h>
static const int aac_rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
static inline int aac_bits(const uint8_t *a, int n, int at, int w) { int v = 0; for (int i = at; i < at + w; i++) v = v << 1 | (i / 8 < n ? a[i / 8] >> (7 - i % 8) & 1 : 0); return v; }
// Does the configuration have SBR (HE-AAC: 2048 samples a packet at the SBR rate)? Either as object type 5 or 29, or as AAC-LC with the backward-compatible extension behind its
// GASpecificConfig (sync 0x2b7, object type 5, present flag; Pikmin 3 Deluxe's openingMovie.mp4: 13 10 56 e5 98 = LC 24 kHz stereo, SBR to 48 kHz). *rate: the SBR rate, 0 if not given
static inline int aac_sbr(const uint8_t *a, int n, int *rate) {
    *rate = 0;
    if (n < 1) return 0;
    int aot = aac_bits(a, n, 0, 5), xi = -1;
    if (aot == 5 || aot == 29) { if (n >= 3 && aac_bits(a, n, 5, 4) != 15) xi = aac_bits(a, n, 13, 4); }
    else if (aot == 2 && n >= 5 && aac_bits(a, n, 5, 4) != 15 && aac_bits(a, n, 9, 4) && !aac_bits(a, n, 14, 1) &&   // (not with a program config element or dependsOnCoreCoder: the extension sits elsewhere)
             aac_bits(a, n, 16, 11) == 0x2b7 && aac_bits(a, n, 27, 5) == 5 && aac_bits(a, n, 32, 1)) xi = aac_bits(a, n, 33, 4);
    else return 0;
    if (xi >= 0 && xi < 13) *rate = aac_rates[xi];
    return 1;
}
// The AudioSpecificConfig inside an MP4 "esds" box (4 bytes of version and flags or none, then ES_Descriptor 3 > DecoderConfigDescriptor 4 > DecoderSpecificInfo 5): its length, 0 if there is none
static inline int aac_esds(const uint8_t *e, size_t n, const uint8_t **asc) {
    for (size_t start = 0; start <= 4 && start < n; start += 4) {
        size_t i = start, end = n;
        for (int want = 3; i < end; want++) {
            int tag = e[i++], more = 1; size_t len = 0;
            for (int k = 0; k < 4 && more && i < end; k++) { len = len << 7 | (e[i] & 0x7f); more = e[i++] >> 7; }
            if (more || tag != want || len > end - i) break;
            end = i + len;
            if (tag == 5) { *asc = e + i; return (int)len; }
            if (tag == 4) { if (len < 13) break; i += 13; continue; }
            if (len < 3) break;
            int fl = e[i + 2]; i += 3;
            if (fl & 0x80) i += 2;
            if (fl & 0x40) { if (i >= end) break; i += 1 + (size_t)e[i]; }
            if (fl & 0x20) i += 2;
        }
    }
    return 0;
}

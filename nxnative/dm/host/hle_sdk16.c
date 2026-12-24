// System service interfaces used by games on newer SDKs (16.x): oe / time / pl (shared font) / vi vsync / diag.
// On the real device all of these go through Horizon system services (IPC); the host gives values directly or makes them "unavailable".
#include "hle.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <strings.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// ---------- oe ----------
HLE_FORCE("_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE", "CPU boost mode; the host does not scale clocks", void, h_oe_CpuBoost, int m) { (void)m; }
// DisplayVersion = char[16] (the application's display version): the value from that version's control data (NACP), chosen by main's build ID (the game profile's build rows); unknown builds get 1.0.0
HLE_FORCE("_ZN2nn2oe17GetDisplayVersionEPNS0_14DisplayVersionE", "display version (by the main build ID)", void, h_oe_DispVer, char *v) {
    static const struct { const char *build, *ver; } k[] = {DM_GAME_DISPLAY_VERSIONS};
    const char *ver = "1.0.0";
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main"))
        for (unsigned j = 0; j < sizeof k / sizeof *k; j++) if (!strcmp(g_mod[i].build_id, k[j].build)) ver = k[j].ver;
    memset(v, 0, 16); strlcpy(v, ver, 16);
}
HLE_FORCE("_ZN2nn2oe24GetExpectedVolumeBalanceEPfS1_", "system / application volume balance; the host always reports 1:1", void, h_oe_GetVolBal, float *sys, float *app) { *sys = 1.0f; *app = 1.0f; }
HLE_FORCE("_ZN2nn2oe24SetExpectedVolumeBalanceEff", "volume balance; the host ignores it", void, h_oe_SetVolBal, float sys, float app) { (void)sys; (void)app; }
// Program total active time (nn::TimeSpan, nanoseconds): the guest clock since startup, so time the app is held (in the background) does not count, and a read
// while it is held waits as a system tick read does (guest_clock_read_wait). The Legend of Zelda: Echoes of Wisdom's movie player times its frames with it; with the
// host's wall time, a few seconds in the background over the title movie left the movie's clock ahead by as much, every frame was dropped as late, the player's
// message queue filled and its input thread blocked for good, and loading a save then waited forever on the movie's stop (a black screen with sound)
HLE_FORCE("_ZN2nn2oe25GetProgramTotalActiveTimeEv", "total active time: the guest clock since start (time held does not count)", int64_t, h_oe_ActiveTime, void) {
    guest_clock_read_wait(); return (int64_t)(guest_ns() - g_t0_ns); }
HLE_FORCE("_ZN2nn2oe31EnterExitRequestHandlingSectionEv", "exit request critical section; the host exits through SIGTERM / the lifecycle", void, h_oe_EnterExit, void) {}
HLE_FORCE("_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", "exit request critical section; the host ignores it", void, h_oe_LeaveExit, void) {}
HLE_FORCE("_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb", "extended auto-sleep delay; the host ignores it", void, h_oe_Inactivity, unsigned on) { (void)on; }

// ---------- time ----------
// CalendarTime = { int16 year; int8 month, day, hour, minute, second }, returned by value (within 8 bytes, in x0)
HLE_FORCE("_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE", "absolute seconds → UTC calendar (host gmtime_r)", uint64_t, h_time_ToCalUtc, const int64_t *t) {
    time_t v = (time_t)*t; struct tm tm; gmtime_r(&v, &tm);
    return (uint64_t)(uint16_t)(tm.tm_year + 1900) | (uint64_t)(uint8_t)(tm.tm_mon + 1) << 16 | (uint64_t)(uint8_t)tm.tm_mday << 24 |
           (uint64_t)(uint8_t)tm.tm_hour << 32 | (uint64_t)(uint8_t)tm.tm_min << 40 | (uint64_t)(uint8_t)tm.tm_sec << 48;
}
// LocationName = char[0x24] (time zone name): follows the host's system time zone
HLE_FORCE("_ZN2nn4time21GetDeviceLocationNameEPNS0_12LocationNameE", "device time zone name → host time zone", Result, h_time_LocName, char *out) {
    memset(out, 0, 0x24); tzset(); strlcpy(out, tzname[0] && *tzname[0] ? tzname[0] : "UTC", 0x24); return RES_OK;
}
HLE_FORCE("_ZN2nn4time8FinalizeEv", "pairs with Initialize; the host has no session", Result, h_time_Finalize, void) { return RES_OK; }
// "Ensure network clock availability" async task: no request is sent; the finish event fires immediately and the result is failure. The object itself is untouched (constructor / destructor no-ops), the event lives in host static storage
static _Alignas(16) uint8_t g_ev_netclock[0x100];
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskC1Ev", "network clock task constructor; the host opens no session", void, h_time_NcCtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev", "network clock task destructor; no session to close", void, h_time_NcDtor, void *self) { (void)self; }
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE", "network clock task init (offline)", Result, h_time_NcInit, void *self, int mode) { (void)self; (void)mode; return RES_OK; }
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv", "network clock task start: finishes at once with failure", Result, h_time_NcStart, void *self) { (void)self; hle_signal_system_event(g_ev_netclock); return RES_OK; }
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv", "network clock task finish event: already signalled", void *, h_time_NcEvent, void *self) { (void)self; hle_signal_system_event(g_ev_netclock); return g_ev_netclock; }
HLE_FORCE("_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv", "network clock task result: offline, failure", Result, h_time_NcResult, void *self) { (void)self; return RES_FAIL; }

// Shared fonts: 0 standard, 1 Simplified Chinese, 2 Simplified Chinese extension, 3 Traditional Chinese, 4 Korean, 5 Nintendo extension.
//   The console's own files are served from system data when the data pack has them; otherwise the host uses stand-ins:
//   Nintendo extension = the player's own nintendo_ext_003.bfttf from system data (DM_SYSDATA/0100000000000810, porter --firmware), else DM_SHARED_FONT_EXT or $DM_FONT_DIR/nintendo_ext.ttf
//   (generated by dm/tools/make_ext_font.py: button icons at the original private-use code points, e.g. U+E0E0 = A button). The system data comes first: DM_SHARED_FONT_EXT is porter's stand-in, never a player's choice;
//   standard (type 0) = DM_SHARED_FONT or $DM_FONT_DIR/standard.ttf (a player's Chinese or Korean font), then the player's own nintendo_udsg-r_std_003.bfttf from system data (DM_SYSDATA/0100000000000811),
//   then macOS's Arial Unicode (that path does not exist on iOS; the App ships dm/font/), on Android its Roboto.
//   Types 1-4 are the regional firmware fonts when DM_SHARED_FONT is unset (a set path is the player's one font for every type but the button icons, and those files are not opened):
//   1 and 2 from 0100000000000814 (nintendo_udsg-r_org_zh-cn_003.bfttf, nintendo_udsg-r_ext_zh-cn_003.bfttf), 3 from 0100000000000813 (nintendo_udjxh-db_zh-tw_003.bfttf), 4 from 0100000000000812 (nintendo_udsg-r_ko_003.bfttf).
//   A regional file that is not in the data pack is none, and that type uses the standard font (the same face types 0-4 shared before these titles were read). A game's system text that asks for the simplified face drew the missing glyphs as squares while only the JP/US/EU standard font was served (Link's Awakening, zh-Hans).
//   If the extension font cannot be opened it falls back to the standard font (button icons draw as "?", everything else works).
// The game's own text uses the fonts in its RomFS; shared fonts are only used in a few places such as system names and button icons.
// Format: each font is BFTTF - an 8-byte header + the TTF (obfuscated by per-word XOR in the system archive). Wonder calls nn::fontll::ScalableFontEngineHelper::Decode(address, size) on the address
//   (SMBW sdk +0x3093c0), which deobfuscates in place and returns address + 8. Decode first checks the first word: if it is already the "decoded" marker (little-endian 0x18029a7f) it returns address + 8 without touching the data.
//   So the host provides the "decoded" marker + the TTF as is; the second word holds the obfuscated length as in the original (key 0x49621806: stored as bswap(length ^ key)). A raw TTF would be XORed into garbage as if it were ciphertext,
//   and the font engine then crashes on a wild pointer (SMBW main +0x107dbc0). Games that read the address as a TTF get it past the header (font_skip below).
typedef struct { uint8_t *p; size_t n; } font_t;
// A BFTTF buffer of a TTF of n bytes (the layout above): the decoded marker, the length as the original stores it, then room for the TTF, which the caller fills at p + 8. p is NULL when mmap fails
static font_t font_bfttf(size_t n) {
    font_t f = {0};
    uint8_t *m = mmap(NULL, n + 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) return f;
    uint32_t done = 0x18029a7fu, len = __builtin_bswap32((uint32_t)n ^ 0x49621806u);
    memcpy(m, &done, 4); memcpy(m + 4, &len, 4);
    f.p = m; f.n = n + 8; return f;
}
static font_t font_map(const char *p) {
    font_t f = {0}; int fd = open(p, O_RDONLY); struct stat st;
    if (fd < 0 || fstat(fd, &st)) { if (fd >= 0) close(fd); return f; }
    size_t n = (size_t)st.st_size;
    f = font_bfttf(n);
    if (!f.p) { LOG("[RED] shared font memory allocation failed (%zu bytes)", n + 8); close(fd); return f; }
    size_t got = 0; while (got < n) { ssize_t r = pread(fd, f.p + 8 + got, n - got, (off_t)got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    if (got != n) { LOG("[RED] shared font read short: %s (%zu / %zu bytes)", p, got, n); munmap(f.p, f.n); return (font_t){0}; }
    return f;
}
// The player's own shared font: the firmware's BFTTF file in DM_SYSDATA/<title>/<file> (the system data the data pack carries; a file that is not there is silently none). The firmware file is
//   XORed per little-endian word with 0x06186249 (its first word then reads the decoded marker, its length word the same as above), so it is decoded here and the TTF after the header is served as a plain TTF
static font_t font_sysdata(unsigned long long title, const char *file) {
    font_t f = {0}; char p[1024]; const char *dir = getenv("DM_SYSDATA");
    if (!dir || !*dir || snprintf(p, sizeof p, "%s/%016llx/%s", dir, title, file) >= (int)sizeof p) return f;
    int fd = open(p, O_RDONLY); struct stat st;
    if (fd < 0) return f;
    if (fstat(fd, &st) || st.st_size <= 8 + 4) { close(fd); LOG("[RED] shared font in system data is too short: %s", p); return f; }
    size_t n = (size_t)st.st_size; uint8_t *raw = malloc(n);
    if (!raw) { close(fd); LOG("[RED] shared font memory allocation failed (%zu bytes)", n); return f; }
    size_t got = 0; while (got < n) { ssize_t r = pread(fd, raw + got, n - got, (off_t)got); if (r <= 0) break; got += (size_t)r; }
    close(fd);
    if (got != n) { LOG("[RED] shared font read short: %s (%zu / %zu bytes)", p, got, n); free(raw); return f; }
    static const uint8_t key[4] = {0x49, 0x62, 0x18, 0x06};   // 0x06186249 little-endian; byte-wise, so a tail of 1-3 bytes is covered too
    uint32_t w0; memcpy(&w0, raw, 4);
    if (w0 != 0x18029a7fu) for (size_t i = 0; i < n; i++) raw[i] ^= key[i & 3];
    memcpy(&w0, raw, 4);
    static const char ttf_tag[4] = {0, 1, 0, 0};   // a TrueType outline; OpenType (OTTO, true) too, a TrueType collection (ttcf) is not taken
    if (w0 != 0x18029a7fu || (memcmp(raw + 8, ttf_tag, 4) && memcmp(raw + 8, "OTTO", 4) && memcmp(raw + 8, "true", 4))) {
        LOG("[RED] shared font in system data is not a BFTTF: %s", p); free(raw); return f;
    }
    f = font_bfttf(n - 8);
    if (!f.p) { LOG("[RED] shared font memory allocation failed (%zu bytes)", n); free(raw); return f; }
    memcpy(f.p + 8, raw + 8, n - 8); free(raw);
    LOG("shared font (%s): %s (%zu bytes, the console's own, from system data)", file, p, n - 8);
    return f;
}
static font_t font_first(const char *env, const char *file, const char *fallback) {
    char buf[1024]; const char *dir = getenv("DM_FONT_DIR"), *c[3] = {getenv(env), NULL, fallback};
    if (dir && *dir) { snprintf(buf, sizeof buf, "%s/%s", dir, file); c[1] = buf; }
    for (int i = 0; i < 3; i++) {
        if (!c[i] || !*c[i]) continue;
        font_t f = font_map(c[i]); if (f.p) { LOG("shared font (%s): %s (%zu bytes, BFTTF 'decrypted' header + TTF as is)", file, c[i], f.n - 8); return f; }
    }
    return (font_t){0};
}
static pthread_mutex_t font_mu = PTHREAD_MUTEX_INITIALIZER;
static font_t std_f, ext_f, reg_f[4];
// SharedFontType 1-4, in that order (switchbrew FontChineseSimplified / FontChineseTraditional / FontKorean). Both simplified faces live in the one title
static const struct { unsigned long long title; const char *file; } font_regional[4] = {
    { 0x0100000000000814ull, "nintendo_udsg-r_org_zh-cn_003.bfttf" },
    { 0x0100000000000814ull, "nintendo_udsg-r_ext_zh-cn_003.bfttf" },
    { 0x0100000000000813ull, "nintendo_udjxh-db_zh-tw_003.bfttf" },
    { 0x0100000000000812ull, "nintendo_udsg-r_ko_003.bfttf" },
};
static font_t font_get(int type) {
    static int std_done, ext_done, reg_done[4];
    pthread_mutex_lock(&font_mu);
    if (!std_done) { std_done = 1;
                     // the player's explicit choice first (DM_SHARED_FONT, a font with Chinese or Korean), then the console's own font from system data, then the platform's stand-in
                     std_f = font_first("DM_SHARED_FONT", "standard.ttf", NULL);
                     if (!std_f.p) std_f = font_sysdata(0x0100000000000811ull, "nintendo_udsg-r_std_003.bfttf");
#ifdef __ANDROID__
                     // Android's own Latin font, which every app can read (a static TTF first: Roboto-Regular.ttf is a variable font). Without a standard font Unpacking's notes
                     // screen (the button at the top left of a room) waited for it for good: the game froze at the "[RED] cannot open the standard shared font" line
                     if (!std_f.p) std_f = font_first("DM_SHARED_FONT", "standard.ttf", "/system/fonts/RobotoStatic-Regular.ttf");
                     if (!std_f.p) std_f = font_first("DM_SHARED_FONT", "standard.ttf", "/system/fonts/Roboto-Regular.ttf");
#else
                     if (!std_f.p) std_f = font_first("DM_SHARED_FONT", "standard.ttf", "/System/Library/Fonts/Supplemental/Arial Unicode.ttf");
#endif
                     if (!std_f.p) LOG("[RED] cannot open the standard shared font (point DM_SHARED_FONT or DM_FONT_DIR/standard.ttf at a TTF)"); }
    // the console's own extension font first: DM_SHARED_FONT_EXT is porter's generated stand-in, never a player's choice (the stand-in is still used without system data)
    if (type == 5 && !ext_done) { ext_done = 1; ext_f = font_sysdata(0x0100000000000810ull, "nintendo_ext_003.bfttf");
                                  if (!ext_f.p) ext_f = font_first("DM_SHARED_FONT_EXT", "nintendo_ext.ttf", NULL);
                                  if (!ext_f.p) LOG("[YELLOW] Nintendo extended shared font missing (dm/tools/make_ext_font.py generates nintendo_ext.ttf): button icons will be drawn as '?'"); }
    // a missing regional file aliases the standard font (one buffer, so LoadFont still recognises the base). DM_SHARED_FONT already chose that face for types 0-4
    if (type >= 1 && type <= 4 && !reg_done[type - 1]) {
        int i = type - 1; const char *choice = getenv("DM_SHARED_FONT"); reg_done[i] = 1;
        if (choice && *choice) reg_f[i] = std_f;
        else { reg_f[i] = font_sysdata(font_regional[i].title, font_regional[i].file); if (!reg_f[i].p) reg_f[i] = std_f; }
    }
    font_t f = (type == 5 && ext_f.p) ? ext_f : (type >= 1 && type <= 4) ? reg_f[type - 1] : std_f;
    pthread_mutex_unlock(&font_mu);
    return f;
}
// ScalableFontEngine::LoadFont takes the TTF itself, so a game that imports Decode (and gets the header, font_skip below) but hands the address straight to LoadFont gets it past the header:
//   The Legend of Zelda: Echoes of Wisdom (1.1.0, SDK 20.5.1) records shared fonts as type 0, calls no Decode for them, and with the header LoadFont failed with 403 and SetFont with 301 on every font,
//   every glyph lookup then returned null and main+0x8b37c crashed at address 0x38 (GitHub PR #55). Only the host's own BFTTF bases qualify; Decode's result (base + 8), game-owned font data and NULL pass as is.
static const void *font_payload(const void *p) {
    pthread_mutex_lock(&font_mu);
    int own = p && (p == std_f.p || p == ext_f.p);
    if (p && !own) for (int i = 0; i < 4; i++) if (p == reg_f[i].p) { own = 1; break; }
    const void *r = own ? (const uint8_t *)p + 8 : p;
    pthread_mutex_unlock(&font_mu);
    return r;
}
static uint32_t (*font_load)(void *, char *, const void *, unsigned, unsigned);
static pthread_once_t font_load_once = PTHREAD_ONCE_INIT;
static void font_load_init(void) {
    font_load = guest_sym("_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj");
    if (!font_load) die("ScalableFontEngine::LoadFont not found in the guest");
}
HLE_FORCE("_ZN2nn6fontll18ScalableFontEngine8LoadFontEPcPKvjj", "shared font BFTTF allocation base → TTF payload; parsing and errors stay in the SDK", uint32_t, h_font_LoadFont, void *self, char *name, const void *data, unsigned index, unsigned capacity) {
    pthread_once(&font_load_once, font_load_init);
    return font_load(self, name, font_payload(data), index, capacity);
}
// The address points straight at the TTF (past the 8-byte header) and the size excludes the header, except for a game on SDK 11 or later whose main imports ScalableFontEngineHelper::Decode
//   (dm_sdk_major, dm_main_imports; the profile's shared_font overrides). Super Mario 3D World + Bowser's Fury (SDK 10) records shared fonts as type 0 (main+0x975658), calls no Decode and hands the address
//   as is to ScalableFontEngine::LoadFont; with the header LoadFont fails with error 403 and SetFont with 301, every lookup of the "?" glyph then misses, and main+0x6c73c0 crashes on a null pointer.
//   Odyssey (7), Link's Awakening (8), Age of Calamity (9) and Three Houses (6) take it the same way. Unity's player hands the address and size of every type straight to FreeType's FT_New_Memory_Face
//   (Patrick's Parabox, SDK 13, Unity 2020.3: main+0x2390b0 maps its OS font names Switch_Font_STD … Switch_Font_NIN_Extended to types 0-5, then main+0x23b2e0), as libnx homebrew does with the same pl offsets;
//   with the header every face failed, so text the game's own font lacks (the Japanese, Korean and Chinese names in its language menu) drew nothing. Its main imports no Decode, as none of the Unity games'
//   does (Engage, Ace Attorney Investigations Collection, Brain Memory Training Academy); Wonder, Breath of the Wild, Tears of the Kingdom and Pokémon Legends: Z-A import it and pass the header to it
static size_t font_skip(void) {
    static int skip = -1;
    if (skip < 0) {
#ifdef DM_GAME_SHARED_FONT_TTF
        skip = DM_GAME_SHARED_FONT_TTF ? 8 : 0; LOG("shared font: %s (game profile shared_font)", skip ? "the TTF itself" : "BFTTF header + TTF");
#else
        int m = dm_sdk_major(), dec = dm_main_imports("_ZN2nn6fontll24ScalableFontEngineHelper6Decode"); skip = DM_SDK_OLD(m) || !dec ? 8 : 0;
        LOG("shared font: %s (SDK %d, main %s ScalableFontEngineHelper::Decode)", skip ? "the TTF itself" : "BFTTF header + TTF", m, dec ? "imports" : "does not import");
#endif
    }
    return (size_t)skip;
}
HLE_FORCE("_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", "shared font load state: loaded (1)", int, h_pl_LoadState, int type) { return font_get(type).p ? 1 : 0; }
HLE_FORCE("_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", "shared font address → BFTTF header (archive shared_font ttf: the TTF itself)", const void *, h_pl_Addr, int type) { const uint8_t *p = font_get(type).p; return p ? p + font_skip() : NULL; }
HLE_FORCE("_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", "shared font size → 8-byte header + stand-in font file size (archive shared_font ttf: without the header)", size_t, h_pl_Size, int type) { font_t f = font_get(type); return f.p ? f.n - font_skip() : 0; }
// Every shared font at once (Rhythm Heaven Groove, SDK 21): the SDK asks the pl service for GetSharedFontInOrderOfPriority and, when the fonts are loaded, fills min(count, max) SharedFontData {u32 type; const void *address; size_t size}
//   (0x18 bytes) with the shared memory base + each font's offset (sdk+0x40f270), then returns whether they are loaded; the game retries every 10 ms until they are (main+0x501f04). The service's offsets point past each font's 8-byte
//   BFTTF header, and the game hands each address straight to ScalableFontEngine::LoadFont (main+0x501ff0), so this always gives the TTF itself, whatever the profile's shared_font. Unhooked, the SDK opens the pl service and aborts
//   in nn::sm::Initialize. All six types in their numeric order, whatever the language, as the pl service reimplementations do; a missing regional file, or DM_SHARED_FONT, makes that type the standard font
typedef struct { uint32_t type, pad; const void *address; size_t size; } pl_font_data_t;
HLE_FORCE("_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE", "every shared font: the stand-in TTFs (past the BFTTF header), types 0-5 in order", unsigned, h_pl_GetSharedFont, int *count, pl_font_data_t *out, int max, uint64_t lang) {
    (void)lang; int n = 0;
    for (int t = 0; t < 6; t++) {
        font_t f = font_get(t); if (!f.p) continue;
        if (n < max) out[n] = (pl_font_data_t){ (uint32_t)t, 0, f.p + 8, f.n - 8 };
        n++;
    }
    *count = n; return n > 0;
}
// Whether running on a Switch 2 (codename Ounce) (returns bool): the host reports false, as a Switch 1. Mario 1.2.1 uses it to decide whether to count add-on content (the upgrade pack) and suggest the Switch 2 Edition
HLE_FORCE("_ZN2nn2pl16IsRunningOnOunceEv", "running on Switch 2: no", unsigned, h_pl_IsOunce, void) { return 0; }
// The Legend of Zelda: Breath of the Wild (SDK 20): asks for the shared fonts to be loaded before querying their state; the host's stand-in fonts are there on demand. VR mode (the Labo VR goggles): the host never enters VR; the query is always false, entering / leaving is a no-op
HLE_FORCE("_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE", "request shared font load; the stand-in font is always available, no-op", void, h_pl_ReqLoad, int type) { (void)type; }
HLE_FORCE("_ZN2nn2pl8IsVrModeEv", "VR mode: no", unsigned, h_pl_IsVr, void) { return 0; }
HLE_FORCE("_ZN2nn2pl11BeginVrModeEv", "enter VR mode (through am); the host does not", void, h_pl_BeginVr, void) { LOG("pl::BeginVrMode (the host does not enter VR)"); }
HLE_FORCE("_ZN2nn2pl9EndVrModeEv", "leave VR mode (through am)", void, h_pl_EndVr, void) {}

// ---------- ec: shop applet (the upgrade-to-Switch-2-Edition page) ----------
// The shop is out of scope: no-op. The game does not look at the return value (both overloads are handled as returning nothing)
HLE_FORCE("_ZN2nn2ec40ShowShopApplicationInformationForUpgradeENS0_14UpgradeEditionE", "shop upgrade page, out of scope; no-op", void, h_ec_ShowUpg, int ed) { LOG("ec::ShowShopApplicationInformationForUpgrade(%d) (cut)", ed); }
HLE_FORCE("_ZN2nn2ec40ShowShopApplicationInformationForUpgradeENS0_14UpgradeEditionERKNS_7account10UserHandleE", "shop upgrade page (given user), out of scope; no-op", void, h_ec_ShowUpgU, int ed, const void *user) { (void)user; LOG("ec::ShowShopApplicationInformationForUpgrade(%d, user) (cut)", ed); }

// ---------- nfc: the NFC library beside nfp ----------
// A game can call nn::nfc itself next to nn::nfp (Hyrule Warriors: Definitive Edition, on entering amiibo); left in the SDK, nfc::Initialize connects to nfc:user, which the host lacks → abort.
// Without an amiibo on the reader the host answers NFC switched off; once an amiibo file is on it (DM_AMIIBO, or a DM_CTL "amiibo <file>" line) IsNfcEnabled answers true so the game can try reading it.
static _Atomic int g_nfc_state;   // 0 uninitialized, 1 initialized
static void nfp_env_scan(int next);
uint32_t hle_hid_connected_npad(void);
int dm_amiibo_name(char *out, size_t cap);
HLE_FORCE("_ZN2nn3nfc10InitializeEv", "NFC library init; the host has no physical NFC reader", void, h_nfc_Init, void) {
    atomic_store(&g_nfc_state, 1); LOG("nfc::Initialize: no physical NFC reader (virtual amiibo via DM_AMIIBO or DM_CTL)");
}
HLE_FORCE("_ZN2nn3nfc8FinalizeEv", "NFC library finalize; no service session to close", void, h_nfc_Fini, void) { atomic_store(&g_nfc_state, 0); }
HLE_FORCE("_ZN2nn3nfc8GetStateEv", "NFC library state: uninitialized (0) / initialized (1)", int, h_nfc_LibState, void) { return atomic_load(&g_nfc_state); }
HLE_FORCE("_ZN2nn3nfc12IsNfcEnabledEv", "NFC switched on or off (returns bool): on when an amiibo file is on the reader, else off", unsigned, h_nfc_Enabled, void) {
    nfp_env_scan(0); return (unsigned)dm_amiibo_name(NULL, 0);
}
// The rest of nn::nfc (Ultra Kaiju Monster Rancher's "Memory Boards" scan transit cards and ID cards with it) stays without a device: the library starts, lists no device, so a game that
//   scans offers no scan; nothing that needs a device or a tag can be reached. Only a game that imports nn::nfc is touched (nn::nfp, the amiibo library, is below).
HLE_FORCE("_ZN2nn3nfc11ListDevicesEPNS0_12DeviceHandleEPii", "NFC device list: none", Result, h_nfc_List, void *out, int *n, int max) { (void)out; (void)max; *n = 0; return RES_OK; }
HLE_FORCE("_ZN2nn3nfc29AttachAvailabilityChangeEventEPNS_2os15SystemEventTypeE", "NFC availability change event; bound to a kernel event, never signalled", void, h_nfc_AttachAvail, void *ev) { hle_bind_system_event(ev, 0); }
HLE_FORCE("_ZN2nn3nfc19AttachActivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "tag placed event; bound to a kernel event, never signalled", Result, h_nfc_AttachAct, void *ev, const void *h) { (void)h; hle_bind_system_event(ev, 0); return RES_OK; }
HLE_FORCE("_ZN2nn3nfc21AttachDeactivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "tag removed event; bound to a kernel event, never signalled", Result, h_nfc_AttachDeact, void *ev, const void *h) { (void)h; hle_bind_system_event(ev, 0); return RES_OK; }
HLE_FORCE("_ZN2nn3nfc9GetNpadIdEPjRKNS0_12DeviceHandleE", "controller the NFC device is on: the one connected now", Result, h_nfc_NpadId, uint32_t *out, const void *h) { (void)h; *out = hle_hid_connected_npad(); return RES_OK; }
HLE_FORCE("_ZN2nn3nfc14GetDeviceStateERKNS0_12DeviceHandleE", "device state: none (0)", int, h_nfc_State, const void *h) { (void)h; return 0; }
HLE_FORCE("_ZN2nn3nfc14StartDetectionERKNS0_12DeviceHandleENS0_11NfcProtocolE", "start tag detection: no device", Result, h_nfc_Start, const void *h, int proto) { (void)h; (void)proto; return RES_FAIL; }
HLE_FORCE("_ZN2nn3nfc13StopDetectionERKNS0_12DeviceHandleE", "stop tag detection: no device", Result, h_nfc_Stop, const void *h) { (void)h; return RES_FAIL; }
HLE_FORCE("_ZN2nn3nfc10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE", "tag info: no tag", Result, h_nfc_TagInfo, void *out, const void *h) { (void)out; (void)h; return RES_FAIL; }
HLE_FORCE("_ZN2nn3nfc22KeepPassThroughSessionERKNS0_12DeviceHandleE", "pass-through session: no device", Result, h_nfc_Keep, const void *h) { (void)h; return RES_FAIL; }
HLE_FORCE("_ZN2nn3nfc25ReleasePassThroughSessionERKNS0_12DeviceHandleE", "pass-through session: no device", Result, h_nfc_Release, const void *h) { (void)h; return RES_FAIL; }
HLE_FORCE("_ZN2nn3nfc24SendCommandByPassThroughEPvPmRKNS0_12DeviceHandleEPKvmmNS_8TimeSpanE", "pass-through command: no device", Result, h_nfc_Send, void *rsp, uint64_t *rsz, const void *h, const void *cmd, uint64_t csz, uint64_t rmax, int64_t t) { (void)rsp; (void)h; (void)cmd; (void)csz; (void)rmax; (void)t; if (rsz) *rsz = 0; return RES_FAIL; }

// ---------- nfp: amiibo ----------
// From Mario 1.2.1 the game initializes nfp at boot (v0 did not use it). The real SDK would connect to the sm: service, which the host lacks → abort, so the whole family is taken over.
// The host has no NFC reader: it reports one NFC device on the currently connected controller (same as hle_hid.c). With no amiibo file on the reader its detection finds no tag, as real
// hardware with no amiibo at hand: the game's "touch an amiibo" screen appears as usual and cancelling leaves it, and operations that need a tag return "tag not found".
// A virtual amiibo is a raw NTAG215 dump (.bin, 540 bytes), put on the reader by dm_amiibo_scan from DM_AMIIBO (Android: a file in the app's folder, named in env.txt; or a folder of them, one
// per visit, see nfp_env_scan) or a DM_CTL "amiibo <file>" line. Its UID, model block and write counter are plain and answered as they are. The owner, nickname and application area are encrypted with keys the host does not have: the host answers a
// registered amiibo owned by the default Mii, and keeps each amiibo's application area in <DM_ROOT>/host/amiibo/<UID>.area (empty until a game creates it, committed only by Create / Recreate / Flush).
// GetState is the library's own state, as on Horizon: 0 until Initialize, 1 until Finalize (answering 1 before Initialize made some games skip attaching their events).
// Ported from nxnative's hle_sdk16.c (seedds/nxnative d432e804). Differences: the activate / deactivate events are signalled through hle_signal_bound_system_event (the binding handles
// nxnative keeps do not exist here); the UID is the dump's bytes 0, 1, 2 and 4, 5, 6, 7 (byte 3 is the BCC0 check byte between the two halves of an NTAG215's 7-byte UID); and a DM_AMIIBO file stays on the reader: every
// detection that finds nothing on it reads the file again, as a figure left on the NFC touchpoint is found again (a replaced file is picked up by the next detection).
#define NFP_RES(d) (115u | (uint32_t)(d) << 9)   // module 115 (nfp)
#define NFP_RES_WRONG_AREA_SIZE  NFP_RES(68)
#define NFP_RES_WRONG_STATE      NFP_RES(73)
#define NFP_RES_WRITE_FAILED     NFP_RES(88)
#define NFP_RES_TAG_NOT_FOUND    NFP_RES(97)
#define NFP_RES_AREA_NOT_CREATED NFP_RES(128)
#define NFP_RES_WRONG_AREA_ID    NFP_RES(152)
#define NFP_RES_AREA_EXISTS      NFP_RES(168)
enum { NFP_STATE_INIT = 0, NFP_STATE_SEARCH = 1, NFP_STATE_FOUND = 2, NFP_STATE_REMOVED = 3, NFP_STATE_MOUNTED = 4 };
#define NFP_AREA_SIZE 0xD8u
typedef struct { uint32_t id; uint8_t reserved[4]; } NfpDeviceHandle;
#define NFP_DEVICE_ID 0x4e465030u   // 'NFP0'
static pthread_mutex_t g_nfp_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_nfp_state;
static _Atomic int g_nfp_lib;   // the library state GetState answers: 0 uninitialized, 1 initialized
static struct {
    int present; char name[128]; uint8_t dump[0x60];
    int area_made, area_open, area_dirty; uint32_t area_id; uint8_t area[NFP_AREA_SIZE];
} g_tag;
static void *g_nfp_ev_on, *g_nfp_ev_off;   // the game's tag placed / removed SystemEvents (AttachActivateEvent / AttachDeactivateEvent), signalled through their kernel event binding
uint32_t hle_hid_connected_npad(void);
__attribute__((weak)) void dm_mii_default_charinfo(void *out) { memset(out, 0, 0x58); }   // hle_mii.c defines it; standalone host tests get a zeroed fallback
__attribute__((weak)) int hle_signal_bound_system_event(void *g) { (void)g; return 0; }  // hle_thread.c defines it

// The UID is the dump's bytes 0, 1, 2 and 4, 5, 6, 7: byte 3 is the BCC0 check byte (the XOR of bytes 0..2), which is not part of the UID
static void nfp_uid(uint8_t uid[7]) {
    static const uint8_t at[7] = {0, 1, 2, 4, 5, 6, 7};
    for (int i = 0; i < 7; i++) uid[i] = g_tag.dump[at[i]];
}
static const char *nfp_area_dir(char *buf, size_t n) {   // DM_AMIIBO_DIR names the folder; else under DM_ROOT (the Android app's files folder), as the other host work files
    const char *e = getenv("DM_AMIIBO_DIR"); if (e && *e) { snprintf(buf, n, "%s", e); return buf; }
    const char *r = getenv("DM_ROOT"), *h = getenv("HOME");
    snprintf(buf, n, "%s%s/host/amiibo", r && *r ? r : h && *h ? h : "/tmp", r && *r ? "" : "/dm-work");
    return buf;
}
static int nfp_area_path(char *out, size_t n, int create_dirs) {
    char dir[1024]; nfp_area_dir(dir, sizeof dir);
    uint8_t u[7]; nfp_uid(u);
    int k = snprintf(out, n, "%s/%02X%02X%02X%02X%02X%02X%02X.area", dir, u[0], u[1], u[2], u[3], u[4], u[5], u[6]);
    if (k < 0 || (size_t)k >= n) return 0;
    if (create_dirs) for (char *s = out + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(out, 0755); *s = '/'; }   // an existing folder's error is ignored
    return 1;
}
static void nfp_area_load(void) {
    g_tag.area_made = g_tag.area_open = g_tag.area_dirty = 0; g_tag.area_id = 0; memset(g_tag.area, 0, sizeof g_tag.area);
    char p[1100]; uint8_t raw[4 + NFP_AREA_SIZE];
    if (!nfp_area_path(p, sizeof p, 0)) return;
    FILE *f = fopen(p, "rb");
    if (!f) return;
    if (fread(raw, 1, sizeof raw, f) == sizeof raw) { memcpy(&g_tag.area_id, raw, 4); memcpy(g_tag.area, raw + 4, NFP_AREA_SIZE); g_tag.area_made = 1; }
    fclose(f);
}
static int nfp_area_save(void) {
    char p[1100], tmp[1110]; uint8_t raw[4 + NFP_AREA_SIZE];
    if (!nfp_area_path(p, sizeof p, 1) || snprintf(tmp, sizeof tmp, "%s.tmp", p) >= (int)sizeof tmp) {
        LOG("[RED] nfp: amiibo area path too long: kept for this run only"); return -1;
    }
    memcpy(raw, &g_tag.area_id, 4); memcpy(raw + 4, g_tag.area, NFP_AREA_SIZE);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(raw, 1, sizeof raw, f) == sizeof raw;
    if (f && fclose(f)) ok = 0;
    if (ok && rename(tmp, p)) ok = 0;
    if (!ok) { unlink(tmp); LOG("[RED] nfp: cannot write %s: %s", p, strerror(errno)); return -1; }
    g_tag.area_dirty = 0; return 0;
}

int dm_amiibo_scan(const char *path) {
    if (!path || !*path) return 0;
    uint8_t raw[0x60]; FILE *f = fopen(path, "rb");
    size_t n = f ? fread(raw, 1, sizeof raw, f) : 0; long size = 0;
    if (f) { fseek(f, 0, SEEK_END); size = ftell(f); fclose(f); }
    if (n != sizeof raw || size < 520 || size > 4096 || raw[0x0C] != 0xF1 || raw[0x0D] != 0x10 || raw[0x0E] != 0xFF || raw[0x0F] != 0xEE || raw[0x5B] != 0x02) {
        LOG("[RED] nfp: %s is not an amiibo dump (a raw NTAG215 image of 520 to 4096 bytes)", path); return 0;
    }
    void *ev = NULL;
    pthread_mutex_lock(&g_nfp_mu);
    if (g_nfp_state == NFP_STATE_FOUND || g_nfp_state == NFP_STATE_MOUNTED) {
        LOG("nfp: %s ignored: %s is still active on the reader (remove it or wait for the game to finish)", path, g_tag.name);
        pthread_mutex_unlock(&g_nfp_mu); return -1;
    }
    memcpy(g_tag.dump, raw, sizeof raw); g_tag.present = 1;
    const char *base = strrchr(path, '/'); snprintf(g_tag.name, sizeof g_tag.name, "%s", base ? base + 1 : path);
    char *dot = strrchr(g_tag.name, '.'); if (dot) *dot = 0;
    nfp_area_load();
    LOG("nfp: amiibo %s on the reader (model %02x%02x%02x%02x %02x%02x%02x%02x%s)", g_tag.name, raw[0x54], raw[0x55], raw[0x56], raw[0x57], raw[0x58], raw[0x59], raw[0x5A], raw[0x5B],
        g_tag.area_made ? ", with a saved application area" : "");
    if (g_nfp_state == NFP_STATE_SEARCH || g_nfp_state == NFP_STATE_REMOVED) {
        g_nfp_state = NFP_STATE_FOUND; ev = g_nfp_ev_on;
        LOG("nfp: amiibo %s found by the game", g_tag.name);
    }
    pthread_mutex_unlock(&g_nfp_mu);
    if (ev) hle_signal_bound_system_event(ev);
    return 1;
}
void dm_amiibo_remove(void) {
    void *ev = NULL;
    pthread_mutex_lock(&g_nfp_mu);
    if (g_tag.present) {
        g_tag.present = 0; g_tag.area_open = 0; g_tag.area_dirty = 0;
        LOG("nfp: amiibo %s taken off the reader", g_tag.name);
        if (g_nfp_state == NFP_STATE_FOUND || g_nfp_state == NFP_STATE_MOUNTED) { g_nfp_state = NFP_STATE_REMOVED; ev = g_nfp_ev_off; }
    }
    pthread_mutex_unlock(&g_nfp_mu);
    if (ev) hle_signal_bound_system_event(ev);
}
int dm_amiibo_name(char *out, size_t cap) {
    pthread_mutex_lock(&g_nfp_mu);
    int have = g_tag.present;
    if (out && cap) { if (have) snprintf(out, cap, "%s", g_tag.name); else out[0] = 0; }
    pthread_mutex_unlock(&g_nfp_mu);
    return have;
}
// DM_AMIIBO=<file>: read while nothing is on the reader (at Initialize, at IsNfcEnabled, and at every StartDetection that finds nothing). A file that is not an amiibo dump is said once.
// DM_AMIIBO=<folder>: its .bin files in name order go on the reader one per visit. nfp::Initialize takes the next one (wrapping around; a figure left from the last visit is lifted
//   first) and the other reads repeat that one, so a game that initializes nfp on entering its amiibo screen and reads each amiibo once a day (Mario + Rabbids Kingdom Battle)
//   unlocks them one after another without a file change. A game that initializes nfp once keeps the first, as with one figure on the touchpoint.
static char g_nfp_broken[1100];   // the file last found not to be an amiibo dump: said once, not read again
static int g_nfp_pick = -1;       // folder mode: the file Initialize chose last (-1 none yet)
static int nfp_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
// The file to read: DM_AMIIBO itself, or in folder mode the next .bin (next) or the one chosen last; 0 when there is none
static int nfp_env_pick(int next, char *out, size_t n) {
    const char *e = getenv("DM_AMIIBO");
    if (!e || !*e) return 0;
    struct stat st;
    if (stat(e, &st) || !S_ISDIR(st.st_mode)) { if (strlen(e) >= n) return 0; strcpy(out, e); return 1; }
    if (!next && g_nfp_pick < 0) return 0;
    DIR *d = opendir(e); if (!d) return 0;
    char **names = NULL; int count = 0, cap = 0;
    for (struct dirent *de; (de = readdir(d));) {
        size_t l = strlen(de->d_name);
        if (l < 5 || strcasecmp(de->d_name + l - 4, ".bin")) continue;
        if (count == cap) { int c = cap ? cap * 2 : 64; char **m = realloc(names, c * sizeof *m); if (!m) break; names = m; cap = c; }
        if ((names[count] = strdup(de->d_name))) count++;
    }
    closedir(d);
    int ok = 0;
    if (count) {
        qsort(names, count, sizeof *names, nfp_cmp);
        g_nfp_pick = next ? (g_nfp_pick + 1) % count : g_nfp_pick % count;
        ok = snprintf(out, n, "%s/%s", e, names[g_nfp_pick]) < (int)n;
    }
    for (int i = 0; i < count; i++) free(names[i]);
    free(names);
    return ok;
}
static void nfp_env_scan(int next) {
    char pick[1100];
    if (!nfp_env_pick(next, pick, sizeof pick) || !strcmp(pick, g_nfp_broken)) return;
    pthread_mutex_lock(&g_nfp_mu);
    int busy = g_tag.present || g_nfp_state == NFP_STATE_FOUND || g_nfp_state == NFP_STATE_MOUNTED;
    pthread_mutex_unlock(&g_nfp_mu);
    if (busy && !next) return;   // the figure on the reader stays
    if (busy) dm_amiibo_remove();   // folder mode, a new visit: the last visit's figure is lifted for the next one
    if (dm_amiibo_scan(pick) == 0) snprintf(g_nfp_broken, sizeof g_nfp_broken, "%s", pick);
}

static Result nfp_no_tag(const char *what) {
    static _Atomic int logged; if (!atomic_exchange(&logged, 1)) LOG("nfp: %s and other operations that need an amiibo tag → no tag found (none is on the reader)", what);
    return NFP_RES_TAG_NOT_FOUND;
}
// 0 with the lock held when the tag is there (and mounted, if asked); else the result to return, the lock released
static Result nfp_need(const char *what, int mounted) {
    pthread_mutex_lock(&g_nfp_mu);
    int have = g_nfp_state == NFP_STATE_FOUND || g_nfp_state == NFP_STATE_MOUNTED;
    if (have && (!mounted || g_nfp_state == NFP_STATE_MOUNTED)) return RES_OK;
    pthread_mutex_unlock(&g_nfp_mu);
    return have ? NFP_RES_WRONG_STATE : nfp_no_tag(what);
}
static void nfp_today(uint8_t *out) {
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    uint16_t y = (uint16_t)(tm.tm_year + 1900); memcpy(out, &y, 2); out[2] = (uint8_t)(tm.tm_mon + 1); out[3] = (uint8_t)tm.tm_mday;
}
// RegisterInfo: the owner's CharInfo (0x58), the last write date (4 bytes), then the nickname as UTF-8 (char[41])
static void nfp_register_info(uint8_t *out) {
    memset(out, 0, 0x100); dm_mii_default_charinfo(out); nfp_today(out + 0x58);
    static const char name[] = "nx2android";
    memcpy(out + 0x5C, name, sizeof name - 1);   // (out was zeroed above: the nickname ends in a zero)
}

HLE_FORCE("_ZN2nn3nfp10InitializeEv", "amiibo library init; the host has one NFC device, which finds the amiibo file on the reader", void, h_nfp_Init, void) {
    atomic_store(&g_nfp_lib, 1); LOG("nfp::Initialize: one NFC device, which finds the amiibo file on the reader (DM_AMIIBO)");
    nfp_env_scan(1);
}
HLE_FORCE("_ZN2nn3nfp29AttachAvailabilityChangeEventEPNS_2os15SystemEventTypeE", "NFC availability change event; bound to a kernel event, never signalled", void, h_nfp_AttachAvail, void *ev) { hle_bind_system_event(ev, 0); }
HLE_FORCE("_ZN2nn3nfp11ListDevicesEPNS0_12DeviceHandleEPii", "NFC device list: one device", Result, h_nfp_List, NfpDeviceHandle *out, int *n, int max) {
    *n = 0; if (max >= 1) { memset(&out[0], 0, sizeof out[0]); out[0].id = NFP_DEVICE_ID; *n = 1; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp9GetNpadIdEPjRKNS0_12DeviceHandleE", "controller the NFC device is on: the one connected now", Result, h_nfp_NpadId, uint32_t *out, const NfpDeviceHandle *h) { (void)h; *out = hle_hid_connected_npad(); return RES_OK; }
HLE_FORCE("_ZN2nn3nfp14StartDetectionERKNS0_12DeviceHandleE", "start tag detection: finds the amiibo file on the reader, if one is there", Result, h_nfp_Start, const NfpDeviceHandle *h) { (void)h;
    nfp_env_scan(0);
    void *ev = NULL;
    pthread_mutex_lock(&g_nfp_mu);
    g_nfp_state = NFP_STATE_SEARCH; g_tag.area_open = 0;
    if (g_tag.present) { g_nfp_state = NFP_STATE_FOUND; ev = g_nfp_ev_on; LOG("nfp: amiibo %s found by the game", g_tag.name); }
    pthread_mutex_unlock(&g_nfp_mu);
    if (ev) hle_signal_bound_system_event(ev);
    return RES_OK;
}
// A detection that found the amiibo ends with it (the figure is lifted off): the next detection reads the DM_AMIIBO file again, or waits for a DM_CTL "amiibo <file>" line
HLE_FORCE("_ZN2nn3nfp13StopDetectionERKNS0_12DeviceHandleE", "stop tag detection", Result, h_nfp_Stop, const NfpDeviceHandle *h) { (void)h;
    pthread_mutex_lock(&g_nfp_mu);
    if (g_nfp_state >= NFP_STATE_FOUND && g_tag.present) g_tag.present = 0;
    g_nfp_state = NFP_STATE_INIT; g_tag.area_open = 0; g_tag.area_dirty = 0;
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp14GetDeviceStateERKNS0_12DeviceHandleE", "device state: initialized / searching / tag found / removed / mounted", int, h_nfp_State, const NfpDeviceHandle *h) { (void)h;
    pthread_mutex_lock(&g_nfp_mu); int s = g_nfp_state; pthread_mutex_unlock(&g_nfp_mu); return s;
}
HLE_FORCE("_ZN2nn3nfp10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE", "tag info: the dump's UID, an NFC-A type 2 tag", Result, h_nfp_TagInfo, uint8_t *out, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("GetTagInfo", 0); if (r) return r;
    memset(out, 0, 0x58); nfp_uid(out); out[0x0A] = 7; uint32_t protocol = 1, type = 2; memcpy(out + 0x20, &protocol, 4); memcpy(out + 0x24, &type, 4);
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
// ModelInfo from the tag's model block (character ID 2 bytes, variant, figure type, model number big-endian, series): +0 character ID as on the tag, +2 variant, +3 series,
// +4 model number byte-swapped to the console's order, +6 figure type (libnx NfpModelInfo; Mario Kart 8 Deluxe reads +3 for the series)
HLE_FORCE("_ZN2nn3nfp12GetModelInfoEPNS0_9ModelInfoERKNS0_12DeviceHandleE", "model info: the dump's model block", Result, h_nfp_ModelInfo, uint8_t *out, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("GetModelInfo", 1); if (r) return r;
    const uint8_t *m = g_tag.dump + 0x54;
    memset(out, 0, 0x40); memcpy(out, m, 3); out[3] = m[6]; out[4] = m[5]; out[5] = m[4]; out[6] = m[3];
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
static Result nfp_mount(void) {
    Result r = nfp_need("Mount", 0); if (r) return r;
    g_nfp_state = NFP_STATE_MOUNTED; g_tag.area_open = 0;
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeENS0_11MountTargetE", "mount the amiibo on the reader", Result, h_nfp_Mount, const NfpDeviceHandle *h, int model, int target) { (void)h; (void)model; (void)target; return nfp_mount(); }
// The tag placed / removed events: bound to a kernel event, signalled when the amiibo file is found or taken off (unbound, the SDK's code reads a null pointer at sdk+0x3f2a78)
HLE_FORCE("_ZN2nn3nfp19AttachActivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "tag placed event: signalled when the amiibo on the reader is found", Result, h_nfp_AttachAct, void *ev, const NfpDeviceHandle *h) { (void)h;
    hle_bind_system_event(ev, 0); pthread_mutex_lock(&g_nfp_mu); g_nfp_ev_on = ev; pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp21AttachDeactivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "tag removed event: signalled when the amiibo is taken off", Result, h_nfp_AttachDeact, void *ev, const NfpDeviceHandle *h) { (void)h;
    hle_bind_system_event(ev, 0); pthread_mutex_lock(&g_nfp_mu); g_nfp_ev_off = ev; pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp5MountERKNS0_12DeviceHandleENS0_9ModelTypeE", "mount the amiibo on the reader (two arguments)", Result, h_nfp_Mount2, const NfpDeviceHandle *h, int model) { (void)h; (void)model; return nfp_mount(); }
HLE_FORCE("_ZN2nn3nfp7UnmountERKNS0_12DeviceHandleE", "unmount the amiibo: it stays on the reader, unflushed area writes are dropped", Result, h_nfp_Unmount, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("Unmount", 1); if (r) return r;
    if (g_tag.area_dirty) nfp_area_load();
    g_nfp_state = NFP_STATE_FOUND; g_tag.area_open = 0;
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
// CommonInfo: last write date (encrypted on the tag: today), write counter (plain, big-endian at 0x11), version, application area size
HLE_FORCE("_ZN2nn3nfp13GetCommonInfoEPNS0_10CommonInfoERKNS0_12DeviceHandleE", "common info: the dump's write counter, today's date", Result, h_nfp_CommonInfo, uint8_t *out, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("GetCommonInfo", 1); if (r) return r;
    memset(out, 0, 0x40); nfp_today(out); out[4] = g_tag.dump[0x12]; out[5] = g_tag.dump[0x11]; uint32_t size = NFP_AREA_SIZE; memcpy(out + 8, &size, 4);
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp15GetRegisterInfoEPNS0_12RegisterInfoERKNS0_12DeviceHandleE", "register info: the default Mii as the owner (the dump's own is encrypted)", Result, h_nfp_RegInfo, uint8_t *out, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("GetRegisterInfo", 1); if (r) return r;
    nfp_register_info(out);
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp8GetStateEv", "amiibo library state: uninitialized (0) / initialized (1)", int, h_nfp_LibState, void) { return atomic_load(&g_nfp_lib); }
HLE_FORCE("_ZN2nn3nfp8FinalizeEv", "amiibo library finalize: resets device state and event bindings", void, h_nfp_Fini, void) {
    atomic_store(&g_nfp_lib, 0);
    pthread_mutex_lock(&g_nfp_mu);
    if (g_nfp_state >= NFP_STATE_FOUND) g_tag.present = 0;
    g_nfp_state = NFP_STATE_INIT; g_tag.area_open = 0; g_tag.area_dirty = 0;
    g_nfp_ev_on = NULL; g_nfp_ev_off = NULL;
    pthread_mutex_unlock(&g_nfp_mu);
}
HLE_FORCE("_ZN2nn3nfp5FlushERKNS0_12DeviceHandleE", "flush: the application area goes to its file", Result, h_nfp_Flush, const NfpDeviceHandle *h) { (void)h;
    Result r = nfp_need("Flush", 1); if (r) return r;
    if (g_tag.area_dirty && nfp_area_save()) r = NFP_RES_WRITE_FAILED;
    pthread_mutex_unlock(&g_nfp_mu); return r;
}
HLE_FORCE("_ZN2nn3nfp19OpenApplicationAreaERKNS0_12DeviceHandleEj", "open the amiibo's application area, if a game made one with this access ID", Result, h_nfp_OpenArea, const NfpDeviceHandle *h, uint32_t id) { (void)h;
    Result r = nfp_need("OpenApplicationArea", 1); if (r) return r;
    r = !g_tag.area_made ? NFP_RES_AREA_NOT_CREATED : g_tag.area_id != id ? NFP_RES_WRONG_AREA_ID : RES_OK;
    g_tag.area_open = r == RES_OK;
    LOG("nfp: OpenApplicationArea(%#x) on %s → %s", id, g_tag.name, r == RES_OK ? "opened" : g_tag.area_made ? "another game's" : "none yet (a dump's own is encrypted, the host starts each amiibo empty)");
    pthread_mutex_unlock(&g_nfp_mu); return r;
}
HLE_FORCE("_ZN2nn3nfp18GetApplicationAreaEPvPmRKNS0_12DeviceHandleEm", "read the application area", Result, h_nfp_GetArea, void *buf, uint64_t *n, const NfpDeviceHandle *h, uint64_t sz) { (void)h;
    if (n) *n = 0;
    Result r = nfp_need("GetApplicationArea", 1); if (r) return r;
    if (!g_tag.area_open) { pthread_mutex_unlock(&g_nfp_mu); return NFP_RES_AREA_NOT_CREATED; }
    if (sz > NFP_AREA_SIZE) sz = NFP_AREA_SIZE;
    if (buf && sz) memcpy(buf, g_tag.area, (size_t)sz); else sz = 0;
    if (n) *n = sz;
    pthread_mutex_unlock(&g_nfp_mu); return RES_OK;
}
HLE_FORCE("_ZN2nn3nfp18SetApplicationAreaERKNS0_12DeviceHandleEPKvm", "write the application area (committed by Flush)", Result, h_nfp_SetArea, const NfpDeviceHandle *h, const void *buf, uint64_t sz) { (void)h;
    Result r = nfp_need("SetApplicationArea", 1); if (r) return r;
    if (!g_tag.area_open) r = NFP_RES_AREA_NOT_CREATED;
    else if (sz > NFP_AREA_SIZE || (sz && !buf)) r = NFP_RES_WRONG_AREA_SIZE;
    else { memset(g_tag.area, 0, sizeof g_tag.area); if (sz) memcpy(g_tag.area, buf, (size_t)sz); g_tag.area_dirty = 1; }
    pthread_mutex_unlock(&g_nfp_mu); return r;
}
// ApplicationAreaCreateInfo: access ID (+0), initial data pointer (+8), initial data size (+0x10). The size is read as 4 bytes: an application area is at most 0xD8 bytes, so the low
// 4 bytes are the whole size if the field is 8 bytes wide, and if it is 4 bytes followed by reserved bytes no reserved byte is taken for part of the size.
static Result nfp_create_area(const uint8_t *info, int again, const char *what) {
    Result r = nfp_need(what, 1); if (r) return r;
    if (!info) { pthread_mutex_unlock(&g_nfp_mu); return NFP_RES_WRONG_AREA_SIZE; }
    uint32_t id; const void *data; uint32_t size;
    memcpy(&id, info, 4); memcpy(&data, info + 8, 8); memcpy(&size, info + 0x10, 4);
    if (g_tag.area_made && !again) r = NFP_RES_AREA_EXISTS;
    else if (size > NFP_AREA_SIZE || (size && !data)) r = NFP_RES_WRONG_AREA_SIZE;
    else {
        int old_made = g_tag.area_made, old_open = g_tag.area_open, old_dirty = g_tag.area_dirty; uint32_t old_id = g_tag.area_id; uint8_t old_area[NFP_AREA_SIZE];
        memcpy(old_area, g_tag.area, sizeof old_area);
        memset(g_tag.area, 0, sizeof g_tag.area); if (size) memcpy(g_tag.area, data, (size_t)size);
        g_tag.area_id = id; g_tag.area_made = 1; g_tag.area_open = 0; g_tag.area_dirty = 1;
        if (nfp_area_save()) {
            memcpy(g_tag.area, old_area, sizeof old_area); g_tag.area_id = old_id; g_tag.area_made = old_made; g_tag.area_open = old_open; g_tag.area_dirty = old_dirty;
            r = NFP_RES_WRITE_FAILED;
        } else LOG("nfp: %s(%#x) on %s: %llu bytes", what, id, g_tag.name, (unsigned long long)size);
    }
    pthread_mutex_unlock(&g_nfp_mu); return r;
}
HLE_FORCE("_ZN2nn3nfp21CreateApplicationAreaERKNS0_12DeviceHandleERKNS0_25ApplicationAreaCreateInfoE", "create the application area in the amiibo's file", Result, h_nfp_CreateArea, const NfpDeviceHandle *h, const uint8_t *info) { (void)h; return nfp_create_area(info, 0, "CreateApplicationArea"); }
HLE_FORCE("_ZN2nn3nfp23RecreateApplicationAreaERKNS0_12DeviceHandleERKNS0_25ApplicationAreaCreateInfoE", "replace the application area in the amiibo's file", Result, h_nfp_RecreateArea, const NfpDeviceHandle *h, const uint8_t *info) { (void)h; return nfp_create_area(info, 1, "RecreateApplicationArea"); }
HLE_FORCE("_ZN2nn3nfp7RestoreERKNS0_12DeviceHandleE", "restore tag: a dump file is never damaged", Result, h_nfp_Restore, const NfpDeviceHandle *h) { (void)h; Result r = nfp_need("Restore", 0); if (r) return r; pthread_mutex_unlock(&g_nfp_mu); return RES_OK; }
HLE_FORCE("_ZN2nn3nfp13StartRestorerEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", "amiibo restorer applet: unimplemented, no tag", Result, h_nfp_Restorer, NfpDeviceHandle *h, const void *p, const void *tag) { (void)h; (void)p; (void)tag; return nfp_no_tag("StartRestorer"); }
HLE_FORCE("_ZN2nn3nfp19StartGameDataEraserEPNS0_12DeviceHandleERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", "amiibo game data eraser applet: unimplemented, no tag", Result, h_nfp_Eraser, NfpDeviceHandle *h, const void *p, const void *tag) { (void)h; (void)p; (void)tag; return nfp_no_tag("StartGameDataEraser"); }
HLE_FORCE("_ZN2nn3nfp29StartNicknameAndOwnerSettingsEPNS0_12DeviceHandleEPbPNS0_12RegisterInfoERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoE", "amiibo nickname and owner settings applet: unimplemented, no tag", Result, h_nfp_Nick, NfpDeviceHandle *h, uint8_t *changed, void *reg, const void *p, const void *tag) { (void)h; (void)reg; (void)p; (void)tag; if (changed) *changed = 0; return nfp_no_tag("StartNicknameAndOwnerSettings"); }
HLE_FORCE("_ZN2nn3nfp29StartNicknameAndOwnerSettingsEPNS0_12DeviceHandleEPbPNS0_12RegisterInfoERKNS0_24AmiiboSettingsStartParamERKNS0_7TagInfoERKS4_", "amiibo nickname and owner settings applet (with the old register info): unimplemented, no tag", Result, h_nfp_Nick2, NfpDeviceHandle *h, uint8_t *changed, void *reg, const void *p, const void *tag, const void *old) { (void)h; (void)reg; (void)p; (void)tag; (void)old; if (changed) *changed = 0; return nfp_no_tag("StartNicknameAndOwnerSettings"); }

// ---------- vi: vsync event ----------
// The game passes a SystemEventType; after binding, a host thread fires it at 60 Hz (DM_VSYNC_HZ can change it). While the display link presents, the event follows its ticks, as a
// Switch's follows its display: Super Mario Galaxy 2 runs the Wii's VI retrace (and with it each emulated frame) on this event, and on a clock of the host's own the frames drifted
// against the screen's vsyncs, two in some display-link ticks and none in others (iPhone: about one tick in seven, a stutter the frame-rate counter showed as 50 to 60)
void dm_host_helper_qos(qos_class_t q);   // hle_thread.c
__attribute__((weak)) int mtl_link_wait_vsync(uint64_t *seen, uint64_t timeout_ns) { (void)seen; (void)timeout_ns; return 0; }   // nvn_mtl.m
static void *vsync_thread(void *ev) {
    dm_host_helper_qos(QOS_CLASS_USER_INTERACTIVE);   // the game paces frames on this event
    const char *e = getenv("DM_VSYNC_HZ"); double hz = e ? atof(e) : 60.0; if (hz <= 0) hz = 60.0;
    uint64_t period = (uint64_t)(1e9 / hz), next = now_ns() + period, seen = 0;
    for (;;) {
        if (!e && mtl_link_wait_vsync(&seen, 2 * period)) { hle_signal_system_event(ev); next = now_ns() + period; continue; }
        uint64_t t = now_ns(); if (next > t) { struct timespec ts = {(time_t)((next - t) / 1000000000ull), (long)((next - t) % 1000000000ull)}; nanosleep(&ts, NULL); }
        hle_signal_system_event(ev); next += period; if (now_ns() > next + 4 * period) next = now_ns() + period;   // do not try to catch up when far behind
    }
    return NULL;
}
// Image memory needed for an indirect layer (an applet's picture handed to the game to draw, such as the inline keyboard): on hardware it asks the vi service. Computed as linear RGBA8, 4 KB aligned (Super Mario 3D World + Bowser's Fury's inline keyboard asks for 1280x720)
HLE_FORCE("_ZN2nn2vi33GetIndirectImageMemoryRequirementEPmS1_ii", "indirect layer image memory: RGBA8 linear, 4 KB aligned", Result, h_vi_IndirectReq, size_t *size, size_t *align, int w, int h) {
    *size = ((size_t)(w > 0 ? w : 0) * (size_t)(h > 0 ? h : 0) * 4 + 0xfff) & ~(size_t)0xfff; *align = 0x1000; return RES_OK;
}
static void *g_vsync_ev[4]; static int g_nvsync; static pthread_mutex_t g_vsync_mu = PTHREAD_MUTEX_INITIALIZER;   // the events that have a thread
HLE_FORCE("_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", "vsync event: a host thread signals it at 60 Hz", Result, h_vi_VsyncEvent, void *ev, void *disp) {
    (void)disp; hle_bind_system_event(ev, 1);
    // asked again for the same event (a display opened again): its thread runs on and signals the binding by address; a second one would signal twice a period for good, and a thread stayed per call
    pthread_mutex_lock(&g_vsync_mu); int have = 0; for (int i = 0; i < g_nvsync; i++) have |= g_vsync_ev[i] == ev; if (!have && g_nvsync < (int)(sizeof g_vsync_ev / sizeof *g_vsync_ev)) g_vsync_ev[g_nvsync++] = ev; pthread_mutex_unlock(&g_vsync_mu);
    if (have) { LOG("vi::GetDisplayVsyncEvent: %p again, its host thread goes on", ev); return RES_OK; }
    pthread_t th; if (pthread_create(&th, NULL, vsync_thread, ev)) die("cannot start the vsync thread"); pthread_detach(th);
    LOG("vi::GetDisplayVsyncEvent: %p signalled by the host at 60 Hz", ev); return RES_OK;
}

// ---------- diag ----------
// The text after LogMetaData (NN_LOG) goes straight into the host log; an abort prints the call site and exits with a failure
HLE_FORCE("_ZN2nn4diag6detail7PutImplERKNS0_11LogMetaDataEPKcm", "game log → host log", void, h_diag_Put, const void *meta, const char *s, size_t n) {
    (void)meta; while (n && (s[n - 1] == '\n' || s[n - 1] == '\0')) n--; if (n) LOG("[game] %.*s", (int)n, s);
}
// Abort: report the call site (module + offset) and the guest backtrace, then exit
static void diag_abort(uint32_t res, void *lr) {
    module_t *m = module_of(lr);
    LOG("game called nn::diag abort: Result %#x, call site %s+%#llx", res, m ? m->name : "?", m ? (unsigned long long)((uint8_t *)lr - m->base) : (unsigned long long)(uintptr_t)lr);
    dm_backtrace((uint64_t)__builtin_frame_address(1));
    die("game aborted");
}
// An assert, an uncaught C++ exception or an SDK check with a message: where it came from and the message's format, whose arguments (a va_list the guest built) are not expanded
HLE_FORCE("_ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_RSt9__va_list", "game aborted (with a message)", void, h_diag_VAbort,
          const char *fn, const char *expr, const char *file, int line, const uint32_t *r, const void *info, const char *fmt, void *ap) {
    (void)info; (void)ap; LOG("[RED] abort at %s: %s (%s:%d), message format %s", fn ? fn : "?", expr ? expr : "?", file ? file : "?", line, fmt ? fmt : "?");
    diag_abort(r ? *r : 0, __builtin_return_address(0));
}
HLE_FORCE("_ZN2nn4diag6detail9AbortImplEv", "game aborted", void, h_diag_Abort0, void) { diag_abort(0, __builtin_return_address(0)); }
HLE_FORCE("_ZN2nn4diag6detail9AbortImplEPKNS_6ResultE", "game aborted (with Result)", void, h_diag_AbortR, const uint32_t *r) { diag_abort(r ? *r : 0, __builtin_return_address(0)); }
HLE_FORCE("_ZN2nn4diag12GetBacktraceEPmi", "backtrace; the host provides none (0 frames)", int, h_diag_Bt, uint64_t *out, int n) { (void)out; (void)n; return 0; }
HLE_FORCE("_ZN2nn4diag13GetSymbolNameEPcmm", "symbol name; the host provides none (empty string)", uint64_t, h_diag_SymName, char *buf, size_t n, uint64_t addr) { (void)addr; if (buf && n) buf[0] = 0; return 0; }

// ---------- settings: language enum <-> language code ----------
// On the real device MakeLanguageCode asks the settings service; the table is public and fixed (nn::settings::Language order). LanguageCode = char[8]
static const char *const k_lang_code[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl", "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans", "zh-Hant", "pt-BR"};
HLE_FORCE("_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE", "language enum vs. language code comparison (returns bool)", unsigned, h_set_LangEq, const int32_t *lang, const char *code) {
    if ((unsigned)*lang >= sizeof k_lang_code / sizeof *k_lang_code) return 0;
    return strncmp(k_lang_code[*lang], code, 8) == 0;
}
// The reversed comparison and making a code from the enum (Super Mario 3D World + Bowser's Fury, SDK 10: its first comparison in nnMain connected to the settings service)
HLE_FORCE("_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE", "language code vs. language enum comparison (returns bool)", unsigned, h_set_LangEq2, const char *code, const int32_t *lang) {
    if ((unsigned)*lang >= sizeof k_lang_code / sizeof *k_lang_code) return 0;
    return strncmp(k_lang_code[*lang], code, 8) == 0;
}
HLE_FORCE("_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE", "language enum → language code (8 bytes returned by value)", uint64_t, h_set_LangMake, int lang) {
    char code[8] = {0};
    if ((unsigned)lang < sizeof k_lang_code / sizeof *k_lang_code) strncpy(code, k_lang_code[lang], sizeof code);
    uint64_t v; memcpy(&v, code, 8); return v;
}
// Every language code the system offers, in nn::settings::Language order, as the settings service lists them; returns how many were written (Paper Mario: The Thousand-Year Door, SDK 15:
// nnMain asks for 32 and takes the index of GetDesiredLanguage's code in the list as its language, main+0x327888; the SDK's own version aborted in sm::Initialize)
HLE_FORCE("_ZN2nn8settings25GetAvailableLanguageCodesEPNS0_12LanguageCodeEi", "available language codes (the fixed system table)", int, h_set_AvailLang, char *out, int count) {
    int n = 0;
    for (; n < count && n < (int)(sizeof k_lang_code / sizeof *k_lang_code); n++) { memset(out + 8 * n, 0, 8); strncpy(out + 8 * n, k_lang_code[n], 8); }
    return n;
}
// How many codes that list holds (Catherine: Full Body, SDK 8.2.1: nnMain compares LanguageCode::Make(0 … count − 1) with GetDesiredLanguage's code and keeps the matching index,
// main+0x117590; the SDK's own version aborted in sm::Initialize)
HLE_FORCE("_ZN2nn8settings29GetAvailableLanguageCodeCountEv", "number of available language codes (the fixed system table)", int, h_set_AvailLangN, void) {
    return (int)(sizeof k_lang_code / sizeof *k_lang_code);
}

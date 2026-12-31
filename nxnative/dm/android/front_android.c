// Android port: the host front end (dm/host/front.h), in two forms.
//   dmhost executable (adb shell): headless, the guest runs on the calling thread as on the Mac without DM_WINDOW; no window, no input, no text entry.
//   libdmhost.so in the app (a NativeActivity, no Java): ANativeActivity_onCreate lays out the game's files in the app's external files folder
//   (/sdcard/Android/data/<package>/files: mods/ = the rewritten modules, RomFS/ (or env.txt's DM_ROMFS: romfs_readable), shaders.dmsv; env.txt = KEY=VALUE switches; log.txt = the log), keeps saves in
//   internal storage, and starts the host on a thread of its own. The window goes to the Vulkan backend's swapchain (dm_front_window); game controllers
//   (KEYCODE_BUTTON_*, sticks, triggers, hat) are each a player of their own, the first one used player 1 (pad_slots.h); touches go to the game's touch screen and
//   the touch gamepad is player 1's; shaking the device shakes player 1's controller and turning it turns the controller's six-axis sensor (the gyroscope);
//   leaving and coming back pauses as on iOS.
#include "dm.h"
#include "front.h"
#include "dm_input.h"
#include "locale_android.h"
#include "pad_slots.h"
#include "pad_assignment.h"
#include "overlay_layout.h"
#include "stick_axis.h"
#include "pixel_font.h"
#include "saves_android.h"
#include <math.h>
#include <time.h>
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/input.h>
#include "external_input_event.h"
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/window.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <android/sensor.h>
#include <errno.h>
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
#if __has_include("dm_build_info.h")
#include "dm_build_info.h"   // build.py: the nx2android version and commit (log_build_line)
#else
#define DM_BUILD_VERSION "unknown"
#define DM_BUILD_DESCRIBE "unknown"
#define DM_BUILD_FROM "none"
#endif
#include <unistd.h>
#include "../host/dm_pacing.h"

void front_run(void (*guest)(void)) { guest(); }
void *front_metal_layer(void) { return NULL; }
int front_screen_max_fps(void) { return 0; }
void front_screen_match(int fps) { (void)fps; }
// front_text_input (the game's software keyboard, hle_swkbd.c) is further down, with the text entry

// ---------------- the app ----------------
static ANativeActivity *g_act;
static jmethodID g_audio_menu_method;
static jmethodID g_external_size_menu_method;
int dm_menu_audio_available(void) { return g_audio_menu_method != NULL; }
int dm_menu_external_size_available(void) { return g_external_size_menu_method != NULL; }
// ---- the pause menu's Multiplayer tab (overlay_layout.h OVM_LAN_*): local play over the LAN as hle_ldn.c runs it, for a game whose profile sets DM_LAN=1.
// lan_refresh copies hle_ldn.c's view while the tab is open; the panel reads the copy, so a draw takes no lock of the game's ----
int dm_lan_on(void); void dm_lan_hold(int held); int dm_lan_held(void);   // hle_ldn.c
int dm_lan_view(int *state, int *count, int *max, uint32_t *ip, char names[8][33], uint32_t ips[8]);
void dm_lan_set_name(const char *name); void dm_lan_name_cut(char *s); int dm_lan_kick(int node);
static pthread_mutex_t g_lan_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_lan_state; static uint32_t g_lan_ip, g_lan_ips[8]; static char g_lan_names[8][33];
static char g_lan_name[33];   // the User Name row (settings.txt lan_name=): "" until the player types one, then the game's own name (DM_NICK) is not used
static _Atomic int g_lan_ver, g_lan_rows;
static _Atomic int g_set_lan_ps;   // the Multiplayer tab's Wi-Fi power save (settings.txt lan_ps=): off by default, so the Wi-Fi lock is held while Local Play is on
static void lan_refresh(void) {
    int st, n, mx; uint32_t ip, ips[8]; char names[8][33];
    int v = (dm_lan_view(&st, &n, &mx, &ip, names, ips) * 2 + dm_lan_held()) * 2 + atomic_load(&g_set_lan_ps), rows = 0;
    for (int k = 0; k < 8; k++) rows |= (names[k][0] != 0) << k;
    pthread_mutex_lock(&g_lan_mu);
    g_lan_state = st; g_lan_ip = ip; memcpy(g_lan_ips, ips, sizeof ips); memcpy(g_lan_names, names, sizeof names);
    pthread_mutex_unlock(&g_lan_mu);
    atomic_store(&g_lan_rows, rows | (st == 3) << 8 | (st == 5) << 9); atomic_store(&g_lan_ver, v);
}
// bit 0: the tab shows; bit 1: Local Play is on; bit 2: this device hosts a room; bit 3: it joined one; bits 4..11: the players' rows that hold a player;
// bit 12: Wi-Fi power save is on
int dm_menu_lan_available(void) {
    if (!dm_lan_on()) return 0;
    int r = atomic_load(&g_lan_rows);
    return 1 | !dm_lan_held() << 1 | (r >> 8 & 1) << 2 | (r >> 9 & 1) << 3 | (r & 255) << 4 | atomic_load(&g_set_lan_ps) << 12;
}
static void lan_ip_text(uint32_t ip, char *out, int cap) { const uint8_t *b = (const uint8_t *)&ip; snprintf(out, (size_t)cap, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); }   // (network byte order)
// The name the row shows: the typed User Name, else DM_NICK, else Player, cut to 10 characters as the game's nickname (hle_account.c)
static const char *lan_name_shown(void) {
    static char nick[33]; const char *e = getenv("DM_NICK");
    if (g_lan_name[0]) return g_lan_name;
    snprintf(nick, sizeof nick, "%s", e && *e ? e : "Player"); dm_lan_name_cut(nick); return nick;
}
int dm_menu_lan_text(int item, char *out, int cap) {
    if (cap <= 0) return 0;
    out[0] = 0;
    pthread_mutex_lock(&g_lan_mu);
    if (item == OVM_LAN_IP) {
        if (g_lan_ip) lan_ip_text(g_lan_ip, out, cap);
        else snprintf(out, (size_t)cap, "%s", TR("No Wi-Fi", "没有 Wi-Fi"));
    } else if (item == OVM_LAN_NAME) snprintf(out, (size_t)cap, "%s", lan_name_shown());
    else if (item == OVM_LAN_ROOM) {   // the row's label: the host's address once this device joined a room (node 0 is the host)
        if (g_lan_state == 5 && g_lan_ips[0]) { char a[20]; lan_ip_text(g_lan_ips[0], a, sizeof a); snprintf(out, (size_t)cap, TR("Room (Connected: %s)", "房间（已连接：%s）"), a); }
        else snprintf(out, (size_t)cap, "%s", TR("Room", "房间"));
    } else if (item >= OVM_LAN_P0 && item <= OVM_LAN_P7) {
        int k = item - OVM_LAN_P0;
        if (g_lan_names[k][0]) { char a[20]; lan_ip_text(g_lan_ips[k], a, sizeof a); snprintf(out, (size_t)cap, "%s (%s)", g_lan_names[k], a); }
    }
    pthread_mutex_unlock(&g_lan_mu);
    return (int)strlen(out);
}
static jmethodID g_assignment_menu_method;
int dm_menu_assignment_available(void) { return g_assignment_menu_method != NULL; }
AAssetManager *dm_front_assets(void) { return g_act ? g_act->assetManager : NULL; }   // the APK's assets (overlay_theme.c: the gamepad's theme)
static pthread_mutex_t g_win_mu = PTHREAD_MUTEX_INITIALIZER;
static ANativeWindow *g_win, *g_external_win;
static _Atomic int g_external_active;
static _Atomic unsigned g_external_epoch;
static _Atomic uint64_t g_ext_buttons, g_ext_presses;
static _Atomic int g_ext_lx, g_ext_ly, g_ext_rx, g_ext_ry, g_ext_menu;
ANativeWindow *dm_front_window(void) { pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_external_win ? g_external_win : g_win; pthread_mutex_unlock(&g_win_mu); return w; }
static ANativeWindow *phone_window(void) { pthread_mutex_lock(&g_win_mu); ANativeWindow *w = g_win; pthread_mutex_unlock(&g_win_mu); return w; }
int dm_external_active(void) { return atomic_load(&g_external_active); }
static void assignment_clear_phone(void);
__attribute__((weak)) void vk_window_lost(void) {}   // the backend lets go of the window's swapchain before the window goes
static void on_window_created(ANativeActivity *a, ANativeWindow *w) { (void)a; pthread_mutex_lock(&g_win_mu); g_win = w; pthread_mutex_unlock(&g_win_mu); }
static void on_window_destroyed(ANativeActivity *a, ANativeWindow *w) { (void)a; (void)w; pthread_mutex_lock(&g_win_mu); g_win = NULL; pthread_mutex_unlock(&g_win_mu); vk_window_lost(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalSurface(JNIEnv *env, jclass cls, jobject surface) {
    (void)cls;
    ANativeWindow *next = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    pthread_mutex_lock(&g_win_mu); ANativeWindow *old = g_external_win; g_external_win = next; atomic_fetch_add(&g_external_epoch, 1); atomic_store(&g_external_active, next != NULL); pthread_mutex_unlock(&g_win_mu);
    vk_window_lost();
    if (old) ANativeWindow_release(old);
    if (!next) { atomic_store(&g_ext_buttons, 0); atomic_store(&g_ext_presses, 0); atomic_store(&g_ext_menu, 0); dm_input_set(0, 0, 0, 0, 0); assignment_clear_phone(); }
}

void dm_focus_set(int st); void dm_audio_suspend(int on); void guest_clock_freeze_for(int reason, int on); void dm_gfx_suspend(int on); void dm_thread_background(int on);
// ---- settings (the pause menu's), kept in the files folder as KEY=VALUE lines ----
static char g_root[512];
static _Atomic int g_set_overlay = 1, g_set_rumble = 1, g_set_fps;   // the gamepad shown; rumble and tap vibration; the frame rate counter (top left)
static _Atomic int g_set_touch;   // touch passthrough: every touch is the game's own touch screen and the gamepad is not drawn (the menu's Touch input row, settings.txt touch=)
static _Atomic int g_set_opacity = 60;   // the gamepad's opacity, percent (OV_OPACITY_MIN..MAX: the menu's Opacity slider)
static _Atomic int g_set_sr;   // Super resolution: the game's picture upscaled into a larger window by the present pass (gfx_vk_present.c sr_ready)
static _Atomic int g_set_sharp;   // its Sharpness, percent by 25 (the menu's slider, settings.txt sharpness=)
static _Atomic int g_set_lan = 1;   // the Multiplayer tab's Local Play (settings.txt lan=): on at start in a DM_LAN=1 game, as on main, until the player turns it off; then off in the next run too, until turned on again
static _Atomic int g_set_grid;   // the layout editor's Snap to grid
static _Atomic int g_set_zone;   // the sticks' touch area: 0 their circles, 1 half the screen each (overlay_layout.h dm_overlay_stick_zone)
static _Atomic int g_set_display;   // Display: how the picture takes the window, OV_FIT (the default), OV_FILL or OV_STRETCH (overlay_layout.h ov_fit, gfx_vk_present.c)
// the menu button in play (issue #397): env.txt's DM_MENU_BUTTON=0 (porter port --no-menu-button) leaves it out, as a control the player hid (dm_overlay_hidden):
// not drawn and not touchable, on the gamepad and over the pause menu, so its corner of the screen is the game's. Back (the system's back gesture or key) and a
// controller's Home/Menu key open the menu (handle_event); the layout editor shows it darkened. The external screen's gamepad keeps it (externalOverlay)
static _Atomic int g_menu_btn = 1;
static _Atomic int g_set_menu_autohide = 0;       // 0 = Shown, 1 = Auto-hide (invisible in play; tap around the menu button to reveal for 4 s)
static _Atomic int64_t g_menu_reveal_until = 0;   // monotonic ns until which the auto-hidden menu button stays visible
static int g_menu_reveal_ptr = -1;                // pointer id that tapped the reveal zone (absorbed on lift)
#define MENU_REVEAL_NS 4000000000ll
#define MENU_FADE_NS    500000000ll
int dm_menu_btn_available(void) { return atomic_load(&g_menu_btn) != 0; }
// A game that works in one operation mode only (Perky Little Things: its touch panel is 1280x720 in both modes and Defold takes it as window pixels, so docked taps land at
// two thirds of where they are made) pins it: DM_OPMODE_LOCK=1 (a profile's env row) keeps the mode env.txt and the profile give (DM_OPMODE, op_mode), takes no settings.txt
// docked= over it, and leaves the pause menu's Mode row out
static int opmode_locked(void) { const char *e = getenv("DM_OPMODE_LOCK"); return e && e[0] == '1'; }
int dm_menu_mode_available(void) { return !opmode_locked(); }
// DM_FPS_CHOICE=1 (a profile's env row, for a game whose frame limit hle_fpslock.c writes or whose profile has fps_ceiling 30, which 60 lifts: dm_pacing.c): the pause menu's Frame rate row sets DM_FPS_TARGET to 30 or 60 while the game
// runs, kept in settings.txt (fps_target=) over env.txt's, which is the default
static int fps_choice(void) { const char *e = getenv("DM_FPS_CHOICE"); return e && e[0] == '1'; }
int dm_menu_rate_available(void) { return fps_choice(); }
static _Atomic int g_set_rate;   // the rate the player chose, 30 or 60; 0: never, and the profile's pacing decides (settings.txt gets no fps_target= then)
int dm_overlay_rate60(void) { return dm_pacing_target(NULL) == 60; }   // DM_FPS_TARGET, else the profile's fps_target
int dm_menu_btn_autohide(void) { return atomic_load(&g_set_menu_autohide); }
static _Atomic int g_set_labels = -1;   // a controller's face buttons by their label (1) or their position (0); -1: as env.txt says (pad_labels)
// the player's own layout (overlay_layout.h dm_overlay_custom): [0] the saved one (settings.txt ui= rows), [1] the layout editor's while it is open; per layout
// and control: x + 1, y + 1 in 1/10000 of the window's width and height (0 = the layout's place), the size factor in 1/1000 (0 = 1), 1 when hidden
#define CUST_K 4
static _Atomic int g_cust[2][2][DM_AOV_N][CUST_K], g_cust_ver, g_edit;
static const char *const LAYOUT_NAMES[2] = {"tablet", "phone"};
static int ctl_named(const char *n) { for (int i = 0; i < OV_N; i++) if (!strcmp(OV_LAYOUTS[0][i].name, n)) return i; return -1; }
int dm_opmode(void); void dm_set_opmode(int m);   // hle_oe.c: 0 handheld, 1 docked; a change reaches the game as the Switch's operation mode notification
// ---- the frame rate counter's options (overlay_layout.h fpso_*): settings.txt fps_rows (a bit a row: 1 FPS, 2 SOC, 4 BAT, 8 driver, 16 graph), fps_pos (0 top left, 1 top right,
// 2 bottom left, 3 bottom right), fps_colour (0 white, 1 yellow, 2 green, 3 cyan, 4 magenta), fps_outline (0 box, 1 none, 2 thin, 3 medium, 4 thick), fps_size (0 small,
// 1 normal, 2 large, 3 extra large). A value out of range is the default. g_fps_ver counts the changes (dm_menu_state: the panel is drawn again)
static _Atomic int g_fps_opts = FPSO_DEFAULT, g_fps_ver;
// FPS_OPTS_BEGIN
static int fps_opt_parse(const char *line) {   // one settings.txt line: 1 when it was one of the counter's
    int v, o = atomic_load(&g_fps_opts), r = fpso_rows(o), p = fpso_pos(o), c = fpso_colour(o), l = fpso_outline(o), z = fpso_size(o);
    if (sscanf(line, "fps_rows=%d", &v) == 1) r = v >= 0 && v <= FPSO_ALL ? v : FPSO_ROWS_DEFAULT;
    else if (sscanf(line, "fps_pos=%d", &v) == 1) p = v >= 0 && v < FPSO_POS_N ? v : FPSO_TL;
    else if (sscanf(line, "fps_colour=%d", &v) == 1) c = v >= 0 && v < FPSO_COLOUR_N ? v : FPSO_WHITE;
    else if (sscanf(line, "fps_outline=%d", &v) == 1) l = v >= 0 && v < FPSO_OUTLINE_N ? v : FPSO_BOX;
    else if (sscanf(line, "fps_size=%d", &v) == 1) z = v >= 0 && v < FPSO_SIZE_N ? v : FPSO_NORMAL;
    else return 0;
    atomic_store(&g_fps_opts, fpso_pack(r, p, c, l, z)); return 1;
}
static void fps_opt_write(FILE *f) {   // (all five keys: a file without them is the default)
    int o = atomic_load(&g_fps_opts);
    fprintf(f, "fps_rows=%d\nfps_pos=%d\nfps_colour=%d\nfps_outline=%d\nfps_size=%d\n", fpso_rows(o), fpso_pos(o), fpso_colour(o), fpso_outline(o), fpso_size(o));
}
static int fps_opt_press(int item) {   // a menu item of the Counter or Style tab: 1 when it changed an option
    int o = atomic_load(&g_fps_opts), n = fpso_step(o, item);
    if (n == o) return 0;
    atomic_store(&g_fps_opts, n); atomic_fetch_add(&g_fps_ver, 1); return 1;
}
// FPS_OPTS_END
int dm_fps_opts(void) { return atomic_load(&g_fps_opts); }   // gfx_vk_present.c: the counter's options, packed (fpso_*)
static void settings_load(void) {
    char p[600]; snprintf(p, sizeof p, "%s/settings.txt", g_root); FILE *f = fopen(p, "r"); char line[128]; int seen_overlay = 0, seen_touch = 0;
    while (f && fgets(line, sizeof line, f)) { int v; if (sscanf(line, "overlay=%d", &v) == 1) { atomic_store(&g_set_overlay, v != 0); seen_overlay = 1; } else if (sscanf(line, "rumble=%d", &v) == 1) atomic_store(&g_set_rumble, v != 0);
        else if (sscanf(line, "touch=%d", &v) == 1) { atomic_store(&g_set_touch, v != 0); seen_touch = 1; }
        else if (sscanf(line, "fps=%d", &v) == 1) atomic_store(&g_set_fps, v != 0);
        else if (fps_opt_parse(line)) {}
        else if (sscanf(line, "sr=%d", &v) == 1) atomic_store(&g_set_sr, v != 0);
        else if (sscanf(line, "sharpness=%d", &v) == 1) atomic_store(&g_set_sharp, v < 0 ? 0 : v > 100 ? 100 : v / 25 * 25);
        else if (sscanf(line, "docked=%d", &v) == 1) { if (!opmode_locked()) setenv("DM_OPMODE", v ? "1" : "0", 1); }   // over env.txt's (unless DM_OPMODE_LOCK): the host reads it once, at its first query
        else if (sscanf(line, "fps_target=%d", &v) == 1) { if (fps_choice() && (v == 30 || v == 60)) { atomic_store(&g_set_rate, v); setenv("DM_FPS_TARGET", v == 60 ? "60" : "30", 1); } }
        else if (sscanf(line, "opacity=%d", &v) == 1) atomic_store(&g_set_opacity, v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v);
        else if (sscanf(line, "grid=%d", &v) == 1) atomic_store(&g_set_grid, v != 0);
        else if (sscanf(line, "stick_zone=%d", &v) == 1) atomic_store(&g_set_zone, v != 0);
        else if (sscanf(line, "display=%d", &v) == 1) atomic_store(&g_set_display, v >= 0 && v < OV_DISPLAY_N ? v : OV_FIT);
        else if (sscanf(line, "labels=%d", &v) == 1) atomic_store(&g_set_labels, v != 0);
        else if (sscanf(line, "menu_autohide=%d", &v) == 1) atomic_store(&g_set_menu_autohide, v != 0);
        else if (sscanf(line, "lan=%d", &v) == 1) atomic_store(&g_set_lan, v != 0);
        else if (sscanf(line, "lan_ps=%d", &v) == 1) atomic_store(&g_set_lan_ps, v != 0);
        else if (!strncmp(line, "lan_name=", 9)) { pthread_mutex_lock(&g_lan_mu); snprintf(g_lan_name, sizeof g_lan_name, "%.*s", 32, line + 9); g_lan_name[strcspn(g_lan_name, "\r\n")] = 0; dm_lan_name_cut(g_lan_name); pthread_mutex_unlock(&g_lan_mu); }   // the Multiplayer tab's User Name
        else if (!strncmp(line, "ui=", 3)) {   // ui=<layout>,<control>,<x>,<y>,<size>[,<hidden>]: x, y in 1/10000 of the window (-1 the layout's place), size in 1/1000
            char lay[16], name[32]; int x, y, z, hid = 0, l, i;
            if (sscanf(line + 3, "%15[^,],%31[^,],%d,%d,%d,%d", lay, name, &x, &y, &z, &hid) < 5 || (i = ctl_named(name)) < 0) continue;
            for (l = 0; l < 2 && strcmp(lay, LAYOUT_NAMES[l]); l++) {}
            if (l == 2) continue;
            if (x >= 0 && x <= 10000 && y >= 0 && y <= 10000) { atomic_store(&g_cust[0][l][i][0], x + 1); atomic_store(&g_cust[0][l][i][1], y + 1); }
            if (z >= OVE_SCALE_MIN * 1000 && z <= OVE_SCALE_MAX * 1000) atomic_store(&g_cust[0][l][i][2], z);
            if (hid == 1 && OV_LAYOUTS[l][i].kind != OV_MENU) atomic_store(&g_cust[0][l][i][3], 1);
        } else if (sscanf(line, "menu_x=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_cust[0][l][m][0], v + 1); }   // before
        else if (sscanf(line, "menu_y=%d", &v) == 1 && v >= 0 && v <= 10000) { int m = ctl_named("menu"); for (int l = 0; l < 2 && m >= 0; l++) atomic_store(&g_cust[0][l][m][1], v + 1); }   // the editor
    }
    if (f) fclose(f);
    // A profile DM_TOUCH turns Touch input on at start, but only when the player has no saved choice: a settings.txt with either key wins.
    if (!seen_touch && !seen_overlay) { const char *e = getenv("DM_TOUCH"); if (e && !strcmp(e, "1")) { atomic_store(&g_set_touch, 1); atomic_store(&g_set_overlay, 0); } }
}
static void settings_save(void) {
    char p[600], tmp[610]; snprintf(p, sizeof p, "%s/settings.txt", g_root); snprintf(tmp, sizeof tmp, "%s.new", p);
    FILE *f = fopen(tmp, "w"); if (!f) { LOG("[RED] cannot write %s", tmp); return; }
    fprintf(f, "overlay=%d\nrumble=%d\ndocked=%d\nfps=%d\nsr=%d\nsharpness=%d\nopacity=%d\ngrid=%d\nstick_zone=%d\n", atomic_load(&g_set_overlay), atomic_load(&g_set_rumble), dm_opmode() != 0,
            atomic_load(&g_set_fps), atomic_load(&g_set_sr), atomic_load(&g_set_sharp), atomic_load(&g_set_opacity), atomic_load(&g_set_grid), atomic_load(&g_set_zone));
    fprintf(f, "display=%d\n", atomic_load(&g_set_display));
    if (fps_choice() && atomic_load(&g_set_rate)) fprintf(f, "fps_target=%d\n", atomic_load(&g_set_rate));   // (only once the player chose, as labels=)
    fps_opt_write(f);
    if (atomic_load(&g_set_labels) >= 0) fprintf(f, "labels=%d\n", atomic_load(&g_set_labels));   // (only once the player chose: until then env.txt decides)
    fprintf(f, "touch=%d\n", atomic_load(&g_set_touch));
    fprintf(f, "menu_autohide=%d\n", atomic_load(&g_set_menu_autohide));
    fprintf(f, "lan=%d\n", atomic_load(&g_set_lan));
    fprintf(f, "lan_ps=%d\n", atomic_load(&g_set_lan_ps));
    pthread_mutex_lock(&g_lan_mu); if (g_lan_name[0]) fprintf(f, "lan_name=%s\n", g_lan_name); pthread_mutex_unlock(&g_lan_mu);
    for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) {
        _Atomic int *c = g_cust[0][l][i]; int x = atomic_load(&c[0]), y = atomic_load(&c[1]), z = atomic_load(&c[2]), hid = atomic_load(&c[3]);
        if ((x && y) || z || hid) fprintf(f, "ui=%s,%s,%d,%d,%d,%d\n", LAYOUT_NAMES[l], OV_LAYOUTS[0][i].name, x && y ? x - 1 : -1, x && y ? y - 1 : -1, z ? z : 1000, hid);
    }
    fclose(f); rename(tmp, p);
}
void dm_lan_android_start(ANativeActivity *act);   // lan_android.c: the Wi-Fi multicast lock for local play over the LAN (taken when Local Play is first turned on)
void dm_lan_android_power_save(int on);   // lan_android.c: on, the Wi-Fi lock is released (Android's Wi-Fi power save); off, it is held again
void dm_lan_android_hold(int held);   // lan_android.c: Local Play off releases the Wi-Fi locks, on takes them again
void dm_lan_android_background(int bg);   // lan_android.c: the Wi-Fi lock is released in the background, taken again in front
void dm_haptics_android_start(ANativeActivity *act, int on); void dm_haptics_android_tap(void); void dm_haptics_android_device(int id); void dm_haptics_android_set(int on);
void dm_haptics_suspend(unsigned reason, int suspended);
__attribute__((weak)) void dm_overlay_redraw(void) {}   // the backend presents the last frame again (the pause menu changed while the game is held)

// ---- holding the game: in the background, while the pause menu is open, during text entry and while saves are copied or picked. Its clock reads wait (reason 1) and its
// audio goes to the silent sink. With Local Play on, the pause menu does not hold it, so local play with others goes on while one player has the menu open (a held game
// sends nothing to the other players, and they drop it); to hold it then too, drop the lan_play() test from hold_sync's want ----
static _Atomic int g_running, g_bg, g_menu;
static _Atomic int g_save_hold;   // 1: Export save copying, 2: the save picker open (a save is not copied while the game writes it)
static pthread_mutex_t g_hold_mu = PTHREAD_MUTEX_INITIALIZER; static int g_held;
static _Atomic int g_ime_on;
static _Atomic int g_tx_on;   // text entry open (front_text_input): the game is held as by the menu
// 1 while the pause menu's User Name entry is open: that entry does not hold the game. A held game sends nothing to the other players, and Pokemon Sword ended the
// local play (application error, the room left) after the 14 s the name took to type
static _Atomic int g_tx_free;
static int lan_play(void) { return dm_lan_on() && !dm_lan_held(); }   // Local Play is on in the pause menu
static void hold_sync(void) {
    pthread_mutex_lock(&g_hold_mu);
    int want = atomic_load(&g_bg) || atomic_load(&g_save_hold) || (atomic_load(&g_menu) && !lan_play()) || ((atomic_load(&g_tx_on) || atomic_load(&g_ime_on)) && !atomic_load(&g_tx_free));
    if (want != g_held) { g_held = want; if (want) { dm_movie_hold(1); dm_audio_suspend(1); guest_clock_freeze_for(1, 1); } else { guest_clock_freeze_for(1, 0); dm_audio_suspend(0); dm_movie_hold(0); } }
    pthread_mutex_unlock(&g_hold_mu);
}
static void shake_sensor(int on);   // the accelerometer, off in the background (input, below)
static void go_background(void) { if (!atomic_load(&g_running) || atomic_exchange(&g_bg, 1)) return; dm_focus_set(2); dm_focus_set(3);   // through OutOfFocus, as a game sees HOME and then the suspension (front_mac.m does the same)
    hold_sync(); dm_gfx_suspend(1); shake_sensor(0); dm_thread_background(1); }   // (the game's threads nap from here: Android ends a cached app that uses over 2% of a core)
static void go_foreground(void) { if (!atomic_load(&g_running) || !atomic_exchange(&g_bg, 0)) return; dm_thread_background(0); dm_gfx_suspend(0); hold_sync(); dm_focus_set(2); shake_sensor(1); }
void dm_perf_gpu_release(void);   // perf_android.c: the GPU's clock control back to its governor (DM_GPU_TURBO)
// The clock control goes back after go_background: its dm_gfx_suspend waits for the presents in progress, and one of them could otherwise set the GPU's power control again
static void on_pause(ANativeActivity *a) { (void)a; go_background(); dm_perf_gpu_release(); dm_lan_android_background(1); }
// Back in front, the game is out of focus until the window has the input focus again (Android sends it after onResume): without this it stayed OutOfFocus for good,
// and Blasphemous 2's Unity, which asks for focus notifications, kept its title paused and ignored every press after a trip to another app. A window losing focus while in
// front (a system dialog, the notification shade) is OutOfFocus as on the Switch's HOME overlay
// The system bars off the screen: AWINDOW_FLAG_FULLSCREEN hides the status bar only, so on a device with three-button or gesture navigation the bar (Back, Home, Recents)
// sat over the bottom of the picture and the touch controls. Immersive-sticky full screen hides both: an edge swipe shows them until they slide away again. Asked again each
// time the window gets the focus back (a dialog, the notification shade or another app brings the bars back) and at each resume. Through JNI on the main thread (the
// app has no Java of its own): getWindow().getDecorView().setSystemUiVisibility(IMMERSIVE_STICKY | FULLSCREEN | HIDE_NAVIGATION | LAYOUT_STABLE | LAYOUT_FULLSCREEN |
// LAYOUT_HIDE_NAVIGATION), deprecated since Android 11 but still honoured. DM_IMMERSIVE=0 (env.txt) leaves the bars as before. The idea is droidplay-core b4557945f's
static void immersive(ANativeActivity *a) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_IMMERSIVE"); on = !(e && *e == '0'); }
    if (!on || !a || !a->env || !a->clazz) return;
    JNIEnv *E = a->env; jobject w = NULL, d = NULL; int ok = 0;
    jclass ca = (*E)->GetObjectClass(E, a->clazz); jmethodID gw = ca ? (*E)->GetMethodID(E, ca, "getWindow", "()Landroid/view/Window;") : NULL;
    if (gw && !(*E)->ExceptionCheck(E)) w = (*E)->CallObjectMethod(E, a->clazz, gw);
    if (w && !(*E)->ExceptionCheck(E)) { jclass cw = (*E)->GetObjectClass(E, w); jmethodID gd = cw ? (*E)->GetMethodID(E, cw, "getDecorView", "()Landroid/view/View;") : NULL;
        if (gd && !(*E)->ExceptionCheck(E)) d = (*E)->CallObjectMethod(E, w, gd); }
    if (d && !(*E)->ExceptionCheck(E)) { jclass cv = (*E)->GetObjectClass(E, d); jmethodID sv = cv ? (*E)->GetMethodID(E, cv, "setSystemUiVisibility", "(I)V") : NULL;
        if (sv && !(*E)->ExceptionCheck(E)) { (*E)->CallVoidMethod(E, d, sv, (jint)(0x1000 | 0x4 | 0x2 | 0x100 | 0x400 | 0x200)); ok = !(*E)->ExceptionCheck(E); } }
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    static int said; if (!said++) { if (ok) LOG("[front] system bars hidden, immersive-sticky (DM_IMMERSIVE=0 leaves them)"); else LOG("[RED] [front] the system bars could not be hidden (setSystemUiVisibility failed)"); }
}
// Unbuffered input (issue #147, input lag). The view hierarchy that hands NativeActivity its input queue batches motion events (a stick, the d-pad hat most
// Android handhelds report, a finger moving on the touch controls) and lets them go only at its next frame (Choreographer's input callback): up to a vsync
// late, and at a rate the app never draws in, as its picture is a surface of its own. Key presses are never batched. View.requestUnbufferedDispatch(int)
// (Android 11) on the decor view turns that off for joystick and pointer sources: each motion event comes the moment it is read. Asked when the window
// has the focus (the decor view attached to its ViewRootImpl, which takes the request from it). DM_UNBUFFERED=0 (env.txt) leaves the batching as it was
static void unbuffered(ANativeActivity *a) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_UNBUFFERED"); on = !(e && *e == '0'); }
    if (!on || !a || !a->env || !a->clazz || a->sdkVersion < 30) return;
    JNIEnv *E = a->env; jobject w = NULL, d = NULL; int ok = 0;
    if ((*E)->PushLocalFrame(E, 8) < 0) { (*E)->ExceptionClear(E); return; }
    jclass ca = (*E)->GetObjectClass(E, a->clazz); jmethodID gw = ca ? (*E)->GetMethodID(E, ca, "getWindow", "()Landroid/view/Window;") : NULL;
    if (gw && !(*E)->ExceptionCheck(E)) w = (*E)->CallObjectMethod(E, a->clazz, gw);
    if (w && !(*E)->ExceptionCheck(E)) { jclass cw = (*E)->GetObjectClass(E, w); jmethodID gd = cw ? (*E)->GetMethodID(E, cw, "getDecorView", "()Landroid/view/View;") : NULL;
        if (gd && !(*E)->ExceptionCheck(E)) d = (*E)->CallObjectMethod(E, w, gd); }
    if (d && !(*E)->ExceptionCheck(E)) { jclass cv = (*E)->GetObjectClass(E, d); jmethodID ru = cv ? (*E)->GetMethodID(E, cv, "requestUnbufferedDispatch", "(I)V") : NULL;
        if (ru && !(*E)->ExceptionCheck(E)) { (*E)->CallVoidMethod(E, d, ru, (jint)(0x10 | 0x2)); ok = !(*E)->ExceptionCheck(E); } }   // InputDevice.SOURCE_CLASS_JOYSTICK | SOURCE_CLASS_POINTER
    if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
    (*E)->PopLocalFrame(E, NULL);
    static int said; if (!said++) { if (ok) LOG("[front] unbuffered input dispatch for joystick and pointer events (DM_UNBUFFERED=0 batches them to the view's frames)"); else LOG("[RED] [front] requestUnbufferedDispatch failed: motion events come batched to the view's frames"); }
}
static void on_window_focus(ANativeActivity *a, int focused) { if (focused) { immersive(a); unbuffered(a); } if (atomic_load(&g_running) && !atomic_load(&g_bg)) dm_focus_set(focused ? 1 : 2); }
// A save manager's request, or a RomFS the app cannot read (romfs_readable), asked the app to end (ANativeActivity_onCreate): Activity.finish() when it is resumed, through JNI on the main thread.
// ANativeActivity_finish, from onCreate or from here, left the activity on the screen (Y700, Android 16), and porter's am start -W waited out its timeout
static _Atomic int g_quit;   // the menu's Exit and the boot's quit requests write it from their threads; on_resume reads it on the main one
static void act_finish(ANativeActivity *a) {
    JNIEnv *E = a->env; jclass c = (*E)->GetObjectClass(E, a->clazz); jmethodID m = c ? (*E)->GetMethodID(E, c, "finish", "()V") : NULL;
    if (m) (*E)->CallVoidMethod(E, a->clazz, m);
    if (!m || (*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] Activity.finish() failed: the app ends itself"); _exit(0); }
}
// #294: Game Mode can change while the app is paused. Query on every resume, including NativeActivity without Java helpers.
extern void dm_perf_game_mode(int mode);
static void activity_game_mode(ANativeActivity *a) {
    int mode = 0; JNIEnv *E = a->env;
    if (a->sdkVersion >= 31) {
        if ((*E)->PushLocalFrame(E, 8) < 0) (*E)->ExceptionClear(E);
        else {
            do {
                jclass c = (*E)->GetObjectClass(E, a->clazz); if ((*E)->ExceptionCheck(E) || !c) break;
                jmethodID service = (*E)->GetMethodID(E, c, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"); if ((*E)->ExceptionCheck(E) || !service) break;
                jstring name = (*E)->NewStringUTF(E, "game"); if ((*E)->ExceptionCheck(E) || !name) break;
                jobject manager = (*E)->CallObjectMethod(E, a->clazz, service, name); if ((*E)->ExceptionCheck(E) || !manager) break;
                c = (*E)->GetObjectClass(E, manager); if ((*E)->ExceptionCheck(E) || !c) break;
                jmethodID get = (*E)->GetMethodID(E, c, "getGameMode", "()I"); if ((*E)->ExceptionCheck(E) || !get) break;
                int value = (*E)->CallIntMethod(E, manager, get); if ((*E)->ExceptionCheck(E)) break;
                mode = value;
            } while (0);
            if ((*E)->ExceptionCheck(E)) (*E)->ExceptionClear(E);
            (*E)->PopLocalFrame(E, NULL);
        }
    }
    dm_perf_game_mode(mode);   // absent service / older Android keeps the standard policy
}
static void on_resume(ANativeActivity *a) { if (g_quit) { act_finish(a); return; } immersive(a); activity_game_mode(a); go_foreground(); dm_lan_android_background(0); }
static void on_destroy(ANativeActivity *a) { (void)a; dm_perf_gpu_release(); _exit(0); }   // one game per process

// ---- input ----
static AInputQueue *g_queue; static ALooper *g_ilooper;
static void input_lat_note(AInputEvent *e), lat_probe_note(AInputEvent *e);   // (below on_input)
// Java's dialog has its own input channel; hand its events to the normal input thread.
typedef struct ext_touch { const AInputEvent *event; struct ext_touch *next; unsigned epoch; } ext_touch;
static pthread_mutex_t g_ext_touch_mu = PTHREAD_MUTEX_INITIALIZER;
static ext_touch *g_ext_touch_head, *g_ext_touch_tail;
static _Atomic int g_ext_touch_enabled;
typedef const AInputEvent *(*motion_from_java_fn)(JNIEnv *, jobject);
typedef const AInputEvent *(*key_from_java_fn)(JNIEnv *, jobject);
typedef void (*input_release_fn)(const AInputEvent *);
static motion_from_java_fn g_motion_from_java;
static key_from_java_fn g_key_from_java;
static input_release_fn g_input_release;
static pthread_once_t g_ext_touch_once = PTHREAD_ONCE_INIT;
static void ext_touch_init(void) {
    g_motion_from_java = (motion_from_java_fn)dlsym(RTLD_DEFAULT, "AMotionEvent_fromJava");
    g_key_from_java = (key_from_java_fn)dlsym(RTLD_DEFAULT, "AKeyEvent_fromJava");
    g_input_release = (input_release_fn)dlsym(RTLD_DEFAULT, "AInputEvent_release");
}
static jboolean external_event(JNIEnv *env, jobject java_event, int key, int touch) {
    pthread_once(&g_ext_touch_once, ext_touch_init);
    if (!java_event || !dm_external_active() || !g_input_release || (key ? !g_key_from_java : !g_motion_from_java)) return JNI_FALSE;
    unsigned epoch = atomic_load(&g_external_epoch);
    const AInputEvent *event = key ? g_key_from_java(env, java_event) : g_motion_from_java(env, java_event);
    ext_touch *item = event ? malloc(sizeof *item) : NULL;
    if (!item) { if (event) g_input_release(event); return JNI_FALSE; }
    *item = (ext_touch){event, NULL, epoch};
    pthread_mutex_lock(&g_ext_touch_mu);
    if (g_ext_touch_tail && g_ext_touch_tail->epoch == item->epoch && external_moves_match(g_ext_touch_tail->event, event)) {
        g_input_release(g_ext_touch_tail->event); g_ext_touch_tail->event = event; free(item);
    } else {
        if (g_ext_touch_tail) g_ext_touch_tail->next = item; else g_ext_touch_head = item;
        g_ext_touch_tail = item;
    }
    if (touch) atomic_store(&g_ext_touch_enabled, 1);
    pthread_mutex_unlock(&g_ext_touch_mu);
    if (g_ilooper) ALooper_wake(g_ilooper);
    return JNI_TRUE;
}
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalTouch(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 0, 1); }
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalControllerKey(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 1, 0); }
JNIEXPORT jboolean JNICALL Java_org_nx2a_ExternalActivity_externalControllerMotion(JNIEnv *env, jclass cls, jobject event) { (void)cls; return external_event(env, event, 0, 0); }
void dm_audio_route_device(int32_t id);
int32_t dm_aaudio_get_device(void);
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalAudio(JNIEnv *env, jclass cls, jint id) { (void)env; (void)cls; dm_audio_route_device(id); }
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalAudioSelected(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_aaudio_get_device(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalHaptic(JNIEnv *env, jclass cls) { (void)env; (void)cls; dm_haptics_android_tap(); }
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_externalInput(JNIEnv *env, jclass cls, jlong buttons, jint lx, jint ly, jint rx, jint ry, jboolean menu) {
    (void)env; (void)cls;
    uint64_t old = atomic_exchange(&g_ext_buttons, (uint64_t)buttons);
    atomic_fetch_or(&g_ext_presses, (uint64_t)buttons & ~old);
    if (((uint64_t)buttons & ~old) || menu) dm_haptics_android_tap();
    atomic_store(&g_ext_lx, lx); atomic_store(&g_ext_ly, ly); atomic_store(&g_ext_rx, rx); atomic_store(&g_ext_ry, ry);
    if (menu) atomic_fetch_add(&g_ext_menu, 1);
    if (g_ilooper) ALooper_wake(g_ilooper);
}
// Each controller is a player of its own, as on the Mac (front_mac.m): it takes a slot (pad_slots.h) the first time it sends input that counts (a mapped key, or
// an axis past its dead zone or threshold: a device that says it is a gamepad and sends nothing or only idle reports takes none, issues #22 and #210), player 1
// first. Only a controller as pad_watch counts one takes a slot (not virtual, a gamepad or a joystick); every other device's input (a keyboard's or a remote's keys,
// `adb shell input`) is player 1's, as before. A controller that comes back gets its player back by its InputDevice descriptor (read at its first input, pad_key_now,
// as a DualSense sends input before pad_watch sees it), also when it comes back under a new id before pad_watch's next poll freed the old one, and pad_watch frees
// the slot when the device goes. The touch gamepad, shaking and the game's rumble stay player 1's. DM_PAD_MERGE=1: every controller is player 1, as before
static uint64_t g_btn[DM_PLAYERS], g_shake_btn; static float g_ax[DM_PLAYERS][8]; static int g_pad_used;   // per player: lx ly rx ry lt rt hatx haty
static int32_t axis(float v);
static uint64_t pad_axis_buttons(const float axes[8]);
static pad_slots g_slots; static int g_pad_merge = -1;
static struct { int id; char key[64]; } g_dev_key[16]; static int g_ndev_key;   // each controller's descriptor (its name when it has none), from pad_watch
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // the slots, the keys and the per-player state: the input thread and pad_watch
static pad_assignment_runtime g_assign;
static struct { int id, present; char key[64]; } g_assign_devices[PA_SOURCES];
static uint64_t g_assign_keys[PA_SOURCES], g_assign_axis_buttons[PA_SOURCES];
static _Atomic int g_assign_active;
static _Atomic int g_assign_dialog;
static uint64_t g_assign_clock;
static int g_assign_rumble = -1;

// Caller holds g_slot_mu. A pad only takes player 1's rumble while it still feeds that player.
static void assignment_rumble_check(void) {
    if (g_assign_rumble < 0) return;
    for (int i = 1; i < PA_SOURCES; i++) if (g_assign_devices[i].present && g_assign_devices[i].id == g_assign_rumble) {
        int p, c; if (pa_find(&g_assign.slots, i + 1, &p, &c) && dm_player_seen_as(p) == 0) return;
    }
    g_assign_rumble = -1; dm_haptics_android_device(-1);
}
static void assignment_rumble_use(int source, int id) {
    int p, c;
    if (source > 1 && pa_find(&g_assign.slots, source, &p, &c) && dm_player_seen_as(p) == 0) {
        g_assign_rumble = id; dm_haptics_android_device(id);
    }
}

// Call with g_slot_mu held; the legacy touch path is cleared before assigning each player.
static void assignment_publish(void) {
    uint32_t mask = 0;
    for (int p = 0; p < PA_PLAYERS; p++) {
        pad_assignment_input empty = {0};
        int a = g_assign.slots.source[p][0], b = g_assign.slots.source[p][1];
        const pad_assignment_input *aa = a > 0 && a <= PA_SOURCES && g_assign.connected[a - 1] ? &g_assign.input[a - 1] : &empty;
        const pad_assignment_input *bb = b > 0 && b <= PA_SOURCES && g_assign.connected[b - 1] ? &g_assign.input[b - 1] : &empty;
        if (aa != &empty || bb != &empty) mask |= 1u << p;
    }
    dm_pad_players_exact(mask);
    assignment_rumble_check();
    dm_input_set(0, 0, 0, 0, 0);
    int player1 = (mask & 1) != 0;
    for (int p = 1; p < PA_PLAYERS; p++) if ((mask & (1u << p)) && dm_player_seen_as(p) == 0) player1 = 1;
    for (int p = 0; p < PA_PLAYERS; p++) {
        pad_assignment_input empty = {0}; int a = g_assign.slots.source[p][0], b = g_assign.slots.source[p][1];
        const pad_assignment_input *aa = a > 0 && a <= PA_SOURCES && g_assign.connected[a - 1] ? &g_assign.input[a - 1] : &empty;
        const pad_assignment_input *bb = b > 0 && b <= PA_SOURCES && g_assign.connected[b - 1] ? &g_assign.input[b - 1] : &empty;
        pad_assignment_input v = atomic_load(&g_menu) ? empty : pa_combine(aa, bb);
        if (p == 0 && player1 && !atomic_load(&g_menu)) {
            pad_assignment_input other = {.buttons = g_btn[0] | g_shake_btn | pad_axis_buttons(g_ax[0]),
                .axis = {axis(g_ax[0][0]), -axis(g_ax[0][1]), axis(g_ax[0][2]), -axis(g_ax[0][3])}};
            v = pa_combine(&v, &other);
        }
        dm_pad_set_player(p, v.buttons, v.axis[0], v.axis[1], v.axis[2], v.axis[3]);
    }
}
static int assignment_device(int id) {
    for (int i = 1; i < PA_SOURCES; i++) if (g_assign_devices[i].present && g_assign_devices[i].id == id) return i + 1;
    return 0;
}
static int pad_dev_kind(int id);
static void assignment_save(void);
static int assignment_attach(int id, const char *key) {
    int source = assignment_device(id); if (source) return source;
    int found = -1;
    // A reconnect may send input before the watcher has removed its old Android id.
    for (int i = 1; i < PA_SOURCES; i++) if (g_assign_devices[i].present && *key && !strcmp(g_assign_devices[i].key, key) && pad_dev_kind(g_assign_devices[i].id) == -1) {
        g_assign_devices[i].id = id;
        g_assign.input[i] = (pad_assignment_input){0}; g_assign_keys[i] = g_assign_axis_buttons[i] = 0;
        return i + 1;
    }
    for (int i = 1; i < PA_SOURCES; i++) if (!g_assign_devices[i].present && *key && !strcmp(g_assign_devices[i].key, key)) { found = i; break; }
    int known = found >= 0;
    if (found < 0) for (int i = 1; i < PA_SOURCES; i++) if (!g_assign_devices[i].present && !g_assign_devices[i].key[0]) { found = i; break; }
    if (found < 0) for (int i = 1; i < PA_SOURCES; i++) if (!g_assign_devices[i].present) { found = i; g_assign.last_player[i] = g_assign.last_cell[i] = -1; break; }
    if (found < 0) return 0;
    g_assign_devices[found].id = id; g_assign_devices[found].present = 1;
    snprintf(g_assign_devices[found].key, sizeof g_assign_devices[found].key, "%s", key);
    if (atomic_load(&g_assign_active)) { pa_runtime_attach_new(&g_assign, found + 1, known); assignment_save(); }
    else pa_runtime_attach(&g_assign, found + 1);
    return found + 1;
}
static void assignment_axes(int source, uint64_t buttons, const int32_t axis[4]) {
    if (source < 1 || source > PA_SOURCES) return;
    pad_assignment_input *v = &g_assign.input[source - 1]; v->buttons = buttons;
    pa_axes(v, axis, &g_assign_clock); assignment_publish();
}
static void assignment_clear_phone(void) {
    if (!atomic_load(&g_assign_active)) return;
    pthread_mutex_lock(&g_slot_mu); g_assign.input[0] = (pad_assignment_input){0}; assignment_publish(); pthread_mutex_unlock(&g_slot_mu);
}
static void assignment_clear_all(void) {
    if (!atomic_load(&g_assign_active)) return;
    pthread_mutex_lock(&g_slot_mu);
    for (int i = 0; i < PA_SOURCES; i++) g_assign.input[i] = (pad_assignment_input){0};
    memset(g_assign_keys, 0, sizeof g_assign_keys); memset(g_assign_axis_buttons, 0, sizeof g_assign_axis_buttons);
    memset(g_btn, 0, sizeof g_btn); memset(g_ax, 0, sizeof g_ax);
    assignment_publish(); pthread_mutex_unlock(&g_slot_mu);
}
// Caller holds g_slot_mu, or is starting up before the input threads exist.
static void assignment_save(void) {
    char path[700], tmp[720]; snprintf(path, sizeof path, "%s/controller-assignment.txt", g_root); snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w"); if (!f) { LOG("[RED] controller assignment could not be saved"); return; }
    int ok = fprintf(f, "v1\n") >= 0;
    for (int i = 0; i < PA_SOURCES; i++) {
        int p = g_assign.last_player[i], c = g_assign.last_cell[i];
        if (!i && (p < 0 || c < 0)) continue;
        if (!i) ok &= fprintf(f, "%d %d phone\n", p, c) >= 0;
        else if (g_assign_devices[i].key[0]) {
            ok &= fprintf(f, "%d %d ", p, c) >= 0;
            for (const unsigned char *s = (const unsigned char *)g_assign_devices[i].key; *s; s++) ok &= fprintf(f, "%02x", *s) >= 0;
            ok &= fputc('\n', f) != EOF;
        }
    }
    if (fclose(f)) ok = 0;
    if (!ok || rename(tmp, path)) { unlink(tmp); LOG("[RED] controller assignment could not be saved"); }
}
static int assignment_load(void) {
    char path[700], line[256]; snprintf(path, sizeof path, "%s/controller-assignment.txt", g_root);
    FILE *f = fopen(path, "r"); if (!f) return 0;
    if (!fgets(line, sizeof line, f) || strcmp(line, "v1\n")) { fclose(f); return 0; }
    pa_runtime_init(&g_assign); memset(g_assign_devices, 0, sizeof g_assign_devices); int next = 1;
    while (fgets(line, sizeof line, f)) {
        int p, c; char key[128];
        if (sscanf(line, "%d %d %127s", &p, &c, key) != 3 || !((p == -1 && c == -1) || (p >= 0 && p < PA_PLAYERS && c >= 0 && c < PA_CELLS))) continue;
        if (!strcmp(key, "phone")) { if (p >= 0) pa_runtime_move(&g_assign, 1, p, c); continue; }
        size_t n = strlen(key); if (!n || (n & 1) || n / 2 >= sizeof g_assign_devices[0].key || next >= PA_SOURCES) continue;
        char decoded[64]; int valid = 1;
        for (size_t i = 0; i < n / 2; i++) { unsigned v; if (sscanf(key + i * 2, "%2x", &v) != 1 || !v) { valid = 0; break; } decoded[i] = (char)v; }
        if (!valid) continue; decoded[n / 2] = 0;
        snprintf(g_assign_devices[next].key, sizeof g_assign_devices[next].key, "%s", decoded);
        g_assign.last_player[next] = p; g_assign.last_cell[next] = c; next++;
    }
    fclose(f); atomic_store(&g_assign_active, 1); assignment_publish(); return 1;
}
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentStart(JNIEnv *env, jclass cls) {
    (void)env; (void)cls; pthread_mutex_lock(&g_slot_mu);
    if (!atomic_load(&g_assign_active)) {
        pa_runtime_init(&g_assign); pa_runtime_move(&g_assign, 1, 0, -1);
        for (int i = 0; i < g_ndev_key; i++) {
            int id = g_dev_key[i].id, source = assignment_attach(id, g_dev_key[i].key);
            int p = pad_slot_of(&g_slots, (const void *)((uintptr_t)(uint32_t)id + 1));
            if (source && p >= 0 && p < PA_PLAYERS) pa_runtime_move(&g_assign, source, p, -1);
        }
        memset(g_btn, 0, sizeof g_btn); memset(g_ax, 0, sizeof g_ax);
        atomic_store(&g_assign_active, 1); assignment_publish(); assignment_save();
    }
    atomic_store(&g_assign_dialog, 1); pthread_mutex_unlock(&g_slot_mu);
}
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentClose(JNIEnv *env, jclass cls) {
    (void)env; (void)cls; pthread_mutex_lock(&g_slot_mu);
    atomic_store(&g_assign_dialog, 0);
    for (int i = 0; i < PA_SOURCES; i++) g_assign.input[i] = (pad_assignment_input){0};
    memset(g_assign_keys, 0, sizeof g_assign_keys); memset(g_assign_axis_buttons, 0, sizeof g_assign_axis_buttons);
    assignment_publish(); pthread_mutex_unlock(&g_slot_mu);
}
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentMove(JNIEnv *env, jclass cls, jint source, jint player, jint cell) {
    (void)env; (void)cls; pthread_mutex_lock(&g_slot_mu);
    if (atomic_load(&g_assign_active) && pa_runtime_move(&g_assign, source, player, cell)) { assignment_publish(); assignment_save(); }
    pthread_mutex_unlock(&g_slot_mu);
}
JNIEXPORT jintArray JNICALL Java_org_nx2a_ExternalActivity_assignmentSnapshot(JNIEnv *env, jclass cls) {
    (void)cls; jint data[PA_SOURCES * 7]; int n = 0; pthread_mutex_lock(&g_slot_mu);
    for (int i = 0; i < PA_SOURCES; i++) if (g_assign.connected[i]) {
        int p = -1, c = -1; pa_find(&g_assign.slots, i + 1, &p, &c);
        data[n++] = i + 1; data[n++] = i ? g_assign_devices[i].id : -1; data[n++] = p; data[n++] = c;
        data[n++] = g_assign.input[i].axis[0]; data[n++] = g_assign.input[i].axis[1]; data[n++] = g_assign.input[i].buttons != 0;
    }
    pthread_mutex_unlock(&g_slot_mu);
    jintArray out = (*env)->NewIntArray(env, n); if (out) (*env)->SetIntArrayRegion(env, out, 0, n, data); return out;
}
static int jx(JNIEnv *E) { if (!(*E)->ExceptionCheck(E)) return 0; (*E)->ExceptionClear(E); return 1; }
static JavaVM *g_vm; static jclass g_in_cls; static jmethodID g_in_get, g_in_desc, g_in_name, g_in_src, g_in_virt;   // InputDevice for the input thread (input_thread attaches it)
static void pad_key_now(int id, char *out, size_t n) {   // input thread: a controller's descriptor (its name when it has none) before pad_watch learns it; "" when unknown
    JNIEnv *E = NULL; out[0] = 0;
    if (!g_vm || !g_in_cls || (*g_vm)->GetEnv(g_vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) return;
    jobject d = (*E)->CallStaticObjectMethod(E, g_in_cls, g_in_get, id); if (jx(E) || !d) return;
    jmethodID m[2] = { g_in_desc, g_in_name };
    for (int k = 0; k < 2 && !out[0]; k++) {
        jstring s = m[k] ? (*E)->CallObjectMethod(E, d, m[k]) : NULL; const char *c = !jx(E) && s ? (*E)->GetStringUTFChars(E, s, NULL) : NULL;
        if (c) { snprintf(out, n, "%s", c); (*E)->ReleaseStringUTFChars(E, s, c); }
        if (s) (*E)->DeleteLocalRef(E, s);
    }
    (*E)->DeleteLocalRef(E, d);
}
// input thread: a device by pad_watch's test. 1: a controller (not virtual, a gamepad or a joystick); 0: not one; -1: gone (InputDevice.getDevice gives null);
// -2: unknown (Java cannot be asked on this thread)
static int pad_dev_kind(int id) {
    JNIEnv *E = NULL;
    if (!g_vm || !g_in_cls || !g_in_src || !g_in_virt || (*g_vm)->GetEnv(g_vm, (void **)&E, JNI_VERSION_1_6) != JNI_OK) return -2;
    jobject d = (*E)->CallStaticObjectMethod(E, g_in_cls, g_in_get, id); if (jx(E)) return -2; if (!d) return -1;
    jint src = (*E)->CallIntMethod(E, d, g_in_src); jboolean virt = (*E)->CallBooleanMethod(E, d, g_in_virt); int bad = jx(E);
    jstring name = g_in_name ? (*E)->CallObjectMethod(E, d, g_in_name) : NULL;
    const char *nm = !jx(E) && name ? (*E)->GetStringUTFChars(E, name, NULL) : NULL;
    int system_pad = nm && !strcmp(nm, "uinput-xiaomi");
    if (nm) (*E)->ReleaseStringUTFChars(E, name, nm); if (name) (*E)->DeleteLocalRef(E, name);
    (*E)->DeleteLocalRef(E, d);
    return bad ? -2 : !virt && !system_pad && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK);
}
// A physical controller's face buttons by their label (an Xbox controller's A is the game's A) instead of by their position: the game's own prompts name the button
// (A to confirm, B to go back), which an Xbox controller's labels match and its positions do not. Label or position is a property of the player's controller, not of
// the game, so it is the pause menu's Face buttons row (settings.txt labels=, kept per device), or until the player chooses there DM_PAD_LABEL=1 in env.txt
// (DM_PAD_XBOX=1, its first name, still counts). Only a controller is remapped: the on-screen gamepad sends the game's buttons as they are (the Switch layout,
// with A, B, X and Y on the buttons, as the prompts name them). The row changes it at once: the menu's own A and B follow it
static int pad_labels(void) {
    int s = atomic_load(&g_set_labels); if (s >= 0) return s;
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_PAD_LABEL"); if (!e) e = getenv("DM_PAD_XBOX"); on = e && atoi(e) ? 1 : 0; }
    return on;
}
static uint64_t key_bit(int32_t k) {   // Nintendo layout by position: the bottom face button is B, the right one A (as the iOS front end maps)
    if (pad_labels()) switch (k) {   // by label instead: A is A, B is B, X is X, Y is Y (the pause menu and the text entry follow it: A confirms, B erases)
    case AKEYCODE_BUTTON_A: return DM_BTN_A; case AKEYCODE_BUTTON_B: return DM_BTN_B; case AKEYCODE_BUTTON_X: return DM_BTN_X; case AKEYCODE_BUTTON_Y: return DM_BTN_Y;
    default: break;
    }
    switch (k) {
    case AKEYCODE_BUTTON_A: return DM_BTN_B; case AKEYCODE_BUTTON_B: return DM_BTN_A; case AKEYCODE_BUTTON_X: return DM_BTN_Y; case AKEYCODE_BUTTON_Y: return DM_BTN_X;
    case AKEYCODE_BUTTON_L1: return DM_BTN_L; case AKEYCODE_BUTTON_R1: return DM_BTN_R; case AKEYCODE_BUTTON_L2: return DM_BTN_ZL; case AKEYCODE_BUTTON_R2: return DM_BTN_ZR;
    case AKEYCODE_BUTTON_THUMBL: return DM_BTN_LS; case AKEYCODE_BUTTON_THUMBR: return DM_BTN_RS; case AKEYCODE_BUTTON_START: return DM_BTN_PLUS; case AKEYCODE_BUTTON_SELECT: return DM_BTN_MINUS;
    case AKEYCODE_DPAD_UP: return DM_BTN_UP; case AKEYCODE_DPAD_DOWN: return DM_BTN_DOWN; case AKEYCODE_DPAD_LEFT: return DM_BTN_LEFT; case AKEYCODE_DPAD_RIGHT: return DM_BTN_RIGHT;
    default: return 0;
    }
}
static int32_t axis(float v) { return dm_stick_axis(v); }
static uint64_t pad_axis_buttons(const float axes[8]) {
    uint64_t b = 0;
    if (axes[4] > 0.5f) b |= DM_BTN_ZL;
    if (axes[5] > 0.5f) b |= DM_BTN_ZR;
    if (axes[6] < -0.5f) b |= DM_BTN_LEFT;
    if (axes[6] > 0.5f) b |= DM_BTN_RIGHT;
    if (axes[7] < -0.5f) b |= DM_BTN_UP;
    if (axes[7] > 0.5f) b |= DM_BTN_DOWN;
    return b;
}
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentPreview(JNIEnv *env, jclass cls, jint id, jfloat x, jfloat y) {
    (void)env; (void)cls; pthread_mutex_lock(&g_slot_mu);
    int32_t a[4] = {0}; dm_stick_xy(x, -y, &a[0], &a[1]); int source = assignment_device(id);
    if (source) pa_axes(&g_assign.input[source - 1], a, &g_assign_clock);
    pthread_mutex_unlock(&g_slot_mu);
}
JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentPreviewButton(JNIEnv *env, jclass cls, jint id, jboolean down) {
    (void)env; (void)cls; pthread_mutex_lock(&g_slot_mu); int source = assignment_device(id);
    if (source) g_assign.input[source - 1].buttons = down ? 1 : 0;
    pthread_mutex_unlock(&g_slot_mu);
}
static void pad_publish(int p) {   // caller holds g_slot_mu
    uint64_t b = g_btn[p] | (p ? 0 : g_shake_btn) | pad_axis_buttons(g_ax[p]);
    int32_t lx, ly, rx, ry; dm_stick_xy(g_ax[p][0], g_ax[p][1], &lx, &ly); dm_stick_xy(g_ax[p][2], g_ax[p][3], &rx, &ry);
    dm_pad_set_player(p, b, lx, -ly, rx, -ry);   // Android's y grows downward, the Switch's upward
}
static const void *pad_owner(int id) { return (const void *)((uintptr_t)(uint32_t)id + 1); }   // the slot table's key for a device id (never null)
// Devices that sent input and hold no slot, so the input thread asks Java about each once: st 0, not a controller as pad_watch counts one (a keyboard's or a
// remote's keys, `adb shell input`'s virtual device): its input is player 1's, as all input was before, and it takes no slot; 1, a controller that has sent
// only idle reports so far (issue #210's silent system device: it never takes a player); 2, a controller refused because every player is taken (logged once,
// and asked about again only when a player is free, pad_gone). Caller holds g_slot_mu
static struct { int id, st; } g_noslot[16]; static int g_nnoslot;
// The player of a device's input: its slot, taken the first time it sends input that counts (take: a mapped key going down, or an axis past its dead zone or threshold, the
// test pad_mark_used is called on); 0 for a device that is not a controller; -1 for a controller with no player. Caller holds g_slot_mu
static int pad_player(int id, int32_t src, int take) {
    if (g_pad_merge < 0) { const char *e = getenv("DM_PAD_MERGE"); g_pad_merge = e && atoi(e) != 0; }
    if (g_pad_merge) return 0;
    int p = pad_slot_of(&g_slots, pad_owner(id)); if (p >= 0) return p;
    int i = 0; while (i < g_nnoslot && g_noslot[i].id != id) i++;
    if (i == g_nnoslot) {   // its first input: pad_watch's test (not virtual, a gamepad or a joystick); the event's source stands in when Java cannot be asked
        int k = pad_dev_kind(id);
        if (k == -2) k = id >= 0 && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK);
        if (i == 16) { memmove(g_noslot, g_noslot + 1, 15 * sizeof *g_noslot); i = 15; } else g_nnoslot++;
        g_noslot[i].id = id; g_noslot[i].st = k == 1;   // (gone already: pad_watch would not count it either)
        if (k != 1) LOG("[input] device %d is not a controller: its input is player 1's, and it takes no player", id);
    }
    if (!g_noslot[i].st) return 0;
    if (g_noslot[i].st == 2 || !take) return -1;
    const char *key = ""; for (int j = 0; j < g_ndev_key; j++) if (g_dev_key[j].id == id) key = g_dev_key[j].key;
    char now[64]; if (!*key) { pad_key_now(id, now, sizeof now); key = now; }
    int q = pad_slot_named(&g_slots, key);   // a fast reconnect: the same controller back under a new id before pad_watch's next poll freed the old one
    if (q >= 0) { int old = (int)((uintptr_t)g_slots.owner[q] - 1);
        if (pad_dev_kind(old) == -1) { pad_slot_free(&g_slots, g_slots.owner[q]); LOG("[input] controller (device %d) is back as device %d", old, id); } }
    p = pad_slot_take(&g_slots, pad_owner(id), key);
    if (p < 0) { g_noslot[i].st = 2; LOG("[input] controller (device %d): all %d players are taken, it is not used until one is free", id, DM_PLAYERS); return -1; }
    g_noslot[i] = g_noslot[--g_nnoslot];   // (it holds a slot now)
    g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]);
    LOG("[input] controller (device %d) is player %d (npad %#x)", id, p + 1, dm_player_npad(p));
    return p;
}
static void pad_learn(int id, const char *key) {   // pad_watch: a controller's descriptor, kept for when it takes a slot (and on the slot it holds already)
    pthread_mutex_lock(&g_slot_mu);
    int i = 0; while (i < g_ndev_key && g_dev_key[i].id != id) i++;
    if (i == 16) { memmove(g_dev_key, g_dev_key + 1, 15 * sizeof *g_dev_key); i = 15; } else if (i == g_ndev_key) g_ndev_key++;
    g_dev_key[i].id = id; snprintf(g_dev_key[i].key, sizeof g_dev_key[i].key, "%s", key);
    if (atomic_load(&g_assign_active)) { assignment_attach(id, key); assignment_publish(); }
    int p = pad_slot_of(&g_slots, pad_owner(id)); if (p >= 0) snprintf(g_slots.last[p], sizeof g_slots.last[p], "%s", key);
    pthread_mutex_unlock(&g_slot_mu);
}
static void pad_gone(int id) {   // pad_watch: the device went; its player is free, with nothing left pressed, and a controller refused for want of a player may take it
    pthread_mutex_lock(&g_slot_mu);
    if (atomic_load(&g_assign_active)) { int source = assignment_device(id); if (source) { pa_runtime_detach(&g_assign, source); g_assign_devices[source - 1].present = 0; g_assign_keys[source - 1] = g_assign_axis_buttons[source - 1] = 0; assignment_publish(); } }
    for (int i = 0; i < g_ndev_key; i++) if (g_dev_key[i].id == id) { g_dev_key[i] = g_dev_key[--g_ndev_key]; break; }
    int p = pad_slot_free(&g_slots, pad_owner(id));
    for (int i = 0; i < g_nnoslot; ) if (g_noslot[i].id == id) g_noslot[i] = g_noslot[--g_nnoslot]; else { if (p >= 0 && g_noslot[i].st == 2) g_noslot[i].st = 1; i++; }
    if (p >= 0) { g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]); if (!atomic_load(&g_assign_active)) { pad_publish(p); dm_pad_players(pad_slot_mask(&g_slots) | 1); } LOG("[input] player %d is free", p + 1); }
    // player 1's controller went: its rumble back to the phone until the next player 1 sends input (pad_mark_used); pad_watch hands it back only when no controller is
    // in use, so with player 2's still in use the game's rumble went to a device that was gone. (Under the lock: a controller taking player 1 next routes it after this)
    if (p == 0 && !atomic_load(&g_assign_active)) dm_haptics_android_device(-1);
    pthread_mutex_unlock(&g_slot_mu);
}
// ---- the on-screen gamepad (overlay_layout.h): a pointer that goes down on a control keeps it until it lifts; every other pointer is the game's touch screen ----
static _Atomic int g_overlay = 1;   // shown until a controller sends input, restored at the next touch if enabled
static _Atomic int g_pads;          // controllers attached and used (pad_watch), for the vibration handoff
static _Atomic int g_pad_in = -1;   // the device that last sent a controller's input (handle_event), which pad_watch then counts
static _Atomic int g_knob[2][2];    // the sticks' knob offsets, in 1/10000 of the stick radius
static _Atomic int64_t g_press_t[16], g_menu_t, g_stick_t[2];   // when each overlay button (by DM_BTN_* bit), the menu button and each stick went down, 0 = not held
static _Atomic uint64_t g_touch_btn;   // the overlay buttons held, cleared by the menu or keyboard
static int64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec; }
// A system input device can report itself as an active controller (issues #22, #210). The saved choice must still work, and the menu must stay reachable.
// Touch passthrough (g_set_touch): 3 draws the menu button alone, with no other control drawn or answering a touch, so every other finger is the game's touch
// screen. The menu button stays: it is the way back to the pause menu, and to turning touch mode off again (Back and a controller's Menu key open the menu too,
// handle_event). g_overlay stays as it was: turning it off shows the gamepad as it would have been
int dm_overlay_visible(void) {
    if (atomic_load(&g_set_touch)) return 3;
    if (atomic_load(&g_assign_active)) { int p, c; pthread_mutex_lock(&g_slot_mu); int assigned = pa_find(&g_assign.slots, 1, &p, &c); pthread_mutex_unlock(&g_slot_mu); return atomic_load(&g_set_overlay) && assigned ? 1 : 2; }
    return atomic_load(&g_set_overlay) && atomic_load(&g_overlay) ? 1 : 2;
}
int dm_overlay_layout(void) {   // the phone's layout in a window at least OV_PHONE_ASPECT wide for its height (overlay_layout.h)
    static int last_w = -1, last_h = -1, last_x = -1, phone;
    ANativeWindow *w = phone_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, wh = w ? ANativeWindow_getHeight(w) : 0, ext = dm_external_active();
    if (ww != last_w || wh != last_h || ext != last_x) { last_w = ww; last_h = wh; last_x = ext; phone = ov_layout_for_size(ww, wh);   // (an external display takes the band away: ov_band)
        if (wh > 0) LOG("[overlay] window %dx%d: the %s layout", ww, wh, phone ? "phone" : "tablet"); }
    return phone;
}
int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) {   // (the editor's own while it is open)
    if (layout < 0 || layout > 1 || ctl < 0 || ctl >= OV_N) return 0;
    _Atomic int *c = g_cust[atomic_load(&g_edit) ? 1 : 0][layout][ctl]; int cx = atomic_load(&c[0]), cy = atomic_load(&c[1]), z = atomic_load(&c[2]);
    *s = z ? z / 1000.0f : 1;
    if (!cx || !cy) return 0;
    *x = (cx - 1) / 10000.0f; *y = (cy - 1) / 10000.0f; return 1;
}
int dm_overlay_custom_ver(void) { return atomic_load(&g_cust_ver); }
int dm_overlay_hidden(int layout, int ctl) {
    return layout >= 0 && layout <= 1 && ctl >= 0 && ctl < OV_N
        && (atomic_load(&g_cust[atomic_load(&g_edit) ? 1 : 0][layout][ctl][3]) || (OV_LAYOUTS[layout][ctl].kind == OV_MENU && !atomic_load(&g_menu_btn)));
}
int dm_overlay_off(int layout, int ctl) { return !atomic_load(&g_edit) && dm_overlay_hidden(layout, ctl); }
float dm_overlay_opacity(void) { return atomic_load(&g_set_opacity) / 100.0f; }
float dm_menu_btn_fade(int64_t now) {
    if (!atomic_load(&g_set_menu_autohide) || atomic_load(&g_edit) || atomic_load(&g_menu)) return 1.0f;
    int64_t rem = atomic_load(&g_menu_reveal_until) - now;
    if (rem <= 0) return 0.0f;
    return rem < MENU_FADE_NS ? (float)rem / (float)MENU_FADE_NS : 1.0f;
}
static void cust_place(int set, int l, int i, float x, float y) { atomic_store(&g_cust[set][l][i][0], 1 + (int)lroundf(x * 10000)); atomic_store(&g_cust[set][l][i][1], 1 + (int)lroundf(y * 10000)); }
int64_t dm_overlay_pressed(int ctl, uint64_t bit) {
    if (ctl < 0 || ctl >= OV_N) return 0;
    if (OV_CTLS[ctl].kind == OV_MENU) return atomic_load(&g_menu_t);
    if (OV_CTLS[ctl].kind == OV_STICK_L || OV_CTLS[ctl].kind == OV_STICK_R) return atomic_load(&g_stick_t[OV_CTLS[ctl].kind == OV_STICK_R]);
    if (OV_CTLS[ctl].kind == OV_BUTTON) bit = OV_CTLS[ctl].btn;
    return bit && bit < 1u << 16 ? atomic_load(&g_press_t[__builtin_ctzll(bit)]) : 0;
}
static int g_dpi;   // the display's density (AConfiguration), 0 = unknown
int dm_overlay_dpi(void) { return g_dpi; }
float dm_overlay_scale(void) {
    static int last_w = -1, last_h = -1, last_x = -1; static float s = 1;
    ANativeWindow *w = phone_window(); int ww = w ? ANativeWindow_getWidth(w) : 0, h = w ? ANativeWindow_getHeight(w) : 0, ext = dm_external_active();
    if (h != last_h || ww != last_w || ext != last_x) { last_w = ww; last_h = h; last_x = ext; s = 1;   // (the width picks the layout, whose buttons are sized for its form factor)
        { float y0, bh; if (ov_band((float)ww, (float)h, &y0, &bh)) h = (int)bh; }   // (the band under the picture is the gamepad's window: overlay_layout.h ov_band)
        float face = 0.1f; const ov_ctl *L = OV_CTLS; for (int i = 0; i < OV_N; i++) if (L[i].kind == OV_BUTTON && L[i].btn == DM_BTN_A) face = L[i].w;   // A's width, in window heights
        if (h > 0 && g_dpi > 0 && g_dpi < 0xfffe) { float mm = face * (float)h / (float)g_dpi * 25.4f; s = OV_MIN_MM / mm; if (s < 1) s = 1; if (s > 1.45f) s = 1.45f; s = ov_fit_scale(OV_CTLS, (float)ww, (float)h, s); }   // (no further than the controls fit the window)
        LOG("[overlay] window %dx%d, density %d dpi: face buttons %.1f mm, controls x%.2f", ww, h, g_dpi, h > 0 && g_dpi > 0 && g_dpi < 0xfffe ? face * h / g_dpi * 25.4f : 0, s); }
    return s;
}
void dm_overlay_knob(int stick, float *dx, float *dy) { *dx = atomic_load(&g_knob[stick][0]) / 10000.0f; *dy = atomic_load(&g_knob[stick][1]) / 10000.0f; }
static _Atomic int g_stick_at[2][2];   // Stick area half screen: a held stick's centre, x + 1, y + 1 in 1/10000 of the window's width and height (0 = at its place)
int dm_overlay_stick_zone(void) { return atomic_load(&g_set_zone); }
int dm_overlay_display(void) { return atomic_load(&g_set_display); }   // gfx_vk_present.c: Fit, Fill or Stretch (overlay_layout.h ov_fit)
int dm_overlay_stick_at(int stick, float W, float H, float b[4]) {
    int x = atomic_load(&g_stick_at[stick & 1][0]), y = atomic_load(&g_stick_at[stick & 1][1]);
    if (!x || !y) return 0;
    b[0] = (x - 1) / 10000.0f * W; b[1] = (y - 1) / 10000.0f * H; return 1;
}
static void stick_at_clear(void) { for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_stick_at[s][a], 0); }
// Geometry and state come from the same tables and saved settings as native hit-testing.
JNIEXPORT jfloatArray JNICALL Java_org_nx2a_ExternalActivity_externalOverlay(JNIEnv *env, jclass cls, jint width, jint height) {
    (void)cls;
    if (width <= 0 || height <= 0) return NULL;
    int layout = ov_layout_for_size(width, height);
    jfloat values[6 + OV_N * 9];
    int state = dm_menu_state();
    values[0] = layout; values[1] = dm_overlay_scale(); values[2] = dm_overlay_opacity(); values[3] = state < 0 ? -1 : state & 0xffffff;
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &OV_LAYOUTS[layout][i]; float b[4], kx = 0, ky = 0;
        ov_box(c, (float)width, (float)height, b);
        if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) { dm_overlay_knob(c->kind == OV_STICK_R, &kx, &ky); dm_overlay_stick_at(c->kind == OV_STICK_R, (float)width, (float)height, b); }
        uint64_t held = 0;
        if (c->kind == OV_DPAD) { for (int d = 0; d < 4; d++) if (dm_overlay_pressed(i, OV_DPAD_BITS[d])) held |= 1u << d; }
        else if (dm_overlay_pressed(i, 0)) held = 1;
        jfloat *v = &values[4 + i * 9];
        // v[0] = -1: hidden by the player (ExternalActivity draws nothing of it). The menu button stays: the second screen's own way to the menu, beside the game
        v[0] = ov_off(c) && c->kind != OV_MENU ? -1 : c->kind; v[1] = b[0]; v[2] = b[1]; v[3] = b[2]; v[4] = b[3]; v[5] = (jfloat)held; v[6] = kx; v[7] = ky; v[8] = ov_cscale(c);
    }
    values[4 + OV_N * 9] = dm_overlay_visible();
    values[5 + OV_N * 9] = OVM_VIEW_ROWS;   // the menu's rows (ExternalActivity's drawMenu and drawEditor: the panel's height and fit)
    jfloatArray out = (*env)->NewFloatArray(env, (jsize)(6 + OV_N * 9));
    if (out) (*env)->SetFloatArrayRegion(env, out, 0, (jsize)(6 + OV_N * 9), values);
    return out;
}
static int g_ptr_ctl[32];   // pointer id → control index + 1 (0 = the touch screen)
static float g_ptr_origin[32][2];
static int ctl_at(float x, float y, float W, float H) {   // the control under (x, y) in pixels, -1 if none (in the layout editor: every control, shown or not)
    int best = -1, vis = atomic_load(&g_edit) ? 1 : dm_overlay_visible(), shown = vis == 1; float bd = 1e9f;
    if (!vis) return -1;   // no overlay at all (dm_overlay_visible's weak default without a front end): every touch is the game's
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &OV_CTLS[i]; if (!shown && c->kind != OV_MENU) continue;   // 2 and touch passthrough (3): only the menu button answers, the rest is the game's
        if (ov_off(c)) continue;   // hidden by the player in the layout editor
        float b[4]; ov_box(c, W, H, b);
        float d = ov_sdf(c, b, x - b[0], y - b[1]), reach = ov_reach(c, b, H), m = fminf(b[2], b[3]);
        if (d < reach && (d + m) / (m + reach) < bd) { bd = (d + m) / (m + reach); best = i; }   // between two, the one the touch is deeper into, for its size
    }
    if (shown && !atomic_load(&g_edit) && (best < 0 || (OV_CTLS[best].kind == OV_BUTTON && (OV_CTLS[best].btn & (DM_BTN_A | DM_BTN_B | DM_BTN_X | DM_BTN_Y))))) {
        uint64_t pair = ov_face_combo(OV_CTLS, x, y, W, H);
        if (pair) for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_BUTTON && (OV_CTLS[i].btn & pair)) return i;
    }
    return best;
}
// dragging the menu button: the pointer holding it, whether it has moved past OV_DRAG_SLOP, where it went down and the finger's offset from the button's centre
static struct { int id, moved; float x0, y0, gx, gy; } g_drag = {-1};
static void menu_grab(int id, const ov_ctl *m, float x, float y, float W, float H) {
    float b[4]; ov_box(m, W, H, b);
    g_drag.id = id; g_drag.moved = 0; g_drag.x0 = x; g_drag.y0 = y; g_drag.gx = b[0] - x; g_drag.gy = b[1] - y;
}
static void menu_drag(const ov_ctl *m, float x, float y, float W, float H) {   // the button follows the finger once it has moved, kept whole on the screen
    if (!g_drag.moved && hypotf(x - g_drag.x0, y - g_drag.y0) < OV_DRAG_SLOP * H) return;
    g_drag.moved = 1;
    float b[4]; ov_box(m, W, H, b);
    float fx, fy; ov_drag_place(x + g_drag.gx, y + g_drag.gy, b[2], b[3], W, H, 0, &fx, &fy); int l, i = ov_index(m, &l);   // (against the band under the picture, if any)
    cust_place(0, l, i, fx, fy); atomic_fetch_add(&g_cust_ver, 1);
}

// ---- controllers attached: InputDevice's list, read once a second through JNI (a code-less NativeActivity has no InputManager listener). A device counts
// when it is a gamepad or a joystick and not virtual (the tablet's own keys, touch screen and pen are neither), and once it has sent input: Xiaomi phones
// keep a system device "uinput-xiaomi" attached for good that says it is a gamepad (issues #22, #210). The count controls vibration routing.
// When the last used controller goes, the overlay can return and vibration returns to the phone ----
static void *pad_watch(void *a) {
    JavaVM *vm = a; JNIEnv *E; pthread_setname_np(pthread_self(), "padwatch");
    if ((*vm)->AttachCurrentThread(vm, &E, NULL) != JNI_OK) { LOG("[RED] [input] cannot attach to the Java VM: attached controllers are not watched"); return NULL; }
    jclass cID = (*E)->FindClass(E, "android/view/InputDevice");
    jmethodID mIds = cID ? (*E)->GetStaticMethodID(E, cID, "getDeviceIds", "()[I") : NULL, mGet = cID ? (*E)->GetStaticMethodID(E, cID, "getDevice", "(I)Landroid/view/InputDevice;") : NULL;
    jmethodID mSrc = cID ? (*E)->GetMethodID(E, cID, "getSources", "()I") : NULL, mVirt = cID ? (*E)->GetMethodID(E, cID, "isVirtual", "()Z") : NULL;
    jmethodID mName = cID ? (*E)->GetMethodID(E, cID, "getName", "()Ljava/lang/String;") : NULL;
    jmethodID mDesc = cID ? (*E)->GetMethodID(E, cID, "getDescriptor", "()Ljava/lang/String;") : NULL; jx(E);   // optional: the name stands in without it
    jmethodID mVen = cID ? (*E)->GetMethodID(E, cID, "getVendorId", "()I") : NULL, mProd = cID ? (*E)->GetMethodID(E, cID, "getProductId", "()I") : NULL;
    if (jx(E) || !mIds || !mGet || !mSrc || !mVirt || !mName || !mVen || !mProd) { LOG("[RED] [input] InputDevice methods missing: attached controllers are not watched"); return NULL; }
    int prev[16], used[16], np = 0;
    for (;;) {
        int ids[16], on[16], n = 0, nu = 0, in = atomic_load(&g_pad_in);
        jintArray arr = (*E)->CallStaticObjectMethod(E, cID, mIds);
        if (!jx(E) && arr) {
            jsize len = (*E)->GetArrayLength(E, arr); jint *v = (*E)->GetIntArrayElements(E, arr, NULL);
            for (jsize i = 0; v && i < len && n < 16; i++) {
                jobject d = (*E)->CallStaticObjectMethod(E, cID, mGet, v[i]); if (jx(E) || !d) continue;
                jint src = (*E)->CallIntMethod(E, d, mSrc); jboolean virt = (*E)->CallBooleanMethod(E, d, mVirt);
                if (!jx(E) && !virt && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)) {
                    int known = 0, was = 0; for (int k = 0; k < np; k++) if (prev[k] == v[i]) { known = 1; was = used[k]; }
                    ids[n] = v[i]; on[n] = was || v[i] == in; nu += on[n];
                    if (!known) {
                        jstring s = (*E)->CallObjectMethod(E, d, mName); const char *nm = !jx(E) && s ? (*E)->GetStringUTFChars(E, s, NULL) : NULL;
                        jint ven = (*E)->CallIntMethod(E, d, mVen), prod = (*E)->CallIntMethod(E, d, mProd); jx(E);
                        LOG("[input] controller attached: %s (device %d, sources 0x%x, %04x:%04x)", nm ? nm : "?", v[i], src, ven, prod);
                        jstring ds = mDesc ? (*E)->CallObjectMethod(E, d, mDesc) : NULL; const char *dk = !jx(E) && ds ? (*E)->GetStringUTFChars(E, ds, NULL) : NULL;
                        if (!nm || strcmp(nm, "uinput-xiaomi")) pad_learn(v[i], dk && *dk ? dk : nm ? nm : "");
                        if (dk) (*E)->ReleaseStringUTFChars(E, ds, dk);
                        if (ds) (*E)->DeleteLocalRef(E, ds);
                        if (nm) (*E)->ReleaseStringUTFChars(E, s, nm);
                        if (s) (*E)->DeleteLocalRef(E, s);
                    }
                    if (on[n] && !was) LOG("[input] controller in use (device %d)", v[i]);
                    n++;
                }
                (*E)->DeleteLocalRef(E, d);
            }
            if (v) (*E)->ReleaseIntArrayElements(E, arr, v, JNI_ABORT);
            (*E)->DeleteLocalRef(E, arr);
        }
        for (int k = 0; k < np; k++) { int still = 0; for (int i = 0; i < n; i++) still |= ids[i] == prev[k]; if (!still) { LOG("[input] controller detached (device %d)", prev[k]); pad_gone(prev[k]); } }
        if (atomic_exchange(&g_pads, nu) && !nu) {   // the last one went: the device's motor for rumble
            atomic_store(&g_overlay, 1); if (!atomic_load(&g_assign_active)) dm_haptics_android_device(-1);
            LOG("[input] no controller in use: vibration returns to the phone");
        }
        memcpy(prev, ids, sizeof ids); memcpy(used, on, sizeof on); np = n;
        sleep(1);
    }
    return NULL;
}

// ---- temperatures for the frame rate counter (gfx_vk_present.c ov_fps): read every 2 s while the counter is shown ----
// Battery: the sticky ACTION_BATTERY_CHANGED intent's "temperature" (tenths of a degree), which any app may read. Chip: the hottest of the kernel's
// thermal zones whose type starts with "cpu" or "gpu" and whose temp file the app may read (SELinux keeps them from apps on some phones: then none).
static _Atomic int g_temp_soc = -1000, g_temp_bat = -1000;   // whole degrees C; -1000 = not known
static _Atomic int64_t g_temp_want;                           // when the counter last asked (CLOCK_MONOTONIC ns)
void dm_android_temps(int *soc, int *bat) { atomic_store(&g_temp_want, mono_ns()); *soc = atomic_load(&g_temp_soc); *bat = atomic_load(&g_temp_bat); }
static void *temp_watch(void *a) {
    JavaVM *vm = a; JNIEnv *E = NULL; pthread_setname_np(pthread_self(), "tempwatch");
    char zones[64][64]; int nz = 0;
    for (int i = 0; i < 200 && nz < 64; i++) {   // the chip's zones the app can read
        char p[96], t[48] = {0}; snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/type", i); FILE *f = fopen(p, "r"); if (!f) { if (errno == ENOENT) break; continue; }
        if (!fgets(t, sizeof t, f)) t[0] = 0; fclose(f);
        if (strncmp(t, "cpu", 3) && strncmp(t, "gpu", 3)) continue;
        if (strstr(t, "trip")) continue;   // a trip point's limit, not a sensor (Galaxy Z Fold: cpu-hw-trip-0 always 105000)
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/mode", i); f = fopen(p, "r");
        if (f) { char m[16] = {0}; if (!fgets(m, sizeof m, f)) m[0] = 0; fclose(f); if (!strncmp(m, "disabled", 8)) continue; }   // a zone the kernel does not poll
        snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", i); f = fopen(p, "r"); if (!f) continue; long v; int ok = fscanf(f, "%ld", &v) == 1; fclose(f);
        if (ok) snprintf(zones[nz++], sizeof zones[0], "%s", p);
    }
    jobject filter = NULL; jmethodID mReg = NULL, mInt = NULL;
    if ((*vm)->AttachCurrentThread(vm, &E, NULL) == JNI_OK) {
        jclass cF = (*E)->FindClass(E, "android/content/IntentFilter"); jmethodID mF = cF ? (*E)->GetMethodID(E, cF, "<init>", "(Ljava/lang/String;)V") : NULL;
        jstring act = (*E)->NewStringUTF(E, "android.intent.action.BATTERY_CHANGED");
        jobject fl = mF && act ? (*E)->NewObject(E, cF, mF, act) : NULL; if (!jx(E) && fl) filter = (*E)->NewGlobalRef(E, fl);
        jclass cA = (*E)->GetObjectClass(E, g_act->clazz);
        mReg = cA ? (*E)->GetMethodID(E, cA, "registerReceiver", "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;") : NULL;
        jclass cI = (*E)->FindClass(E, "android/content/Intent"); mInt = cI ? (*E)->GetMethodID(E, cI, "getIntExtra", "(Ljava/lang/String;I)I") : NULL;
        if (jx(E)) mReg = NULL;
    }
    LOG("[perf] temperatures for the counter: %d chip zones readable, battery %s", nz, filter && mReg && mInt ? "from the battery intent" : "not readable");
    if (!nz && !(filter && mReg && mInt)) return NULL;
    for (;;) {
        struct timespec d = {2, 0}; nanosleep(&d, NULL);
        if (mono_ns() - atomic_load(&g_temp_want) > 5000000000ll) continue;   // the counter is off
        long hi = -1000000;
        for (int i = 0; i < nz; i++) { FILE *f = fopen(zones[i], "r"); long v; if (f) { if (fscanf(f, "%ld", &v) == 1) { if (v > 1000) v /= 1000; if (v > hi && v < 200) hi = v; } fclose(f); } }   // millidegrees on most kernels
        if (nz) atomic_store(&g_temp_soc, hi > -1000000 ? (int)hi : -1000);
        if (filter && mReg && mInt) {
            jobject in = (*E)->CallObjectMethod(E, g_act->clazz, mReg, NULL, filter); jstring k = (*E)->NewStringUTF(E, "temperature");
            jint t = in && k && !jx(E) ? (*E)->CallIntMethod(E, in, mInt, k, -10000) : -10000; if (jx(E)) t = -10000;
            atomic_store(&g_temp_bat, t > -10000 ? (t + 5) / 10 : -1000);
            if (in) (*E)->DeleteLocalRef(E, in); if (k) (*E)->DeleteLocalRef(E, k);
        }
    }
    return NULL;
}

// ---- the pause menu: the game is held while it is open; touches and a controller's keys go to it. Two tabs (overlay_layout.h OVM_TAB_ITEMS): the gamepad's
// settings (shown, opacity, the layout editor, rumble, a controller's face buttons) and the game's (the frame rate counter, the mode, exporting and importing the save);
// Resume under them ----
static _Atomic int g_menu_hi = -1, g_menu_tab;   // the highlighted row (a controller's selection, or the row a finger is on), -1 none; the open tab
static _Atomic int g_menu_scroll;
int dm_menu_scroll_position(void) { return atomic_load(&g_menu_scroll); }
static _Atomic int g_menu_exit_armed;   // Exit game asked once (the bottom row's left half): the draw shows "Exit game?" and the next press on it ends the game
int dm_menu_exit_armed(void) { return atomic_load(&g_menu_exit_armed); }
static int g_menu_ptr = -1, g_menu_row = -2;
static float g_menu_down_y; static int g_menu_down_scroll, g_menu_scrolled, g_menu_can_scroll;
static _Atomic int g_tx_ver;   // the text entry's edit count: the panel is drawn again when it changes
static _Atomic int g_ed_st;    // the layout editor's state for dm_menu_state (overlay_layout.h OVE_ST)
static _Atomic int g_sp_on, g_sp_hi = -1, g_sp_ver;   // the save picker (below): open, its highlighted row, its edit count
static _Atomic int g_sv_st, g_sv_n;                   // Export save: its outcome (overlay_layout.h OVX_*), the exports made
int dm_menu_state(void) {
    if (atomic_load(&g_tx_on)) return OVT_ST | (atomic_load(&g_tx_ver) & 0xffff);   // the text entry's panel (gfx_vk_present.c ov_text_panel)
    if (!atomic_load(&g_menu)) return -1;
    if (atomic_load(&g_edit)) return OVE_ST | atomic_load(&g_ed_st);
    if (atomic_load(&g_sp_on)) return OVS_ST | (atomic_load(&g_sp_hi) + 1) << 4 | (atomic_load(&g_sp_ver) & 255) << 20;
    int tab = atomic_load(&g_menu_tab);
    if (tab == OVM_TAB_LAN && !dm_lan_on()) atomic_store(&g_menu_tab, tab = 0);
    if (tab == OVM_TAB_LAN) lan_refresh();   // the Multiplayer tab: its change count in place of the export's bits (overlay_layout.h)
    int low = tab == OVM_TAB_LAN ? (atomic_load(&g_lan_ver) & 63) << 20 : (atomic_load(&g_sv_st) & 7) << 20 | (atomic_load(&g_sv_n) & 3) << 24;
    int hi = atomic_load(&g_menu_hi) + 1, slider = tab == 0 ? (atomic_load(&g_set_opacity) - OV_OPACITY_MIN) / 5 : tab == 1 ? atomic_load(&g_set_sharp) / 25 : 0;   // (overlay_layout.h)
    return atomic_load(&g_set_overlay) | atomic_load(&g_set_rumble) << 1 | (dm_opmode() != 0) << 2 | atomic_load(&g_set_fps) << 3 | (hi & 15) << 4 | (hi >> 4 & 1) << 13 |
           (tab & 1) << 8 | (tab >> 1 & 1) << 19 | (tab >> 2 & 1) << 26 | (atomic_load(&g_fps_ver) & 3) << 29 | (slider & 15) << 9 |
           low | pad_labels() << 28 | atomic_load(&g_set_sr) << 23 |
           atomic_load(&g_menu_exit_armed) << 27;   // (sv_n narrowed to 2 bits for the tab's third bit at 26, and the Exit game's armed bit at 27: the panel's cache key must change when it arms, or "Exit game?" is not drawn)
}
int dm_touch_passthrough(void) { return atomic_load(&g_set_touch) != 0; }   // gfx_vk_present.c: the Touch input row reads it; hle_touch.c takes the docked mapping from DM_TOUCH_DOCKED alone
int dm_ui_zh(void) {
    const char *e = getenv("DM_UI_LANG");
    if (e && *e) return e[0] == 'z' || e[0] == 'Z';
    static _Atomic int sys = -1;
    int cur = atomic_load(&sys);
    if (cur >= 0) return cur;
    char loc[PROP_VALUE_MAX] = "";
    if (!__system_property_get("persist.sys.locale", loc) || !loc[0])
        if (!__system_property_get("ro.product.locale", loc) || !loc[0])
            __system_property_get("persist.sys.language", loc);
    cur = (loc[0] == 'z' || loc[0] == 'Z') && (loc[1] == 'h' || loc[1] == 'H');
    atomic_store(&sys, cur);
    return cur;
}
// gfx_vk_present.c draws the counter: not while the menu holds the game, except under the pause menu's Counter and Style tabs, where it shows what they change
int dm_overlay_fps(void) { return atomic_load(&g_menu) ? (atomic_load(&g_menu_tab) == 2 || atomic_load(&g_menu_tab) == 3) && !atomic_load(&g_edit) && !atomic_load(&g_sp_on) && !atomic_load(&g_tx_on) : atomic_load(&g_set_fps); }
int dm_overlay_sr(void) { return atomic_load(&g_set_sr); }   // gfx_vk_present.c: the present pass upscales with SGSR 1.0 when the picture grows
int dm_overlay_sharp(void) { return atomic_load(&g_set_sharp); }   // its Sharpness, percent
static void menu_open(int hi) {
    if (!atomic_load(&g_running) || atomic_exchange(&g_menu, 1)) return;
    atomic_store(&g_menu_hi, hi); atomic_store(&g_menu_scroll, 0); g_menu_ptr = -1;
    if (atomic_load(&g_sv_st) != OVX_BUSY) atomic_store(&g_sv_st, OVX_IDLE);   // the last export's note goes (one still copying stays)
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); atomic_store(&g_touch_btn, 0);   // nothing stays pressed in the game
    for (int i = 0; i < 16; i++) atomic_store(&g_press_t[i], 0);
    for (int s = 0; s < 2; s++) { atomic_store(&g_stick_t[s], 0); for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], 0); }
    stick_at_clear();
    if (atomic_load(&g_assign_active)) assignment_clear_all();
    else if (g_pad_used) { pthread_mutex_lock(&g_slot_mu); for (int p = 0; p < DM_PLAYERS; p++) { g_btn[p] = 0; memset(g_ax[p], 0, sizeof g_ax[p]); pad_publish(p); } pthread_mutex_unlock(&g_slot_mu); }
    for (int i = 0; i < 32; i++) g_ptr_ctl[i] = 0;
    g_menu_reveal_ptr = -1;
    dm_haptics_suspend(4, 1);   // (bits 1 and 2 are the iOS front end's reasons)
    hold_sync(); dm_overlay_redraw();
    LOG("[menu] opened: %s", lan_play() ? "the game goes on behind it (Local Play is on)" : "the game is paused");
}
static void ed_cancel(void); static void sp_back(void);
static void menu_close(void) {
    if (atomic_load(&g_edit)) { ed_cancel(); return; }   // the editor first: its changes are kept or thrown away before the game goes on
    if (atomic_load(&g_sp_on)) { sp_back(); return; }    // the save picker: back a step
    if (!atomic_exchange(&g_menu, 0)) return;
    assignment_clear_all();
    g_menu_ptr = -1; atomic_store(&g_menu_t, 0); atomic_store(&g_menu_reveal_until, 0);
    atomic_store(&g_menu_exit_armed, 0);   // an armed Exit game goes back to plain when the menu closes any other way (a touch outside, Back, +)
    hold_sync(); dm_haptics_suspend(4, 0); dm_overlay_redraw();
    LOG("[menu] closed: the game goes on (gamepad %s, opacity %d%%, sticks %s, rumble %s, face buttons by %s, frame rate %s %#x, super resolution %s (%d%% sharp), display %s, %s, %s)", atomic_load(&g_set_overlay) ? "on" : "off", atomic_load(&g_set_opacity),
        atomic_load(&g_set_zone) ? "half screen" : "circle",
        atomic_load(&g_set_rumble) ? "on" : "off", pad_labels() ? "label" : "position", atomic_load(&g_set_fps) ? "shown" : "hidden", atomic_load(&g_fps_opts), atomic_load(&g_set_sr) ? "on" : "off",
        atomic_load(&g_set_sharp), (const char *[]){"fit", "fill", "stretch"}[atomic_load(&g_set_display) % OV_DISPLAY_N], dm_opmode() ? "docked" : "handheld",
        atomic_load(&g_set_touch) ? "touch passthrough: the game's touch screen" : "touch input: the gamepad");
}
static void menu_sharp(int v) {   // the Sharpness slider: whole 25 percent steps, drawn at once and saved when the finger lifts or with each controller step
    v = v < 0 ? 0 : v > 100 ? 100 : (v + 12) / 25 * 25;
    if (atomic_exchange(&g_set_sharp, v) != v) { dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_opacity(int v) {   // the slider: a new value is drawn at once and saved when the finger lifts (menu_touch) or with each controller step
    v = v < OV_OPACITY_MIN ? OV_OPACITY_MIN : v > OV_OPACITY_MAX ? OV_OPACITY_MAX : v;
    if (atomic_exchange(&g_set_opacity, v) != v) { dm_haptics_android_tap(); dm_overlay_redraw(); }
}
static void menu_display(int v) {   // Display: the next present places the picture so (it is drawn again at once, under the menu)
    v = v < 0 ? 0 : v >= OV_DISPLAY_N ? OV_DISPLAY_N - 1 : v;
    if (atomic_exchange(&g_set_display, v) != v) { atomic_fetch_add(&g_fps_ver, 1); settings_save(); dm_haptics_android_tap(); dm_overlay_redraw(); }   // (the change count draws the panel again)
}
static void menu_tab(int t) { int n = ov_menu_tabs(); t = (t % n + n) % n; if (atomic_exchange(&g_menu_tab, t) != t) { atomic_store(&g_menu_scroll, 0); dm_haptics_android_tap(); } dm_overlay_redraw(); }
static void ed_open(void); static void sp_open(void); static void save_export(void);
static void menu_java(jmethodID method, const char *name) {
    if (!g_act || !g_act->vm || !g_act->clazz || !method) return;
    JNIEnv *e = NULL; int attached = 0;
    if ((*g_act->vm)->GetEnv(g_act->vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_act->vm)->AttachCurrentThread(g_act->vm, &e, NULL) != JNI_OK) return;
        attached = 1;
    }
    (*e)->CallVoidMethod(e, g_act->clazz, method);
    if ((*e)->ExceptionCheck(e)) { (*e)->ExceptionClear(e); LOG("[menu] %s is unavailable", name); }
    if (attached) (*g_act->vm)->DetachCurrentThread(g_act->vm);
}
// Exit game (the pause menu's bottom row's left half): the activity finishes the way Android ends it — Activity.finish()
// through JNI, never a hard exit: the game may be mid-write, and its saves commit atomically (#463). The menu runs
// on the input thread, so attach like menu_audio; a resume before the destroy finishes again (g_quit, on_resume).
static void menu_exit(void) {
    if (!g_act || !g_act->vm || !g_act->clazz) { LOG("[RED] [menu] no activity to finish"); return; }
    JNIEnv *e = NULL; int attached = 0;
    if ((*g_act->vm)->GetEnv(g_act->vm, (void **)&e, JNI_VERSION_1_6) != JNI_OK) {
        if ((*g_act->vm)->AttachCurrentThread(g_act->vm, &e, NULL) != JNI_OK) { LOG("[RED] [menu] cannot attach for the exit"); return; }
        attached = 1;
    }
    jclass c = (*e)->GetObjectClass(e, g_act->clazz); jmethodID m = c ? (*e)->GetMethodID(e, c, "finish", "()V") : NULL;
    if (m) (*e)->CallVoidMethod(e, g_act->clazz, m);
    int failed = !m || (*e)->ExceptionCheck(e);
    if (failed) { (*e)->ExceptionClear(e); LOG("[RED] [menu] Activity.finish() failed"); }
    if (attached) (*g_act->vm)->DetachCurrentThread(g_act->vm);
    if (!failed) { atomic_store(&g_quit, 1); LOG("[menu] exit game: the activity finishes"); }   // g_quit and the success line only when finish() went through, or the log contradicts the [RED] one
}
// The User Name row: the text entry on its own thread (front_text_input waits for the player; the game is not held while it shows). The name goes to
// hle_ldn.c at once, which sends it to the room in one packet, and to settings.txt for the next runs
static void *lan_name_entry(void *a) {
    (void)a; char cur[33], buf[33];
    pthread_mutex_lock(&g_lan_mu); snprintf(cur, sizeof cur, "%s", lan_name_shown()); pthread_mutex_unlock(&g_lan_mu);
    atomic_store(&g_tx_free, 1);   // the game goes on while the name is typed (hold_sync)
    int r = front_text_input(TR("User Name", "用户名"), TR("The name other players see", "其他玩家看到的名字"), "", cur, 10, buf, sizeof buf);
    atomic_store(&g_tx_free, 0);
    if (r <= 0) return NULL;
    char *b = buf; while (*b == ' ') b++;
    size_t n = strlen(b); while (n && b[n - 1] == ' ') b[--n] = 0;
    if (!n) return NULL;
    dm_lan_name_cut(b);   // (the entry takes 10 characters: this keeps a name from the overlay keyboard to the same limit)
    pthread_mutex_lock(&g_lan_mu); snprintf(g_lan_name, sizeof g_lan_name, "%s", b); pthread_mutex_unlock(&g_lan_mu);
    dm_lan_set_name(b); settings_save(); lan_refresh(); dm_overlay_redraw();
    return NULL;
}
static void menu_do(int item) {
    if (item != OVM_EXIT) atomic_store(&g_menu_exit_armed, 0);   // any other row's press takes an armed Exit game back to plain
    if (item == OVM_OVERLAY) { int on = !atomic_load(&g_set_overlay); atomic_store(&g_set_overlay, on); if (on) atomic_store(&g_set_touch, 0); atomic_store(&g_overlay, 1); settings_save(); }   // Show gamepad on leaves touch passthrough: gamepad and Touch input are exclusive
    else if (item == OVM_RUMBLE) { int on = !atomic_load(&g_set_rumble); atomic_store(&g_set_rumble, on); dm_haptics_android_set(on); settings_save(); }
    else if (item == OVM_FPS) { atomic_store(&g_set_fps, !atomic_load(&g_set_fps)); settings_save(); }
    else if (fps_opt_press(item)) settings_save();   // the counter's rows, corner, colour, outline and size
    else if (item == OVM_SR) { atomic_store(&g_set_sr, !atomic_load(&g_set_sr)); settings_save(); }   // the next present draws the frame again through it
    else if (item == OVM_SHARP) return;   // (the slider is dragged, or stepped with left and right, as the opacity's)
    else if (item == OVM_MODE && !opmode_locked()) { dm_set_opmode(dm_opmode() ? 0 : 1); settings_save(); }   // the game takes it when it goes on
    else if (item == OVM_RATE && fps_choice()) { int v = dm_overlay_rate60() ? 30 : 60; atomic_store(&g_set_rate, v); setenv("DM_FPS_TARGET", v == 60 ? "60" : "30", 1); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // hle_fpslock.c takes it at the next present
    else if (item == OVM_PAD) { atomic_store(&g_set_labels, !pad_labels()); settings_save(); }   // at once (pad_labels)
    else if (item == OVM_DISPLAY) { menu_display((atomic_load(&g_set_display) + 1) % OV_DISPLAY_N); return; }   // a press steps Fit, Fill, Stretch and round
    else if (item == OVM_ZONE) { atomic_store(&g_set_zone, !atomic_load(&g_set_zone)); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }   // (no bit of dm_menu_state is free: the change count draws the panel again)
    else if (item == OVM_TOUCH) { int on = !atomic_load(&g_set_touch);   // Touch input and Gamepad are the two input modes: one on turns the other off (dm_overlay_visible 3 hides the gamepad)
        atomic_store(&g_set_touch, on); atomic_store(&g_set_overlay, !on); atomic_store(&g_overlay, 1); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }
    else if (item == OVM_MENU_BTN) { atomic_store(&g_set_menu_autohide, !atomic_load(&g_set_menu_autohide)); atomic_store(&g_menu_reveal_until, 0); atomic_fetch_add(&g_fps_ver, 1); settings_save(); }
    else if (item == OVM_TAB) { menu_tab(atomic_load(&g_menu_tab) + 1); return; }
    else if (item == OVM_EDIT) { dm_haptics_android_tap(); ed_open(); return; }
    else if (item == OVM_OPACITY) return;   // (the slider is dragged, or stepped with left and right)
    else if (item == OVM_EXPORT) { if (atomic_load(&g_sv_st) == OVX_BUSY) return; save_export(); }
    else if (item == OVM_IMPORT) { dm_haptics_android_tap(); sp_open(); return; }
    else if (item == OVM_AUDIO) { menu_java(g_audio_menu_method, "audio output"); }
    else if (item == OVM_EXTERNAL_SIZE) { menu_java(g_external_size_menu_method, "external resolution"); }
    else if (item == OVM_EXIT) {   // two presses: the first arms ("Exit game?"), the second ends the game (menu_exit)
        if (atomic_exchange(&g_menu_exit_armed, 1)) menu_exit();
        dm_haptics_android_tap(); dm_overlay_redraw(); return;
    }
    else if (item == OVM_LAN_ON) {   // saved (settings.txt lan=): the next run starts with Local Play as the player left it. On, the game finds a room or creates one (a game that hosts when none is found)
        int on = dm_lan_held(); if (on) dm_lan_android_start(g_act);
        dm_lan_hold(!on); dm_lan_android_hold(!on);   // (off ends the network in progress and releases the Wi-Fi locks)
        atomic_store(&g_set_lan, on); settings_save(); lan_refresh(); hold_sync();   // (the open menu holds the game only with Local Play off)
    } else if (item == OVM_LAN_PS) {   // saved (settings.txt lan_ps=); takes effect at once, also during a game
        int on = !atomic_load(&g_set_lan_ps); atomic_store(&g_set_lan_ps, on); dm_lan_android_power_save(on); settings_save(); lan_refresh();
    } else if (item == OVM_LAN_NAME) { pthread_t t; if (!pthread_create(&t, NULL, lan_name_entry, NULL)) pthread_detach(t); }
    else if (item > OVM_LAN_ON && item <= OVM_LAN_P7) return;   // (rows that only show)
    else if (item == OVM_ASSIGN) { menu_java(g_assignment_menu_method, "controller assignment"); }
    if (item >= 0 && item < OVM_N) dm_haptics_android_tap();
    if (item == OVM_RESUME) menu_close(); else dm_overlay_redraw();
}
static void menu_touch(AInputEvent *e, float W, float H) {   // a press on a row does it when it lifts there; a tap outside the panel or on the menu button closes
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK, ai = AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = AMotionEvent_getPointerId(e, (size_t)i) & 31;
    float x = AMotionEvent_getX(e, (size_t)i), y = AMotionEvent_getY(e, (size_t)i), p[4], vr[4]; ov_menu_rect(W, H, p); ov_menu_rowrect(p, 0, vr);
    int tab = atomic_load(&g_menu_tab); float offset = ov_menu_scroll_rows(atomic_load(&g_menu_scroll));
    int c = ctl_at(x, y, W, H), row = c >= 0 && OV_CTLS[c].kind == OV_MENU ? -3 : ov_menu_scroll_row_at(x, y, W, H, tab, offset);
    float slot = ov_menu_scroll_slot(tab, offset, row);
    int item = row >= 0 ? ov_menu_item(tab, row) : -1;
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_menu_ptr >= 0) return;
        {   // an armed Exit game goes back to plain on a press anywhere but its own half of the bottom row (a tab, a slider, a scroll, another row)
            int on_exit = 0;
            if (item == OVM_RESUME) { float rr[4]; ov_menu_scroll_rowrect(p, tab, offset, row, rr); on_exit = x < rr[0] + rr[2] / 2; }
            if (!on_exit) atomic_store(&g_menu_exit_armed, 0);
        }
        g_menu_ptr = id; g_menu_row = row;
        g_menu_down_y = y; g_menu_down_scroll = atomic_load(&g_menu_scroll); g_menu_scrolled = 0;
        g_menu_can_scroll = row > 0 && row < OVM_ROWS - 1 && item != OVM_OPACITY && item != OVM_SHARP && ov_menu_scroll_limit(tab) > 0;
        if (item == OVM_TAB) menu_tab(ov_menu_tab_at(x, p));   // a tab opens as the finger touches it
        else if (item == OVM_OPACITY) menu_opacity(ov_menu_track_value(x, p, slot));
        else if (item == OVM_SHARP) menu_sharp(ov_menu_track_pct(x, p, slot));
        if (row >= 0) { atomic_store(&g_menu_hi, item >= 0 ? row : -1); dm_overlay_redraw(); }
    } else if (act == AMOTION_EVENT_ACTION_MOVE && g_menu_ptr >= 0 && g_menu_row >= 0) {   // the slider follows the finger; another row's highlight follows it off the row and back
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) if ((AMotionEvent_getPointerId(e, k) & 31) == g_menu_ptr) {
            float kx = AMotionEvent_getX(e, k), ky = AMotionEvent_getY(e, k);
            int down_item = ov_menu_item(tab, g_menu_row);
            float down_slot = ov_menu_scroll_slot(tab, offset, g_menu_row);
            if (down_item == OVM_OPACITY) { menu_opacity(ov_menu_track_value(kx, p, down_slot)); continue; }
            if (down_item == OVM_SHARP) { menu_sharp(ov_menu_track_pct(kx, p, down_slot)); continue; }
            if (g_menu_can_scroll && (g_menu_scrolled || fabsf(ky - g_menu_down_y) > vr[3] * 0.18f)) {
                if (!g_menu_scrolled) g_menu_down_y -= copysignf(vr[3] * 0.18f, g_menu_down_y - ky);   // no jump when the gesture first clears touch slop
                int value = ov_menu_scroll_drag(tab, g_menu_down_scroll, (g_menu_down_y - ky) / vr[3]);
                g_menu_scrolled = 1; int hi = atomic_exchange(&g_menu_hi, -1), was = atomic_exchange(&g_menu_scroll, value);
                if (was != value || hi >= 0) dm_overlay_redraw();
                continue;
            }
            int r = ov_menu_scroll_row_at(kx, ky, W, H, tab, offset), hi = r == g_menu_row && ov_menu_item(tab, r) >= 0 ? r : -1;
            if (atomic_exchange(&g_menu_hi, hi) != hi) dm_overlay_redraw();
        }
    } else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && id == g_menu_ptr) {
        int down = g_menu_row; g_menu_ptr = -1; atomic_store(&g_menu_hi, -1);
        if (g_menu_scrolled) { atomic_store(&g_menu_scroll, ov_menu_scroll_drag(tab, g_menu_down_scroll, (g_menu_down_y - y) / vr[3])); dm_overlay_redraw(); return; }   // no snapping or activation on release
        if (down >= 0 && (ov_menu_item(tab, down) == OVM_OPACITY || ov_menu_item(tab, down) == OVM_SHARP)) { settings_save(); dm_overlay_redraw(); }
        else if (row == down && item == OVM_RESUME) {   // the bottom row: Exit game on its left half, Resume on its right — split at the same midline the draw centres its labels on
            float rr[4]; ov_menu_scroll_rowrect(p, tab, offset, row, rr);
            menu_do(x < rr[0] + rr[2] / 2 ? OVM_EXIT : OVM_RESUME);
        }
        else if (row == down && item >= OVM_LAN_P1 && item <= OVM_LAN_P7 && dm_menu_lan_available() >> 2 & 1) {   // the host's Kick button on a player's row
            float r[4], k[4]; ov_menu_rowrect(p, slot, r); ov_menu_kick_rect(r, k);
            if (x >= k[0] && x <= k[0] + k[2] && y >= k[1] && y <= k[1] + k[3] && dm_lan_kick(item - OVM_LAN_P0)) { dm_haptics_android_tap(); lan_refresh(); }
            dm_overlay_redraw();
        }
        else if (row == down && item >= 0 && item != OVM_TAB) menu_do(item);
        else if (row == down && (row == -2 || row == -3)) { dm_haptics_android_tap(); menu_close(); }
        else dm_overlay_redraw();
    } else if (act == AMOTION_EVENT_ACTION_CANCEL) { g_menu_ptr = -1; atomic_store(&g_menu_hi, -1); dm_overlay_redraw(); }
}
static void ed_key(uint64_t bit); static void sp_key(uint64_t bit);
static void menu_key(uint64_t bit) {   // a controller key pressed while the menu is open: up and down go through the rows, left and right change the tab or the
    atomic_store(&g_menu_exit_armed, 0);   // any key takes an armed Exit game back to plain (up/down/L/R never reach menu_do)
    if (atomic_load(&g_edit)) { ed_key(bit); return; }   // opacity on their rows, L and R change the tab anywhere, A does the row, B and + close
    if (atomic_load(&g_sp_on)) { sp_key(bit); return; }
    int hi = atomic_load(&g_menu_hi), tab = atomic_load(&g_menu_tab), item = hi >= 0 ? ov_menu_item(tab, hi) : -1;
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1) : (hi + (bit == DM_BTN_UP ? OVM_ROWS - 1 : 1)) % OVM_ROWS; if (ov_menu_item(tab, hi) >= 0) break; }
        atomic_store(&g_menu_hi, hi); atomic_store(&g_menu_scroll, (int)lroundf(ov_menu_scroll_reveal(tab, ov_menu_scroll_rows(atomic_load(&g_menu_scroll)), hi) * OVM_SCROLL_UNITS)); dm_overlay_redraw();
    } else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_OPACITY) { menu_opacity(atomic_load(&g_set_opacity) + (bit == DM_BTN_LEFT ? -5 : 5)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_SHARP) { menu_sharp(atomic_load(&g_set_sharp) + (bit == DM_BTN_LEFT ? -25 : 25)); settings_save(); }
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_DISPLAY) menu_display(atomic_load(&g_set_display) + (bit == DM_BTN_LEFT ? -1 : 1));
    else if ((bit == DM_BTN_LEFT || bit == DM_BTN_RIGHT) && item == OVM_TAB) menu_tab(tab + (bit == DM_BTN_LEFT ? -1 : 1));
    else if (bit == DM_BTN_L || bit == DM_BTN_ZL || bit == DM_BTN_R || bit == DM_BTN_ZR) {
        menu_tab(tab + (bit == DM_BTN_L || bit == DM_BTN_ZL ? -1 : 1));
        int next = atomic_load(&g_menu_tab);
        if (hi > 0 && ov_menu_item(next, hi) < 0) atomic_store(&g_menu_hi, OVM_ROWS - 1);   // (the other tab has fewer rows)
        else atomic_store(&g_menu_scroll, (int)lroundf(ov_menu_scroll_reveal(next, 0, hi) * OVM_SCROLL_UNITS));
    }
    else if (bit == DM_BTN_A) menu_do(hi < 0 ? OVM_RESUME : item);
    else if (bit == DM_BTN_B || bit == DM_BTN_PLUS) menu_close();
}

// ---- the save manager (saves_android.c): Export save copies the game's committed save to the files folder's saves/ on a thread of its own (the row shows it
// copying, then the export's name); Import save opens the picker, in the menu's panel (overlay_layout.h OVS_*): the saves there newest first, a page of
// OVM_VIEW_ROWS - 2 (left and right, L and R page), Back. A save chosen asks first; the import then waits for the next start (the save is not touched while the
// game runs) and the app ends, as the panel says. A controller: up and down choose, A does, B goes back; a finger taps a row, or outside the panel to go back ----
#define SP_MAX 64
#define SP_PER (OVM_VIEW_ROWS - 2)
static pthread_mutex_t g_sp_mu = PTHREAD_MUTEX_INITIALIZER;   // the picker's list and the export's note
static struct { int n, page, confirm, closing, ptr, row; dm_save_entry e[SP_MAX], pick; } g_sp = {.ptr = -1};
static char g_sv_note[96];
int dm_save_note(char *out, int cap) { pthread_mutex_lock(&g_sp_mu); snprintf(out, (size_t)cap, "%s", g_sv_note); pthread_mutex_unlock(&g_sp_mu); return atomic_load(&g_sv_st); }
static void *export_run(void *a) {
    (void)a; char name[64], err[600]; int r = dm_saves_export("", name, sizeof name, err, sizeof err);
    pthread_mutex_lock(&g_sp_mu); snprintf(g_sv_note, sizeof g_sv_note, "%s", r ? err : name); pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sv_st, !r ? OVX_DONE : r == -ENOENT ? OVX_NOSAVE : OVX_FAILED); atomic_fetch_add(&g_sv_n, 1); atomic_fetch_and(&g_save_hold, ~1); hold_sync(); dm_overlay_redraw();
    return NULL;
}
static void save_export(void) {
    pthread_t t; atomic_store(&g_sv_st, OVX_BUSY); atomic_fetch_or(&g_save_hold, 1); hold_sync(); dm_overlay_redraw();
    if (pthread_create(&t, NULL, export_run, NULL)) { atomic_store(&g_sv_st, OVX_FAILED); atomic_fetch_and(&g_save_hold, ~1); hold_sync(); LOG("[RED] [saves] cannot start the export"); } else pthread_detach(t);
}
static void sp_changed(void) { atomic_fetch_add(&g_sp_ver, 1); dm_overlay_redraw(); }
static int sp_on_page(void) { int k = g_sp.n - g_sp.page * SP_PER; return k < 0 ? 0 : k > SP_PER ? SP_PER : k; }   // the caller holds g_sp_mu
static int sp_selectable(int row) {   // the rows a controller and a finger can choose
    pthread_mutex_lock(&g_sp_mu);
    int ok = g_sp.closing ? 0 : g_sp.confirm ? row == OVM_VIEW_ROWS - 2 || row == OVM_VIEW_ROWS - 1 : (row >= 1 && row <= sp_on_page()) || row == OVM_VIEW_ROWS - 1;
    pthread_mutex_unlock(&g_sp_mu); return ok;
}
static void sp_open(void) {
    pthread_mutex_lock(&g_sp_mu);
    int n = g_sp.n = dm_saves_list(g_sp.e, SP_MAX); g_sp.page = g_sp.confirm = g_sp.closing = 0; g_sp.ptr = -1;
    pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, n ? 1 : OVM_VIEW_ROWS - 1); atomic_store(&g_sp_on, 1); atomic_fetch_or(&g_save_hold, 2); hold_sync(); sp_changed();
    LOG("[saves] picker opened: %d saves in %s", n, dm_saves_dir());
}
static void sp_back(void) {   // the confirmation → the list → the menu (nothing once the import is under way)
    pthread_mutex_lock(&g_sp_mu); int closing = g_sp.closing, confirm = g_sp.confirm; if (!closing) g_sp.confirm = 0; g_sp.ptr = -1; pthread_mutex_unlock(&g_sp_mu);
    if (closing) return;
    dm_haptics_android_tap();
    if (confirm) { atomic_store(&g_sp_hi, 1); sp_changed(); return; }
    atomic_store(&g_sp_on, 0); atomic_fetch_and(&g_save_hold, ~2); hold_sync(); atomic_store(&g_menu_hi, -1); dm_overlay_redraw();
}
static void *sp_end(void *a) {   // the panel's note shows for a moment, then the app ends; the next start imports the save (saves_android.c dm_saves_start)
    (void)a; sleep(3); LOG("[saves] the app ends for the import"); _exit(0);
}
static void sp_do(int row) {
    if (!sp_selectable(row)) return;
    dm_haptics_android_tap();
    if (row == OVM_VIEW_ROWS - 1) { sp_back(); return; }
    pthread_mutex_lock(&g_sp_mu);
    if (!g_sp.confirm) { g_sp.pick = g_sp.e[g_sp.page * SP_PER + row - 1]; g_sp.confirm = 1; pthread_mutex_unlock(&g_sp_mu); atomic_store(&g_sp_hi, OVM_VIEW_ROWS - 2); sp_changed(); return; }
    char name[64]; snprintf(name, sizeof name, "%s", g_sp.pick.name);
    pthread_mutex_unlock(&g_sp_mu);
    if (dm_saves_request_import(name)) return;
    pthread_mutex_lock(&g_sp_mu); g_sp.closing = 1; pthread_mutex_unlock(&g_sp_mu);
    atomic_store(&g_sp_hi, -1); sp_changed();
    pthread_t t; if (pthread_create(&t, NULL, sp_end, NULL)) sp_end(NULL); else pthread_detach(t);
}
static void sp_page(int d) {
    pthread_mutex_lock(&g_sp_mu); int pages = (g_sp.n + SP_PER - 1) / SP_PER, p = g_sp.page + d, ok = !g_sp.confirm && !g_sp.closing && p >= 0 && p < pages;
    if (ok) g_sp.page = p;
    int k = sp_on_page(); pthread_mutex_unlock(&g_sp_mu);
    if (!ok) return;
    int hi = atomic_load(&g_sp_hi); if (hi >= 1 && hi < OVM_VIEW_ROWS - 1 && hi > k) atomic_store(&g_sp_hi, k);
    dm_haptics_android_tap(); sp_changed();
}
static void sp_key(uint64_t bit) {
    int hi = atomic_load(&g_sp_hi);
    if (bit == DM_BTN_UP || bit == DM_BTN_DOWN) {
        for (int k = 0; k < OVM_VIEW_ROWS; k++) { hi = hi < 0 ? (bit == DM_BTN_UP ? OVM_VIEW_ROWS - 1 : 0) : (hi + (bit == DM_BTN_UP ? OVM_VIEW_ROWS - 1 : 1)) % OVM_VIEW_ROWS; if (sp_selectable(hi)) break; }
        if (sp_selectable(hi)) { atomic_store(&g_sp_hi, hi); sp_changed(); }
    } else if (bit == DM_BTN_LEFT || bit == DM_BTN_L || bit == DM_BTN_ZL) sp_page(-1);
    else if (bit == DM_BTN_RIGHT || bit == DM_BTN_R || bit == DM_BTN_ZR) sp_page(1);
    else if (bit == DM_BTN_A) sp_do(hi);
    else if (bit == DM_BTN_B) sp_back();
}
static void sp_touch(AInputEvent *e, float W, float H) {   // a row is done when the finger that went down on it lifts there; outside the panel goes back
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK, ai = AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = AMotionEvent_getPointerId(e, (size_t)i) & 31;
    int row = ov_menu_row_at(AMotionEvent_getX(e, (size_t)i), AMotionEvent_getY(e, (size_t)i), W, H);
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_sp.ptr >= 0) return;
        g_sp.ptr = id; g_sp.row = row;
        if (sp_selectable(row)) { atomic_store(&g_sp_hi, row); sp_changed(); }
    } else if ((act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) && id == g_sp.ptr) {
        int down = g_sp.row; g_sp.ptr = -1;
        if (row == down && row == -2) sp_back(); else if (row == down) sp_do(row);
    } else if (act == AMOTION_EVENT_ACTION_CANCEL) g_sp.ptr = -1;
}
static void sp_size(char *out, int cap, const dm_save_entry *s) {
    if (dm_ui_zh()) {
        if (s->bytes >= 1 << 20) snprintf(out, (size_t)cap, "%ld 个文件，%.1f MB", s->files, s->bytes / 1048576.0);
        else snprintf(out, (size_t)cap, "%ld 个文件，%lld KB", s->files, (s->bytes + 1023) / 1024);
    } else {
        if (s->bytes >= 1 << 20) snprintf(out, (size_t)cap, "%ld file%s, %.1f MB", s->files, s->files == 1 ? "" : "s", s->bytes / 1048576.0);
        else snprintf(out, (size_t)cap, "%ld file%s, %lld KB", s->files, s->files == 1 ? "" : "s", (s->bytes + 1023) / 1024);
    }
}
#define SP_ROW(i, st, ...) do { rows[i].style = st; snprintf(rows[i].left, sizeof rows[i].left, __VA_ARGS__); } while (0)
int dm_save_rows(ov_srow rows[OVM_VIEW_ROWS]) {   // (gfx_vk_present.c ov_save_panel)
    if (!atomic_load(&g_sp_on)) return 0;
    memset(rows, 0, sizeof(ov_srow) * OVM_VIEW_ROWS);
    pthread_mutex_lock(&g_sp_mu);
    if (g_sp.closing) {
        SP_ROW(0, OVS_TITLE, "%s", TR("Importing the save", "正在导入存档")); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "%s", TR("The game closes now. Open it again:", "游戏即将关闭，请重新打开："));
        SP_ROW(3, OVS_NOTE, "%s", TR("the save is imported as it starts.", "启动时将自动导入该存档。"));
    } else if (g_sp.confirm) {
        SP_ROW(0, OVS_TITLE, "%s", TR("Import this save?", "确定导入此存档？")); SP_ROW(1, OVS_ITEM, "%s", g_sp.pick.name); sp_size(rows[1].right, sizeof rows[1].right, &g_sp.pick);
        SP_ROW(2, OVS_NOTE, "%s", TR("Your current save is exported first,", "会先导出当前存档，"));
        SP_ROW(3, OVS_NOTE, "%s", TR("then the game closes: open it again.", "随后关闭游戏，请重新打开。"));
        SP_ROW(OVM_VIEW_ROWS - 2, OVS_BUTTON, "%s", TR("Import and close", "导入并关闭")); SP_ROW(OVM_VIEW_ROWS - 1, OVS_BACK, "%s", TR("Cancel", "取消"));
    } else {
        int pages = (g_sp.n + SP_PER - 1) / SP_PER, k = sp_on_page();
        SP_ROW(0, OVS_TITLE, "%s", TR("Import a save", "导入存档"));
        if (pages > 1) { if (dm_ui_zh()) snprintf(rows[0].right, sizeof rows[0].right, "第 %d / %d 页", g_sp.page + 1, pages); else snprintf(rows[0].right, sizeof rows[0].right, "page %d of %d", g_sp.page + 1, pages); }
        for (int j = 0; j < k; j++) { const dm_save_entry *s = &g_sp.e[g_sp.page * SP_PER + j]; SP_ROW(1 + j, OVS_ITEM, "%s", s->name); sp_size(rows[1 + j].right, sizeof rows[1 + j].right, s); }
        if (!g_sp.n) {
            const char *d = strstr(dm_saves_dir(), "Android/data/");
            SP_ROW(1, OVS_NOTE, "%s", TR("No saves yet. Export one, or put a save folder", "暂无存档。请先导出，或将存档文件夹"));
            SP_ROW(2, OVS_NOTE, "%s", TR("(a console's, as its save tools copy it) in", "放入以下目录："));
            SP_ROW(3, OVS_NOTE, "%s", d ? d : dm_saves_dir());
        }
        SP_ROW(OVM_VIEW_ROWS - 1, OVS_BACK, "%s", TR("Back", "返回"));
    }
    pthread_mutex_unlock(&g_sp_mu);
    return 1;
}

// ---- the layout editor (overlay_layout.h OVE_*): opened from the menu, the game stays held. A finger on a control chooses it and drags it; a second finger
// pinches it bigger or smaller; - and + resize the chosen control, or every control when none is chosen; Reset puts the layout's places and sizes back;
// Save keeps the editor's layout (settings.txt, the next start too) and Cancel throws it away, asking first when something changed. Either goes back to the
// menu. A controller: + saves, B cancels; in the prompt A throws away and B goes back to editing. It edits the layout in use (tablet or phone) ----
static struct { int ptr, ptr2, sel, held, prompt, dirty, bdown, bar; float gx, gy, d0, s0; } g_ed = {-1, -1, -1, -1};   // bar: ptr went down on the toolbar or prompt
static void ed_publish(void) { int hid = g_ed.sel >= 0 && atomic_load(&g_cust[1][dm_overlay_layout()][g_ed.sel][3]);
    atomic_store(&g_ed_st, g_ed.prompt | g_ed.dirty << 1 | (atomic_load(&g_set_grid) ? OVE_GRID_ON : 0) | (hid ? OVE_SEL_HIDDEN : 0) | (g_ed.held + 1) << 4 | (g_ed.sel + 1) << 8); dm_overlay_redraw(); }
static void ed_open(void) {
    for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_cust[1][l][i][k], atomic_load(&g_cust[0][l][i][k]));
    g_ed.ptr = g_ed.ptr2 = g_ed.sel = g_ed.held = g_ed.bdown = -1; g_ed.prompt = g_ed.dirty = g_ed.bar = 0; g_menu_ptr = -1;
    atomic_store(&g_edit, 1); atomic_fetch_add(&g_cust_ver, 1); ed_publish();
    LOG("[overlay] layout editor opened (%s layout)", LAYOUT_NAMES[dm_overlay_layout()]);
}
static void ed_close(int save) {
    if (save) for (int l = 0; l < 2; l++) for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_cust[0][l][i][k], atomic_load(&g_cust[1][l][i][k]));
    atomic_store(&g_edit, 0); atomic_fetch_add(&g_cust_ver, 1); g_menu_ptr = -1; atomic_store(&g_menu_hi, -1);
    if (save) settings_save();
    dm_haptics_android_tap(); dm_overlay_redraw();
    LOG("[overlay] layout editor closed: %s", save ? "the layout is saved" : g_ed.dirty ? "the changes are thrown away" : "no changes");
}
static void ed_cancel(void) { if (g_ed.dirty && !g_ed.prompt) { g_ed.prompt = 1; g_ed.held = -1; dm_haptics_android_tap(); ed_publish(); } else if (!g_ed.prompt) ed_close(0); }
static float ed_size(int l, int i) { int z = atomic_load(&g_cust[1][l][i][2]); return z ? z / 1000.0f : 1; }
static void ed_resize(int l, int i, float s) { s = fminf(fmaxf(s, OVE_SCALE_MIN), OVE_SCALE_MAX); atomic_store(&g_cust[1][l][i][2], (int)lroundf(s * 1000)); g_ed.dirty = 1; }
static void ed_do(int b) {
    int l = dm_overlay_layout();
    if (b == OVE_SMALLER || b == OVE_BIGGER) { float f = b == OVE_BIGGER ? 1.1f : 1 / 1.1f; for (int i = 0; i < OV_N; i++) if (g_ed.sel < 0 || i == g_ed.sel) ed_resize(l, i, ed_size(l, i) * f);
        atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_RESET) { for (int i = 0; i < OV_N; i++) for (int k = 0; k < CUST_K; k++) atomic_store(&g_cust[1][l][i][k], 0); g_ed.sel = -1; g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1); }
    else if (b == OVE_HIDE) {   // the chosen control hidden in play, or shown again (the menu button stays: it opens this editor)
        if (g_ed.sel < 0 || OV_LAYOUTS[l][g_ed.sel].kind == OV_MENU) { ed_publish(); return; }
        _Atomic int *h = &g_cust[1][l][g_ed.sel][3]; atomic_store(h, !atomic_load(h)); g_ed.dirty = 1; atomic_fetch_add(&g_cust_ver, 1);
        LOG("[overlay] %s %s", OV_LAYOUTS[l][g_ed.sel].name, atomic_load(h) ? "hidden" : "shown again");
    }
    else if (b == OVE_GRID) { atomic_store(&g_set_grid, !atomic_load(&g_set_grid)); settings_save(); }   // a setting, saved now: Cancel does not undo it
    else if (b == OVE_CANCEL) { ed_cancel(); return; }
    else if (b == OVE_SAVE) { ed_close(1); return; }
    else if (b == OVE_DISCARD) { ed_close(0); return; }
    else if (b == OVE_KEEP) g_ed.prompt = 0;
    dm_haptics_android_tap(); ed_publish();
}
static void ed_key(uint64_t bit) {
    if (g_ed.prompt) { if (bit == DM_BTN_A) ed_do(OVE_DISCARD); else if (bit == DM_BTN_B) ed_do(OVE_KEEP); return; }
    if (bit == DM_BTN_PLUS) ed_do(OVE_SAVE); else if (bit == DM_BTN_B) ed_do(OVE_CANCEL);
}
static void ed_drag(float x, float y, float W, float H) {   // the chosen control's centre follows the finger, kept on the screen
    int l = dm_overlay_layout(); float b[4]; ov_box(&OV_LAYOUTS[l][g_ed.sel], W, H, b);
    float fx, fy; ov_drag_place(x + g_ed.gx, y + g_ed.gy, b[2], b[3], W, H, atomic_load(&g_set_grid) ? OVE_GRID_ROWS : 0, &fx, &fy);   // (against the band, if any)
    cust_place(1, l, g_ed.sel, fx, fy); g_ed.dirty = 1;
}
static void ed_touch(AInputEvent *e, float W, float H) {   // the prompt's buttons, else the toolbar's, else the controls
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK, ai = AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai, id = AMotionEvent_getPointerId(e, (size_t)i) & 31, l = dm_overlay_layout();
    float x = AMotionEvent_getX(e, (size_t)i), y = AMotionEvent_getY(e, (size_t)i), tb[4], pr[4]; ov_ed_rect(W, H, tb); ov_ed_prompt_rect(W, H, pr);
    int at = g_ed.prompt ? ov_ed_button_at(x, y, pr, OVE_DISCARD, 2) : ov_ed_button_at(x, y, tb, 0, OVE_N);   // a button under the finger
    int on_bar = !g_ed.prompt && x >= tb[0] && x < tb[0] + tb[2] && y >= tb[1] && y < tb[1] + tb[3];
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (g_ed.prompt || on_bar) {   // a button: done when the finger lifts on it
            if (g_ed.ptr < 0) { g_ed.bdown = at; g_ed.ptr = id; g_ed.held = at; g_ed.bar = 1; ed_publish(); }   // (the chosen control stays chosen for - and +)
            return;
        }
        if (g_ed.ptr >= 0 && !g_ed.bar && g_ed.sel >= 0 && g_ed.ptr2 < 0) {   // a second finger: the pinch, from the two fingers' distance now
            for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) if ((AMotionEvent_getPointerId(e, k) & 31) == g_ed.ptr)
                g_ed.d0 = hypotf(x - AMotionEvent_getX(e, k), y - AMotionEvent_getY(e, k));
            g_ed.ptr2 = id; g_ed.s0 = ed_size(l, g_ed.sel); return;
        }
        if (g_ed.ptr >= 0) return;
        int c = ctl_at(x, y, W, H); g_ed.sel = c; g_ed.ptr = c >= 0 ? id : -1; g_ed.bdown = -1; g_ed.bar = 0;   // a control is chosen (nothing: none is)
        if (c >= 0) { float b[4]; ov_box(&OV_LAYOUTS[l][c], W, H, b); g_ed.gx = b[0] - x; g_ed.gy = b[1] - y; dm_haptics_android_tap(); }
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_MOVE) {
        float px[2] = {0, 0}, py[2] = {0, 0}; int got = 0;
        for (size_t k = 0; k < AMotionEvent_getPointerCount(e); k++) {
            int pid = AMotionEvent_getPointerId(e, k) & 31, w = pid == g_ed.ptr ? 0 : pid == g_ed.ptr2 ? 1 : -1; if (w < 0) continue;
            px[w] = AMotionEvent_getX(e, k); py[w] = AMotionEvent_getY(e, k); got |= 1 << w;
        }
        if (g_ed.ptr >= 0 && g_ed.bar) {   // on a button: it stays lit while the finger is on it
            if (got & 1) { int a = g_ed.prompt ? ov_ed_button_at(px[0], py[0], pr, OVE_DISCARD, 2) : ov_ed_button_at(px[0], py[0], tb, 0, OVE_N), h = a == g_ed.bdown ? a : -1;
                if (h != g_ed.held) { g_ed.held = h; ed_publish(); } }
            return;
        }
        if (g_ed.sel < 0 || g_ed.ptr < 0) return;
        if (g_ed.ptr2 >= 0 && got == 3 && g_ed.d0 > 1) ed_resize(l, g_ed.sel, g_ed.s0 * hypotf(px[0] - px[1], py[0] - py[1]) / g_ed.d0);
        else if (got & 1) ed_drag(px[0], py[0], W, H);
        else return;
        ed_publish();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP || act == AMOTION_EVENT_ACTION_CANCEL) {
        if (id == g_ed.ptr2 && act != AMOTION_EVENT_ACTION_CANCEL) { g_ed.ptr2 = -1; atomic_fetch_add(&g_cust_ver, 1); return; }
        if (id != g_ed.ptr && act != AMOTION_EVENT_ACTION_CANCEL) return;
        int b = g_ed.bar ? g_ed.bdown : -1; if (!g_ed.bar) atomic_fetch_add(&g_cust_ver, 1);
        g_ed.ptr = g_ed.ptr2 = g_ed.bdown = g_ed.held = -1; g_ed.bar = 0;
        if (b >= 0 && b == at && act != AMOTION_EVENT_ACTION_CANCEL) ed_do(b); else ed_publish();
    }
}

// ---- text entry: the game's software keyboard (nn::swkbd, hle_swkbd.c → front_text_input), as an on-screen keyboard of the overlay ----
// The game thread that asks waits here while the player types; the game is held as by the menu and the last frame is shown with the entry's panel and keys
// (overlay_layout.h ov_kb_*, drawn by gfx_vk_present.c ov_text_panel from dm_text_entry). Touch: tap the keys. Controller: the d-pad moves the highlight,
// A presses it, B erases, + accepts, − cancels. A physical keyboard types (letters, digits, space, punctuation as ASCII), Del erases,
// Enter accepts. Back cancels (the game keeps its initial text). Android's own keyboard is not used: a code-less NativeActivity's content view is no text
// editor, so the system does not show one for it, and asking for one routed the key events to it
static pthread_mutex_t g_tx_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_tx_cv = PTHREAD_COND_INITIALIZER;
static struct { char title[128], text[256]; int n, cap, max, done, ok, sel, shift, ptr; } g_tx;   // n, cap: bytes of UTF-8; max: UTF-16 units, the game's limit
int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) {   // the panel's content (the present thread); 0 when no entry is open
    if (!atomic_load(&g_tx_on)) return 0;
    pthread_mutex_lock(&g_tx_mu);
    snprintf(title, (size_t)tcap, "%s", g_tx.title); snprintf(text, (size_t)xcap, "%s", g_tx.text); *sel = g_tx.sel; *shift = g_tx.shift;
    pthread_mutex_unlock(&g_tx_mu);
    return 1;
}
static void tx_changed(void) { atomic_fetch_add(&g_tx_ver, 1); dm_overlay_redraw(); }
static void tx_add(int c) {   // the caller holds g_tx_mu; a capital ends the shift, as on a phone
    if (!c || g_tx.n >= g_tx.cap || pf_units(g_tx.text) >= g_tx.max) return;
    g_tx.text[g_tx.n++] = (char)c; g_tx.text[g_tx.n] = 0;
    if (c >= 'A' && c <= 'Z') g_tx.shift = 0;
}
static void tx_finish(int ok);
static void tx_press(int i) {   // an on-screen key
    if (i == OVK_OK) { tx_finish(1); return; }
    pthread_mutex_lock(&g_tx_mu);
    if (i == OVK_SHIFT) g_tx.shift = !g_tx.shift;
    else if (i == OVK_SPACE) tx_add(' ');
    else if (i == OVK_DEL) { g_tx.n = (int)pf_chop(g_tx.text, (size_t)g_tx.n); }
    else tx_add(ov_kb_char(i, g_tx.shift));
    pthread_mutex_unlock(&g_tx_mu);
    dm_haptics_android_tap(); tx_changed();
}
static int tx_char(int32_t k, int32_t meta) {   // the ASCII character of a key, 0 for none
    int sh = (meta & AMETA_SHIFT_ON) != 0;
    if (k >= AKEYCODE_A && k <= AKEYCODE_Z) return (sh ^ ((meta & AMETA_CAPS_LOCK_ON) != 0) ? 'A' : 'a') + (k - AKEYCODE_A);
    if (k >= AKEYCODE_0 && k <= AKEYCODE_9) return sh ? ")!@#$%^&*("[k - AKEYCODE_0] : '0' + (k - AKEYCODE_0);
    switch (k) {
    case AKEYCODE_SPACE: return ' ';
    case AKEYCODE_COMMA: return sh ? '<' : ','; case AKEYCODE_PERIOD: return sh ? '>' : '.'; case AKEYCODE_MINUS: return sh ? '_' : '-';
    case AKEYCODE_EQUALS: return sh ? '+' : '='; case AKEYCODE_SLASH: return sh ? '?' : '/'; case AKEYCODE_APOSTROPHE: return sh ? '"' : '\'';
    case AKEYCODE_SEMICOLON: return sh ? ':' : ';'; case AKEYCODE_AT: return '@'; case AKEYCODE_PLUS: return '+'; case AKEYCODE_STAR: return '*'; case AKEYCODE_POUND: return '#';
    case AKEYCODE_LEFT_BRACKET: return sh ? '{' : '['; case AKEYCODE_RIGHT_BRACKET: return sh ? '}' : ']';
    default: return 0;
    }
}
static void tx_finish(int ok) {
    pthread_mutex_lock(&g_tx_mu); g_tx.ok = ok; g_tx.done = 1; pthread_cond_broadcast(&g_tx_cv); pthread_mutex_unlock(&g_tx_mu);
}
static int tx_key(AInputEvent *e) {   // every key goes to the entry while it is open
    int32_t k = AKeyEvent_getKeyCode(e);
    if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 1;
    uint64_t bit = key_bit(k);
    if (k == AKEYCODE_ENTER || k == AKEYCODE_NUMPAD_ENTER || bit == DM_BTN_PLUS) { tx_finish(1); return 1; }
    if (k == AKEYCODE_BACK || k == AKEYCODE_ESCAPE || bit == DM_BTN_MINUS) { tx_finish(0); return 1; }
    if (bit == DM_BTN_A) { int s; pthread_mutex_lock(&g_tx_mu); s = g_tx.sel; pthread_mutex_unlock(&g_tx_mu); tx_press(s); return 1; }
    pthread_mutex_lock(&g_tx_mu);
    int dx = bit == DM_BTN_LEFT ? -1 : bit == DM_BTN_RIGHT ? 1 : 0, dy = bit == DM_BTN_UP ? -1 : bit == DM_BTN_DOWN ? 1 : 0;
    if (dx || dy) g_tx.sel = ov_kb_move(g_tx.sel, dx, dy);
    else if (k == AKEYCODE_DEL || bit == DM_BTN_B) { g_tx.n = (int)pf_chop(g_tx.text, (size_t)g_tx.n); }
    else if (bit == DM_BTN_Y) g_tx.shift = !g_tx.shift;
    else tx_add(tx_char(k, AKeyEvent_getMetaState(e)));
    pthread_mutex_unlock(&g_tx_mu);
    tx_changed();
    return 1;
}
static void tx_touch(AInputEvent *e, float W, float H) {   // a key is pressed when the finger that went down on it lifts there
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK, ai = AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int i = act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_UP ? 0 : ai;
    float p[4]; ov_menu_rect(W, H, p);
    int key = ov_kb_at(AMotionEvent_getX(e, (size_t)i), AMotionEvent_getY(e, (size_t)i), p);
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        pthread_mutex_lock(&g_tx_mu); g_tx.ptr = key; if (key >= 0) g_tx.sel = key; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0) tx_changed();
    } else if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_POINTER_UP) {
        int down; pthread_mutex_lock(&g_tx_mu); down = g_tx.ptr; g_tx.ptr = -1; pthread_mutex_unlock(&g_tx_mu);
        if (key >= 0 && key == down) tx_press(key);
    }
}
#include "keyboard_android.inc"
static pthread_mutex_t g_keyboard_mu = PTHREAD_MUTEX_INITIALIZER;
static int overlay_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    if (!out || out_cap <= 0) return -1;
    if (!g_act || !dm_front_window()) return -1;   // the adb shell executable, or no window yet: nothing is shown
    pthread_mutex_lock(&g_tx_mu);
    const char *t = title && *title ? title : guide && *guide ? guide : sub && *sub ? sub : TR("Enter text", "输入文本");
    snprintf(g_tx.title, sizeof g_tx.title, "%s", t); pf_trim(g_tx.title);
    g_tx.cap = out_cap - 1 < (int)sizeof g_tx.text - 1 ? out_cap - 1 : (int)sizeof g_tx.text - 1;
    g_tx.n = 0; g_tx.text[0] = 0;
    for (const char *s = initial ? initial : ""; *s;) {   // the initial text without its control characters, whole characters only
        const char *c0 = s; uint32_t c = pf_next(&s); int k = (int)(s - c0);
        if (c < 32 || c == 127) continue;
        if (g_tx.n + k > g_tx.cap) break;
        memcpy(g_tx.text + g_tx.n, c0, (size_t)k); g_tx.n += k;
    }
    g_tx.text[g_tx.n] = 0;
    g_tx.max = max_chars > 0 && max_chars < (int)sizeof g_tx.text - 1 ? max_chars : (int)sizeof g_tx.text - 1;
    g_tx.done = g_tx.ok = 0; g_tx.sel = 11; g_tx.shift = g_tx.n == 0; g_tx.ptr = -1;   // the highlight on q; a capital first, as on a phone
    pthread_mutex_unlock(&g_tx_mu);
    dm_input_set(0, 0, 0, 0, 0); dm_touch_set(NULL, 0); atomic_store(&g_touch_btn, 0);   // nothing stays pressed in the game
    atomic_store(&g_tx_on, 1); hold_sync(); tx_changed();
    LOG("[text] entry open: \"%s\" (at most %d characters)", g_tx.title, g_tx.max);
    pthread_mutex_lock(&g_tx_mu);
    while (!g_tx.done) pthread_cond_wait(&g_tx_cv, &g_tx_mu);
    int ok = g_tx.ok; if (ok) snprintf(out, (size_t)out_cap, "%s", g_tx.text);
    pthread_mutex_unlock(&g_tx_mu);
    atomic_store(&g_tx_on, 0); hold_sync(); dm_overlay_redraw();
    LOG("[text] entry %s", ok ? "accepted" : "cancelled");
    return ok;
}

int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    if (pthread_mutex_trylock(&g_keyboard_mu)) { LOG("[text] request cancelled: another keyboard request is active"); return 0; }
    int result = android_text_input(title, sub, guide, initial, max_chars, out, out_cap);
    if (result == -2) result = overlay_text_input(title, sub, guide, initial, max_chars, out, out_cap);
    pthread_mutex_unlock(&g_keyboard_mu);
    return result;
}

__attribute__((weak)) void dm_picture_rect(float r[4]);   // gfx_vk_present.c
// Stick area half screen (issue #589): a touch that went down on no control is the stick of its half of the window, while the gamepad shows (not with it
// hidden or a touch-only game's DM_TOUCH start: those touches stay the game's), the player has not hidden that stick, and no other finger holds it (a second
// finger on the same half stays the game's touch screen). With the gamepad in the band under the picture (ov_band), the picture keeps its touches
static int zone_stick(int id, float x, float y, float W, float H) {
    if (!atomic_load(&g_set_zone) || dm_overlay_visible() != 1 || atomic_load(&g_edit)) return -1;
    float y0, bh; if (ov_band(W, H, &y0, &bh) && y < y0) return -1;
    int kind = x < W / 2 ? OV_STICK_L : OV_STICK_R;
    for (int i = 0; i < OV_N; i++) {
        if (OV_CTLS[i].kind != kind || ov_off(&OV_CTLS[i])) continue;
        for (int j = 0; j < 32; j++) if (j != id && g_ptr_ctl[j] == i + 1) return -1;
        return i;
    }
    return -1;
}
static void touch_log(const dm_touch *t, int n) {   // DM_TOUCH_LOG=1: a line per touch set the game gets, at most about two a second (a finger drag does not flood log.txt)
    static int on = -1, skipped; static int64_t last;
    if (on < 0) { const char *e = getenv("DM_TOUCH_LOG"); on = e && strcmp(e, "1") == 0; }   // off unless DM_TOUCH_LOG=1
    if (!on) return;
    int64_t now = mono_ns();
    if (now - last < 500000000ll) { skipped++; return; }   // (the sets in between are counted, not printed)
    last = now;
    if (skipped) { LOG("[touch] n=%d id=%u x=%.3f y=%.3f (+%d)", n, n ? t[0].id : 0u, n ? t[0].x : 0.0f, n ? t[0].y : 0.0f, skipped); skipped = 0; }
    else LOG("[touch] n=%d id=%u x=%.3f y=%.3f", n, n ? t[0].id : 0u, n ? t[0].x : 0.0f, n ? t[0].y : 0.0f);
}
static void touch_event(AInputEvent *e) {
    ANativeWindow *w = phone_window(); float W = w ? (float)ANativeWindow_getWidth(w) : 1, H = w ? (float)ANativeWindow_getHeight(w) : 1;
    if (atomic_load(&g_tx_on)) { tx_touch(e, W, H); return; }   // the text entry's keys
    if (atomic_load(&g_menu)) { if (atomic_load(&g_edit)) ed_touch(e, W, H); else if (atomic_load(&g_sp_on)) sp_touch(e, W, H); else menu_touch(e, W, H); return; }
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK, ai = AMotionEvent_getAction(e) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    size_t pc = AMotionEvent_getPointerCount(e);
    if (act == AMOTION_EVENT_ACTION_DOWN || act == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        int i = act == AMOTION_EVENT_ACTION_DOWN ? 0 : ai, id = AMotionEvent_getPointerId(e, (size_t)i) & 31;
        // the first finger down: no other is, so every pointer's control is stale (a lift the text entry took, tx_touch), which zone_stick would read as a held stick
        if (act == AMOTION_EVENT_ACTION_DOWN) { for (int k = 0; k < 32; k++) g_ptr_ctl[k] = 0; g_menu_reveal_ptr = -1; }
        float tx = AMotionEvent_getX(e, (size_t)i), ty = AMotionEvent_getY(e, (size_t)i);
        int c = ctl_at(tx, ty, W, H);
        int autohide = atomic_load(&g_set_menu_autohide) && atomic_load(&g_menu_btn);
        int64_t now_t = mono_ns();
        int menu_hidden = autohide && now_t >= atomic_load(&g_menu_reveal_until);
        int reveal_hit = 0;
        if (menu_hidden) {
            if (c >= 0 && OV_CTLS[c].kind == OV_MENU) reveal_hit = 1;
            else if (c < 0) for (int m = 0; m < OV_N; m++) if (OV_CTLS[m].kind == OV_MENU && !ov_off(&OV_CTLS[m])) {
                float mb[4]; ov_box(&OV_CTLS[m], W, H, mb);
                if (fabsf(ty - mb[1]) <= fmaxf(H * 0.10f, mb[3] * 2.5f) && fabsf(tx - mb[0]) <= fmaxf(W * 0.14f, mb[2] * 3.0f)) { reveal_hit = 1; break; }
            }
        }
        if (reveal_hit) {
            atomic_store(&g_menu_reveal_until, now_t + MENU_REVEAL_NS);
            g_menu_reveal_ptr = id; g_ptr_ctl[id] = 0; dm_haptics_android_tap();
        } else {
            if (c < 0) c = zone_stick(id, tx, ty, W, H);
            g_ptr_ctl[id] = c + 1;
            g_ptr_origin[id][0] = tx; g_ptr_origin[id][1] = ty;
            if (c >= 0 && OV_CTLS[c].kind == OV_MENU) {
                if (autohide) atomic_store(&g_menu_reveal_until, now_t + MENU_REVEAL_NS);
                atomic_store(&g_menu_t, now_t); dm_haptics_android_tap(); menu_grab(id, &OV_CTLS[c], tx, ty, W, H);
            }
            // keep vibration on a used controller that is still attached (a touch does not bring the gamepad back in touch passthrough: nothing of it answers)
            if (!atomic_load(&g_set_touch) && !atomic_exchange(&g_overlay, 1) && !atomic_load(&g_pads)) dm_haptics_android_device(-1);
        }
    }
    uint64_t btn = 0; int32_t lx = 0, ly = 0, rx = 0, ry = 0; float kn[2][2] = {{0, 0}, {0, 0}}, at[2][2] = {{-1, -1}, {-1, -1}}; int open = 0, held[2] = {0, 0};
    dm_touch t[16]; int n = 0;
    float pic[4] = {0, 0, 1, 1}; if (dm_picture_rect) dm_picture_rect(pic); if (pic[2] <= 0 || pic[3] <= 0) pic[2] = pic[3] = 1;   // gfx_vk_present.c: the picture inside the window
    for (size_t i = 0; i < pc; i++) {
        int id = AMotionEvent_getPointerId(e, i) & 31;
        int lifted = act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL || (act == AMOTION_EVENT_ACTION_POINTER_UP && (int)i == ai);
        float x = AMotionEvent_getX(e, i), y = AMotionEvent_getY(e, i);
        if (id == g_menu_reveal_ptr) { if (lifted) g_menu_reveal_ptr = -1; g_ptr_ctl[id] = 0; continue; }
        int c = g_ptr_ctl[id] - 1;
        if (lifted) {
            if (c >= 0 && OV_CTLS[c].kind == OV_MENU) {   // a tap opens the menu; a drag leaves the button where it is
                atomic_store(&g_menu_t, 0);
                if (id == g_drag.id && g_drag.moved) { settings_save(); float mx = 0, my = 0, ms; dm_overlay_custom(dm_overlay_layout(), c, &mx, &my, &ms); LOG("[overlay] menu button moved to %.3f, %.3f", mx, my); }
                else open = act != AMOTION_EVENT_ACTION_CANCEL;
                if (id == g_drag.id) g_drag.id = -1;
            }
            g_ptr_ctl[id] = 0; continue;
        }
        if (c < 0) { if (n < 16) { t[n].id = (uint32_t)id & 15; t[n].x = (x / W - pic[0]) / pic[2]; t[n].y = (y / H - pic[1]) / pic[3]; n++; } continue; }   // relative to the game's picture
        const ov_ctl *k = &OV_CTLS[c];
        if (k->kind == OV_MENU) { if (id == g_drag.id) { if (atomic_load(&g_set_menu_autohide)) atomic_store(&g_menu_reveal_until, mono_ns() + MENU_REVEAL_NS); menu_drag(k, x, y, W, H); } continue; }
        float b[4]; ov_box(k, W, H, b);
        float dx = (x - b[0]) / b[2], dy = (y - b[1]) / b[2], m = sqrtf(dx * dx + dy * dy);   // in the control's half widths (a stick's or the d-pad's radius)
        if (k->kind == OV_BUTTON) btn |= ov_button_bits(OV_CTLS, k, x, y, W, H);
        else if (k->kind == OV_DPAD) {
            if (m > 0.25f) { float a = atan2f(dy, dx); int s = (int)lroundf(a / (3.14159265f / 4)) & 7;   // 8 directions, 0 = right, clockwise (y grows downward)
                static const uint64_t dir[8] = {DM_BTN_RIGHT, DM_BTN_RIGHT | DM_BTN_DOWN, DM_BTN_DOWN, DM_BTN_DOWN | DM_BTN_LEFT, DM_BTN_LEFT, DM_BTN_LEFT | DM_BTN_UP, DM_BTN_UP, DM_BTN_UP | DM_BTN_RIGHT};
                btn |= dir[s]; }
        } else {
            float ox = fminf(fmaxf(g_ptr_origin[id][0], b[2]), W - b[2]);
            float oy = fminf(fmaxf(g_ptr_origin[id][1], b[2]), H - b[2]);
            ov_touch_stick(x - ox, y - oy, b[2], k->kind == OV_STICK_R, &dx, &dy);
            if (atomic_load(&g_set_zone)) { at[k->kind == OV_STICK_R][0] = ox / W; at[k->kind == OV_STICK_R][1] = oy / H; }   // the stick drawn where the finger went down
            kn[k->kind == OV_STICK_R][0] = dx; kn[k->kind == OV_STICK_R][1] = dy; held[k->kind == OV_STICK_R] = 1;   // the knob shows the output
            int32_t sx = (int32_t)(dx * DM_STICK_MAX), sy = (int32_t)(-dy * DM_STICK_MAX);
            if (k->kind == OV_STICK_L) { lx = sx; ly = sy; } else { rx = sx; ry = sy; }
        }
    }
    uint64_t previous = atomic_exchange(&g_touch_btn, btn);
    uint64_t down = btn & ~previous, up = previous & ~btn; int64_t now = mono_ns();
    for (int b = 0; b < 16; b++) { if (down >> b & 1) atomic_store(&g_press_t[b], now); else if (up >> b & 1) atomic_store(&g_press_t[b], 0); }
    if (down) dm_haptics_android_tap();   // a tick for each button (or d-pad direction) the finger reaches
    for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_knob[s][a], (int)(kn[s][a] * 10000));
    for (int s = 0; s < 2; s++) for (int a = 0; a < 2; a++) atomic_store(&g_stick_at[s][a], at[s][0] < 0 ? 0 : 1 + (int)lroundf(at[s][a] * 10000));
    for (int s = 0; s < 2; s++) if (!held[s]) atomic_store(&g_stick_t[s], 0); else if (!atomic_load(&g_stick_t[s])) atomic_store(&g_stick_t[s], now);
    if (atomic_load(&g_assign_active)) { int32_t a[4] = {lx, ly, rx, ry}; pthread_mutex_lock(&g_slot_mu); assignment_axes(1, btn, a); pthread_mutex_unlock(&g_slot_mu); }
    else dm_input_set(btn, lx, ly, rx, ry);
    dm_touch_set(t, n);
    touch_log(t, n);
    if (open) menu_open(-1);
}
static void pad_mark_used(int32_t device, int p) {   // p: the player its input goes to (pad_player)
    g_pad_used = 1;
    atomic_store(&g_pad_in, device);
    // The touch gamepad and the game's rumble are player 1's as the game sees it: player 1's own input, and in a one-player game every player's, which hle_hid.c merges into
    // player 1 (dm_player_seen_as). Another player's input (or a controller's with no player) leaves them as they are: after player 1's controller went, player 1 plays on
    // touch, and player 2's presses used to hide those controls (PR #238 review)
    if (dm_player_seen_as(p) != 0) return;
    atomic_store(&g_overlay, 0);
    dm_haptics_android_device(device);   // the game's rumble goes to player 1's controller
}
static int handle_event(AInputEvent *e) {
    int32_t src = AInputEvent_getSource(e), type = AInputEvent_getType(e);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        if (atomic_load(&g_tx_on)) return tx_key(e);   // the text entry takes every key while it is open
        int32_t k = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
        if (k == AKEYCODE_BACK || k == AKEYCODE_BUTTON_MODE || k == AKEYCODE_MENU) {   // the menu, both ways (Back would otherwise finish the activity, and the game with it)
            if (down && AKeyEvent_getRepeatCount(e) == 0) { if (atomic_load(&g_menu)) menu_close(); else menu_open(k == AKEYCODE_BACK ? -1 : 0); }
            return 1;
        }
        uint64_t bit = key_bit(k);
        if (!bit) {   // the rest: the system's. A controller's key nothing maps is logged once, so a new controller's menu key can be found
            static uint8_t seen[64];
            if ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD && down && k >= 0 && k < 512 && !(seen[k >> 3] >> (k & 7) & 1)) {
                seen[k >> 3] |= (uint8_t)(1 << (k & 7)); LOG("[input] controller key %d (device %d): not mapped", k, AInputEvent_getDeviceId(e)); }
            return 0;
        }
        int id = AInputEvent_getDeviceId(e);
        if (atomic_load(&g_assign_active) && pad_dev_kind(id) == 1) {
            char key[64]; pad_key_now(id, key, sizeof key);
            pthread_mutex_lock(&g_slot_mu); int source = assignment_attach(id, key);
            if (source) { int i = source - 1; pad_assignment_input *s = &g_assign.input[i];
                if (down) g_assign_keys[i] |= bit; else if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) g_assign_keys[i] &= ~bit;
                s->buttons = g_assign_keys[i] | g_assign_axis_buttons[i];
                if (!atomic_load(&g_menu)) { if (down) assignment_rumble_use(source, id); assignment_publish(); } }
            pthread_mutex_unlock(&g_slot_mu);
            if (atomic_load(&g_menu) && !atomic_load(&g_assign_dialog) && down && AKeyEvent_getRepeatCount(e) == 0) menu_key(bit);
            return 1;
        }
        if (atomic_load(&g_assign_active) && ((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK)) return 1;
        pthread_mutex_lock(&g_slot_mu); int p = pad_player(id, src, down); pthread_mutex_unlock(&g_slot_mu);   // (a release takes no player either)
        if (down) pad_mark_used(id, p);   // a release after a touch must not hide the controls again
        if (atomic_load(&g_menu)) { if (down && AKeyEvent_getRepeatCount(e) == 0) menu_key(bit); return 1; }
        if (p < 0) return 1;
        pthread_mutex_lock(&g_slot_mu);
        if (down) g_btn[p] |= bit; else if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) g_btn[p] &= ~bit;
        if (atomic_load(&g_assign_active)) assignment_publish();
        else { dm_pad_players(pad_slot_mask(&g_slots) | 1); pad_publish(p); }
        pthread_mutex_unlock(&g_slot_mu); return 1;
    }
    if (atomic_load(&g_tx_on) && ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD)) {
        // the d-pad (reported as a hat on Retroid and many Android handhelds) or the left stick moves the text-entry highlight on edge transitions, as the pause menu uses the hat; touch taps the keys (tx_touch)
        static float thx, thy;
        float hx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0), hy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0);
        float sx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0), sy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0);
        float x = fabsf(sx) > fabsf(hx) ? sx : hx, y = fabsf(sy) > fabsf(hy) ? sy : hy;
        int dx = 0, dy = 0;
        if (y < -0.5f && thy >= -0.5f) dy = -1; else if (y > 0.5f && thy <= 0.5f) dy = 1;
        if (x < -0.5f && thx >= -0.5f) dx = -1; else if (x > 0.5f && thx <= 0.5f) dx = 1;
        thx = x; thy = y;
        if (dx || dy) { pthread_mutex_lock(&g_tx_mu); g_tx.sel = ov_kb_move(g_tx.sel, dx, dy); pthread_mutex_unlock(&g_tx_mu); tx_changed(); }
        return 1;
    }
    if ((src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD) {
        float axes[8] = {
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Z, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RZ, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0),
            AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0), AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0),
        };
        if (axes[4] == 0) axes[4] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0);
        if (axes[5] == 0) axes[5] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0);
        // Idle reports still release game inputs, but only a mapped axis outside its dead zone takes over from touch, or takes a player.
        int id = AInputEvent_getDeviceId(e), live = axis(axes[0]) || axis(axes[1]) || axis(axes[2]) || axis(axes[3]) || pad_axis_buttons(axes);
        if (atomic_load(&g_assign_active) && pad_dev_kind(id) == 1) {
            char key[64]; pad_key_now(id, key, sizeof key); int32_t a[4];
            dm_stick_xy(axes[0], -axes[1], &a[0], &a[1]);
            dm_stick_xy(axes[2], -axes[3], &a[2], &a[3]);
            pthread_mutex_lock(&g_slot_mu); int source = assignment_attach(id, key);
            if (source) { int i = source - 1; pad_assignment_input *s = &g_assign.input[i]; g_assign_axis_buttons[i] = pad_axis_buttons(axes); s->buttons = g_assign_keys[i] | g_assign_axis_buttons[i]; pa_axes(s, a, &g_assign_clock); if (!atomic_load(&g_menu)) { if (live) assignment_rumble_use(source, id); assignment_publish(); } }
            pthread_mutex_unlock(&g_slot_mu);
            if (atomic_load(&g_menu) && !atomic_load(&g_assign_dialog)) { static float hx, hy; float x = axes[6], y = axes[7];
                if (y < -.5f && hy >= -.5f) menu_key(DM_BTN_UP); else if (y > .5f && hy <= .5f) menu_key(DM_BTN_DOWN);
                if (x < -.5f && hx >= -.5f) menu_key(DM_BTN_LEFT); else if (x > .5f && hx <= .5f) menu_key(DM_BTN_RIGHT); hx = x; hy = y; }
            return 1;
        }
        if (atomic_load(&g_assign_active)) return 1;   // stale or unrecognized controller reports must not restore legacy player assignments
        pthread_mutex_lock(&g_slot_mu); int p = pad_player(id, src, live); pthread_mutex_unlock(&g_slot_mu);
        if (live) pad_mark_used(id, p);
        if (atomic_load(&g_menu)) {   // the hat moves the selection
            static float hx, hy; float x = axes[6], y = axes[7];
            if (y < -0.5f && hy >= -0.5f) menu_key(DM_BTN_UP); else if (y > 0.5f && hy <= 0.5f) menu_key(DM_BTN_DOWN);
            if (x < -0.5f && hx >= -0.5f) menu_key(DM_BTN_LEFT); else if (x > 0.5f && hx <= 0.5f) menu_key(DM_BTN_RIGHT);
            hx = x; hy = y; return 1;
        }
        if (p < 0) return 1;   // a controller with no player: its idle reports have nothing to release (given to player 1, they let go of player 1's stick)
        pthread_mutex_lock(&g_slot_mu); memcpy(g_ax[p], axes, sizeof g_ax[p]);
        if (atomic_load(&g_assign_active)) assignment_publish();
        else { dm_pad_players(pad_slot_mask(&g_slots) | 1); pad_publish(p); }
        pthread_mutex_unlock(&g_slot_mu); return 1;
    }
    if ((src & AINPUT_SOURCE_TOUCHSCREEN) == AINPUT_SOURCE_TOUCHSCREEN) { touch_event(e); return 1; }
    return 0;
}
static int on_input(int fd, int events, void *data) {
    (void)fd; (void)events; (void)data;
    AInputEvent *e;
    while (g_queue && AInputQueue_getEvent(g_queue, &e) >= 0) {
        input_lat_note(e); lat_probe_note(e);
        // no preDispatch: the app shows no soft keyboard (the text entry draws its own), and the IME's pre-dispatch swallowed a keyboard's letter keys
        AInputQueue_finishEvent(g_queue, e, handle_event(e));
    }
    return 1;
}
// DM_INPUT_LAT=1 (live, read every 64 events): per 240 controller events, how long each took from the kernel's time stamp to this thread, keys and motion
// apart (issue #147: Android batches motion events, sticks and the d-pad hat of most handhelds, to the next frame of the view hierarchy unless the window
// asks for unbuffered dispatch: unbuffered() above)
static void input_lat_note(AInputEvent *e) {
    static int on = -1; static unsigned seen; if (on < 0 || seen++ % 64 == 0) { const char *v = getenv("DM_INPUT_LAT"); on = v && atoi(v); }
    int32_t src = AInputEvent_getSource(e), type = AInputEvent_getType(e);
    if (!on || !((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD)) return;
    int key = type == AINPUT_EVENT_TYPE_KEY; int64_t et = key ? AKeyEvent_getEventTime(e) : AMotionEvent_getEventTime(e);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t now = (int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec;
    enum { N = 240 }; static float d[2][N]; static int n[2]; float ms = et > 0 && now >= et ? (float)(now - et) / 1e6f : 0;
    d[key][n[key]] = ms;
    if (++n[key] < N) return;
    n[key] = 0; float s[N]; memcpy(s, d[key], sizeof s);
    for (int i = 1; i < N; i++) { float v = s[i]; int j = i - 1; while (j >= 0 && s[j] > v) { s[j + 1] = s[j]; j--; } s[j + 1] = v; }
    LOG("[perf] input delivery (last %d %s events): event time to the input thread p50 %.1f / p90 %.1f / max %.1f ms", N, key ? "key" : "motion", s[N / 2], s[N * 9 / 10], s[N - 1]);
}
// DM_LAT_PROBE (gfx_vk_present.c lp_take): a controller press starts a probe of input to screen, at the event's own time stamp: a key going down, or a stick or
// the hat leaving its centre
void dm_lat_probe_input(int64_t event_ns) __attribute__((weak));
static void lat_probe_note(AInputEvent *e) {
    if (!dm_lat_probe_input) return;
    int32_t src = AInputEvent_getSource(e);
    if (!((src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK || (src & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD)) return;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) { if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN && !AKeyEvent_getRepeatCount(e)) dm_lat_probe_input(AKeyEvent_getEventTime(e)); return; }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return;
    static int out; float m = 0; static const int32_t ax[] = {AMOTION_EVENT_AXIS_X, AMOTION_EVENT_AXIS_Y, AMOTION_EVENT_AXIS_HAT_X, AMOTION_EVENT_AXIS_HAT_Y};
    for (int i = 0; i < 4; i++) { float v = fabsf(AMotionEvent_getAxisValue(e, ax[i], 0)); if (v > m) m = v; }
    if (!out && m > 0.5f) { out = 1; dm_lat_probe_input(AMotionEvent_getEventTime(e)); } else if (out && m < 0.25f) out = 0;
}
static void ext_touch_drain(void) {
    pthread_mutex_lock(&g_ext_touch_mu);
    ext_touch *item = g_ext_touch_head; g_ext_touch_head = g_ext_touch_tail = NULL;
    pthread_mutex_unlock(&g_ext_touch_mu);
    while (item) { ext_touch *next = item->next; if (dm_external_active() && item->epoch == atomic_load(&g_external_epoch)) handle_event((AInputEvent *)item->event); g_input_release(item->event); free(item); item = next; }
}
// ---- shaking the device: the controller is shaken (DM_BTN_SHAKE: its six-axis sensor, hle_hid.c; Super Mario Odyssey's cap throw) ----
// The accelerometer at 60 Hz on the input thread's looper (no permission needed): gravity is followed by a slow low-pass (about 0.8 s), and a sample whose acceleration beyond it
// exceeds DM_SHAKE_G (1.5 G by default; env.txt overrides) is a hit. The controller is shaken until 120 ms after the last hit: a flick is one shake (the host finishes it as a whole
// cycle) and shaking on keeps it going. It goes through player 1's controller path, so it adds to the on-screen gamepad and a controller alike. Off while the app is in the background
// ---- the device's motion: player 1's six-axis sensor turns as the device does (dm_motion_set, hle_hid.c), as the Joy-Cons turn with the console in handheld mode (aiming
// by motion: The Legend of Zelda: Tears of the Kingdom's bow). The gyroscope at 200 Hz (the Switch sensor's rate) with the latest accelerometer sample, in the screen's frame
// (x right, y to the top edge, z out of the screen: Android gives them in the device's natural orientation, so they turn with the display's rotation, read through JNI every
// 250 ms because a 180-degree flip in sensorLandscape sends no configuration change), angular velocity in revolutions / s and gravity's direction in G (the opposite sign of
// Android's). The same mapping as yuzu's Android front end (EmulationActivity: rotation 270 = (y, -x, z), 90 = (-y, x, z); yuzu divides by 6 for 2 pi). DM_MOTION=0 turns it off
// (the sensor at rest, as before); DM_MOTION_LOG=1 logs the mapped values once a second. Off in the background with the accelerometer
static ASensorEventQueue *g_sq; static const ASensor *g_accel, *g_gyro;
static void shake_sensor(int on) {
    if (!g_sq || !g_accel) return;
    // the rate goes with the registration: enableSensor + setEventRate left it at the default 200 ms on the Y700 (dumpsys sensorservice), too slow for a flick.
    // 200 Hz with the gyroscope (its samples carry the latest acceleration), 60 Hz for shaking alone
    if (on) ASensorEventQueue_registerSensor(g_sq, g_accel, g_gyro ? 5000 : 16667, 0); else ASensorEventQueue_disableSensor(g_sq, g_accel);
    if (g_gyro) { if (on) ASensorEventQueue_registerSensor(g_sq, g_gyro, 5000, 0); else ASensorEventQueue_disableSensor(g_sq, g_gyro); }
}
static JNIEnv *g_ienv; static jobject g_display; static jmethodID g_mRotation;   // the input thread's JNI: Display.getRotation
static int g_rot;   // the display's rotation, Surface.ROTATION_0..270 = 0..3
static void rotation_start(void) {
    JavaVM *vm = g_act ? g_act->vm : NULL; JNIEnv *E;
    if (!vm || (*vm)->AttachCurrentThread(vm, &E, NULL) != JNI_OK) { LOG("[RED] front end: the input thread cannot attach to the Java VM: motion keeps rotation 0"); return; }
    jclass cA = (*E)->GetObjectClass(E, g_act->clazz); jmethodID mWm = (*E)->GetMethodID(E, cA, "getWindowManager", "()Landroid/view/WindowManager;");
    jobject wm = mWm ? (*E)->CallObjectMethod(E, g_act->clazz, mWm) : NULL; if (jx(E) || !wm) { LOG("[RED] front end: no WindowManager: motion keeps rotation 0"); return; }
    jclass cWm = (*E)->FindClass(E, "android/view/WindowManager"), cD = (*E)->FindClass(E, "android/view/Display");
    jmethodID mDisp = cWm ? (*E)->GetMethodID(E, cWm, "getDefaultDisplay", "()Landroid/view/Display;") : NULL; if (jx(E) || !mDisp || !cD) return;
    jobject d = (*E)->CallObjectMethod(E, wm, mDisp); g_mRotation = (*E)->GetMethodID(E, cD, "getRotation", "()I"); if (jx(E) || !d || !g_mRotation) return;
    g_display = (*E)->NewGlobalRef(E, d); g_ienv = E;
}
static void rotation_poll(int64_t now) {
    static int64_t next; static int first = 1;
    if (!g_display || now < next) return;
    next = now + 250000000;
    int r = (*g_ienv)->CallIntMethod(g_ienv, g_display, g_mRotation); if (jx(g_ienv)) return;
    if ((r & 3) != g_rot || first) LOG("front end: display rotation %d degrees: motion axes follow it", (r & 3) * 90);
    g_rot = r & 3; first = 0;
}
static void motion_feed(const ASensorEvent *e, const double acc[3]) {   // a gyroscope sample with the latest acceleration (device frame, m/s^2) → the host
    static int log = -1; static int64_t logged;
    if (log < 0) { const char *v = getenv("DM_MOTION_LOG"); log = v && atoi(v) > 0; }
    rotation_poll(e->timestamp);
    double g[3] = {e->vector.x, e->vector.y, e->vector.z}, a[3] = {acc[0], acc[1], acc[2]};
    // device (natural orientation) → screen: 90 = (-y, x), 180 = (-x, -y), 270 = (y, -x); z stays
    for (double *v = g; v; v = v == g ? a : NULL) { double x = v[0], y = v[1];
        switch (g_rot) { case 1: v[0] = -y; v[1] = x; break; case 2: v[0] = -x; v[1] = -y; break; case 3: v[0] = y; v[1] = -x; break; default: break; } }
    float fa[3], fg[3];
    for (int i = 0; i < 3; i++) { fg[i] = (float)(g[i] / (2 * M_PI)); fa[i] = (float)(-a[i] / ASENSOR_STANDARD_GRAVITY); }
    dm_motion_set(fa, fg, e->timestamp);
    if (log && e->timestamp - logged >= 1000000000) { logged = e->timestamp;
        LOG("front end: motion (rotation %d) acc %+.2f %+.2f %+.2f G, gyro %+.3f %+.3f %+.3f rev/s", g_rot * 90, fa[0], fa[1], fa[2], fg[0], fg[1], fg[2]); }
}
// Opt in only after checking the game's raw-motion gestures on the target device.
// The default keeps the verified automatic Shake path, including on gyro devices.
static int motion_raw(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_MOTION_RAW"); on = e && atoi(e) > 0; }
    return on;
}
static int on_sensor(int fd, int events, void *data) {
    (void)fd; (void)events; (void)data;
    static double thr, gx, gy, gz, peak, acc[3] = {0, 0, ASENSOR_STANDARD_GRAVITY}; static int64_t last = -1, prev_t; static int init;
    if (!thr) { const char *e = getenv("DM_SHAKE_G"); thr = e && atof(e) > 0 ? atof(e) : 1.5; }
    ASensorEvent ev[16]; ssize_t n;
    while ((n = ASensorEventQueue_getEvents(g_sq, ev, 16)) > 0) for (ssize_t i = 0; i < n; i++) {
        if (ev[i].type == ASENSOR_TYPE_GYROSCOPE) { motion_feed(&ev[i], acc); continue; }
        if (ev[i].type != ASENSOR_TYPE_ACCELEROMETER) continue;
        acc[0] = ev[i].acceleration.x; acc[1] = ev[i].acceleration.y; acc[2] = ev[i].acceleration.z;
        // Opt-in raw motion keeps a flick's measured direction instead of the fixed
        // DM_BTN_SHAKE waveform. Without a gyroscope the shake fallback stays active.
        if (g_gyro && motion_raw()) continue;
        double x = ev[i].acceleration.x / ASENSOR_STANDARD_GRAVITY, y = ev[i].acceleration.y / ASENSOR_STANDARD_GRAVITY, z = ev[i].acceleration.z / ASENSOR_STANDARD_GRAVITY;
        if (!init) { gx = x; gy = y; gz = z; init = 1; prev_t = ev[i].timestamp; }
        double dx = x - gx, dy = y - gy, dz = z - gz, g = sqrt(dx * dx + dy * dy + dz * dz);
        // gravity's low-pass: 0.02 a sample at 60 Hz, about 0.8 s, whatever the rate (200 Hz with the gyroscope)
        double dt = (double)(ev[i].timestamp - prev_t) / 1e9, k = 1 - exp(-(dt > 0 && dt < 0.5 ? dt : 1 / 60.0) / 0.825); prev_t = ev[i].timestamp;
        gx += (x - gx) * k; gy += (y - gy) * k; gz += (z - gz) * k;
        if (g > thr) { if (last < 0) peak = 0; last = ev[i].timestamp; peak = fmax(peak, g); }
        int on = last >= 0 && ev[i].timestamp - last < 120000000;
        if (!on && last >= 0) { LOG("front end: device shaken (peak %.1f G)", peak); last = -1; }
        uint64_t want = on ? DM_BTN_SHAKE : 0;
        if (want != g_shake_btn) { pthread_mutex_lock(&g_slot_mu); g_shake_btn = want; if (atomic_load(&g_assign_active)) assignment_publish(); else pad_publish(0); pthread_mutex_unlock(&g_slot_mu); }
    }
    return 1;
}
static void shake_start(void) {
    ASensorManager *m = ASensorManager_getInstanceForPackage(NULL);
    g_accel = m ? ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_ACCELEROMETER) : NULL;
    if (!g_accel) { LOG("front end: no accelerometer, shaking the device does nothing"); return; }
    g_sq = ASensorManager_createEventQueue(m, g_ilooper, 2, on_sensor, NULL);
    const char *e = getenv("DM_SHAKE_G"), *mo = getenv("DM_MOTION");
    if (!(mo && !atoi(mo))) {
        g_gyro = ASensorManager_getDefaultSensor(m, ASENSOR_TYPE_GYROSCOPE);
        if (g_gyro) { rotation_start(); LOG("front end: the device's gyroscope (%s) moves the controller's six-axis sensor", ASensor_getName(g_gyro)); }
        else LOG("front end: no gyroscope: using accelerometer-only shake");
    } else LOG("front end: DM_MOTION=0: using accelerometer-only shake");
    if (g_gyro && motion_raw()) LOG("front end: DM_MOTION_RAW=1: raw device motion without automatic shake override");
    else LOG("front end: shaking the device shakes the controller (threshold %.2f G)", e && atof(e) > 0 ? atof(e) : 1.5);
    shake_sensor(!atomic_load(&g_bg));
}
static void *input_thread(void *a) {
    (void)a; JNIEnv *E;
    if (g_vm && (*g_vm)->AttachCurrentThread(g_vm, &E, NULL) == JNI_OK) {   // for pad_key_now and pad_dev_kind; InputDevice.getDevice and getName are needed, getDescriptor is optional
        jclass c = (*E)->FindClass(E, "android/view/InputDevice");
        if (!jx(E) && c) {
            g_in_get = (*E)->GetStaticMethodID(E, c, "getDevice", "(I)Landroid/view/InputDevice;"); jx(E);
            g_in_desc = (*E)->GetMethodID(E, c, "getDescriptor", "()Ljava/lang/String;"); jx(E);
            g_in_name = (*E)->GetMethodID(E, c, "getName", "()Ljava/lang/String;"); jx(E);
            g_in_src = (*E)->GetMethodID(E, c, "getSources", "()I"); jx(E);   // pad_dev_kind: without these the event's source decides
            g_in_virt = (*E)->GetMethodID(E, c, "isVirtual", "()Z"); jx(E);
            if (g_in_get && g_in_name) g_in_cls = (*E)->NewGlobalRef(E, c);
            (*E)->DeleteLocalRef(E, c);
        }
    }
    g_ilooper = ALooper_prepare(0);
    shake_start();
    uint64_t prev = 0, latched = 0, sample = 0; int64_t since = 0;
    for (;;) {
        ALooper_pollOnce(latched ? 10 : -1, NULL, NULL, NULL);
        ext_touch_drain();
        if (!dm_external_active()) { prev = latched = 0; atomic_store(&g_ext_presses, 0); atomic_store(&g_ext_touch_enabled, 0); continue; }
        if (atomic_load(&g_ext_touch_enabled)) continue;
        int toggle = atomic_exchange(&g_ext_menu, 0);
        if (toggle & 1) { if (atomic_load(&g_menu)) menu_close(); else menu_open(0); }
        uint64_t b = atomic_load(&g_ext_buttons), presses = atomic_exchange(&g_ext_presses, 0);
        if (atomic_load(&g_menu)) { uint64_t down = (b & ~prev) | presses; latched = 0; for (int i = 0; i < 16; i++) if (down & (1ull << i)) menu_key(1ull << i); dm_input_set(0, 0, 0, 0, 0); }
        else {
            int64_t elapsed = mono_ns() - since;
            if (latched && ((elapsed >= 20000000 && dm_input_samples() != sample) || elapsed >= 100000000)) latched = 0;
            if (presses) { latched |= presses; sample = dm_input_samples(); since = mono_ns(); }
            int32_t a[4] = {atomic_load(&g_ext_lx), atomic_load(&g_ext_ly), atomic_load(&g_ext_rx), atomic_load(&g_ext_ry)};
            if (atomic_load(&g_assign_active)) { pthread_mutex_lock(&g_slot_mu); assignment_axes(1, b | latched, a); pthread_mutex_unlock(&g_slot_mu); }
            else dm_input_set(b | latched, a[0], a[1], a[2], a[3]);
        }
        prev = b;
    }
    return NULL;
}
static void on_queue_created(ANativeActivity *a, AInputQueue *q) { (void)a; g_queue = q; while (!g_ilooper) usleep(1000); AInputQueue_attachLooper(q, g_ilooper, 1, on_input, NULL); }
static void on_queue_destroyed(ANativeActivity *a, AInputQueue *q) { (void)a; AInputQueue_detachLooper(q); g_queue = NULL; }

// ---- the host ----
int main(int argc, char **argv);   // dm/host/main.c
static void *host_thread(void *a) {
    (void)a;
    char mods[600]; snprintf(mods, sizeof mods, "%s/mods", g_root);
    char *argv[] = {"dmhost", mods, NULL};
    atomic_store(&g_running, 1);
    int rc = main(2, argv);
    LOG("host returned %d", rc);
    { void hlecount_flush(void); hlecount_flush(); }   // DM_HLECOUNT: nnMain's normal return also leaves by _exit, which does not run atexit
    dm_perf_gpu_release();   // the game ended itself: the device-wide KGSL property outlives the process (perf_android.c)
    _exit(rc);
}
static void env_file(const char *path) {   // KEY=VALUE per line (# comments): switches without rebuilding, as the iOS app's Documents/env.txt
    FILE *f = fopen(path, "r"); char line[1024], rows[4096] = ""; size_t n = 0; int nrows = 0;
    if (!f) { LOG("env.txt: none"); return; }
    while (fgets(line, sizeof line, f)) {
        char *e = line + strlen(line); while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '='); if (!eq) continue;
        if (n < sizeof rows) n += (size_t)snprintf(rows + n, sizeof rows - n, "%s%s", nrows ? " " : "", line);   // (before the row is split for setenv)
        nrows++; *eq = 0; setenv(line, eq + 1, 1);
    }
    fclose(f);
    // the port's switches (porter's options: DM_VK_MT_REPLAY, DM_VK_DRIVER, DM_MENU_BUTTON..., the profile's env rows, a player's own edits), so a report's log shows them
    LOG("env.txt: %d rows: %s%s", nrows, rows, n >= sizeof rows ? " ..." : "");
}

static const char *prop(const char *name, char *v) { if (__system_property_get(name, v) <= 0) snprintf(v, PROP_VALUE_MAX, "?"); return v; }
// the first line of log.txt: which nx2android built the app (build.py's dm_build_info.h) and the device it runs on, so an issue's log alone names the version
// and the phone (issue #664's log had neither)
static void log_build_line(int sdk) {
    char mf[PROP_VALUE_MAX], md[PROP_VALUE_MAX], dv[PROP_VALUE_MAX], soc[PROP_VALUE_MAX], plat[PROP_VALUE_MAX], rel[PROP_VALUE_MAX], rom[PROP_VALUE_MAX];
    struct utsname u; if (uname(&u)) snprintf(u.release, sizeof u.release, "?");
    long pages = sysconf(_SC_PHYS_PAGES), psz = sysconf(_SC_PAGESIZE);
#ifdef DM_RELEASE
    const char *kind = "release";
#else
    const char *kind = "debug";
#endif
    LOG("nx2android %s (%s, from %s), %s host, game %s | device %s %s (%s), SoC %s (%s), Android %s (API %d), build %s, kernel %s, memory %.1f GB",
        DM_BUILD_VERSION, DM_BUILD_DESCRIBE, DM_BUILD_FROM, kind, DM_GAME_ID,
        prop("ro.product.manufacturer", mf), prop("ro.product.model", md), prop("ro.product.device", dv), prop("ro.soc.model", soc), prop("ro.board.platform", plat),
        prop("ro.build.version.release", rel), sdk, prop("ro.build.display.id", rom), u.release, pages > 0 && psz > 0 ? (double)pages * psz / (1 << 30) : 0.0);
}

static void select_game_language(JNIEnv *env) {
    const char *setting = getenv("DM_LANG");
    if (!setting || strcmp(setting, "system")) return;
    const char *supported = getenv("DM_LANG_SUPPORTED");
    const char *code = android_game_language("", supported);
    if ((*env)->PushLocalFrame(env, 4) == JNI_OK) {
        do {
            jclass locale = (*env)->FindClass(env, "java/util/Locale");
            if (jx(env) || !locale) break;
            jmethodID get = (*env)->GetStaticMethodID(env, locale, "getDefault", "()Ljava/util/Locale;");
            if (jx(env) || !get) break;
            jmethodID tag = (*env)->GetMethodID(env, locale, "toLanguageTag", "()Ljava/lang/String;");
            if (jx(env) || !tag) break;
            jobject current = (*env)->CallStaticObjectMethod(env, locale, get);
            if (jx(env) || !current) break;
            jstring value = (*env)->CallObjectMethod(env, current, tag);
            if (jx(env) || !value) break;
            const char *locale_tag = (*env)->GetStringUTFChars(env, value, NULL);
            if (jx(env) || !locale_tag) break;
            code = android_game_language(locale_tag, supported);
            LOG("[locale] Android %s -> game %s", locale_tag, code);
            (*env)->ReleaseStringUTFChars(env, value, locale_tag);
        } while (0);
        (*env)->PopLocalFrame(env, NULL);
    } else jx(env);
    setenv("DM_LANG", code, 1);
}

// ---- a RomFS outside the app's files folder (env.txt's DM_ROMFS, written by porter install --romfs-at: a game dump another app also reads, a folder on the SD card). The app
// reads it only with All files access (the appop MANAGE_EXTERNAL_STORAGE, Android 11 on) or, on Android 10, READ_EXTERNAL_STORAGE in the legacy storage view: mkapk.py asks
// for both and porter grants them over adb. Without it scoped storage gives the app none of the files another app made there, and the game would fail somewhere in its
// boot with nothing that says why: the app says so in the log, opens Android's page for the switch and ends (not yet seen on a device: the check is from Android's rules) ----
static void open_access_page(ANativeActivity *act, int sdk) {   // the app's All files access switch (Android 10: its app info page, where its permissions are)
    JNIEnv *E = act->env; jobject a = act->clazz; char uri[300];
    do {
        jclass cA = (*E)->GetObjectClass(E, a); jmethodID mPkg = (*E)->GetMethodID(E, cA, "getPackageName", "()Ljava/lang/String;");
        jstring pkg = mPkg ? (*E)->CallObjectMethod(E, a, mPkg) : NULL; if (jx(E) || !pkg) break;
        const char *pc = (*E)->GetStringUTFChars(E, pkg, NULL); snprintf(uri, sizeof uri, "package:%s", pc ? pc : ""); if (pc) (*E)->ReleaseStringUTFChars(E, pkg, pc);
        jclass cU = (*E)->FindClass(E, "android/net/Uri"); jmethodID mParse = cU ? (*E)->GetStaticMethodID(E, cU, "parse", "(Ljava/lang/String;)Landroid/net/Uri;") : NULL; if (jx(E) || !mParse) break;
        jobject u = (*E)->CallStaticObjectMethod(E, cU, mParse, (*E)->NewStringUTF(E, uri)); if (jx(E) || !u) break;
        jclass cI = (*E)->FindClass(E, "android/content/Intent"); jmethodID mNew = cI ? (*E)->GetMethodID(E, cI, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V") : NULL; if (jx(E) || !mNew) break;
        jmethodID mStart = (*E)->GetMethodID(E, cA, "startActivity", "(Landroid/content/Intent;)V"); if (jx(E) || !mStart) break;
        const char *pages[] = {sdk >= 30 ? "android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION" : "android.settings.APPLICATION_DETAILS_SETTINGS", "android.settings.APPLICATION_DETAILS_SETTINGS"};
        for (int i = 0; i < 2; i++) {   // a device without the first page (ActivityNotFoundException) gets the app's info page
            jobject it = (*E)->NewObject(E, cI, mNew, (*E)->NewStringUTF(E, pages[i]), u);
            if (!jx(E) && it) { (*E)->CallVoidMethod(E, a, mStart, it); if (!jx(E)) { LOG("RomFS: opened Android's page %s for the app", pages[i]); return; } }
        }
    } while (0);
    LOG("[RED] RomFS: Android's All files access page could not be opened: open it by hand (Settings > Apps > the game)");
}
// The app ends and starts again (hle_oe.c: a game that goes back to its application's launcher): the launcher intent in a new, cleared task, then this process ends, and Android starts
// a new one for the activity it was asked for. On a thread of its own: the caller is a guest thread, whose thread register is the game's
static void *relaunch_body(void *u) {
    (void)u; JNIEnv *E; if ((*g_act->vm)->AttachCurrentThread(g_act->vm, &E, NULL) != JNI_OK) return NULL;
    jobject a = g_act->clazz; jclass cA = (*E)->GetObjectClass(E, a); jmethodID mPkg = (*E)->GetMethodID(E, cA, "getPackageName", "()Ljava/lang/String;");
    jstring pkg = mPkg ? (*E)->CallObjectMethod(E, a, mPkg) : NULL;
    jmethodID mPm = jx(E) || !pkg ? NULL : (*E)->GetMethodID(E, cA, "getPackageManager", "()Landroid/content/pm/PackageManager;");
    jobject pm = mPm ? (*E)->CallObjectMethod(E, a, mPm) : NULL;
    jmethodID mGet = jx(E) || !pm ? NULL : (*E)->GetMethodID(E, (*E)->GetObjectClass(E, pm), "getLaunchIntentForPackage", "(Ljava/lang/String;)Landroid/content/Intent;");
    jobject it = mGet ? (*E)->CallObjectMethod(E, pm, mGet, pkg) : NULL;
    if (!jx(E) && it) {
        jmethodID mFl = (*E)->GetMethodID(E, (*E)->GetObjectClass(E, it), "addFlags", "(I)Landroid/content/Intent;"), mStart = (*E)->GetMethodID(E, cA, "startActivity", "(Landroid/content/Intent;)V");
        if (mFl) (*E)->CallObjectMethod(E, it, mFl, (jint)0x10008000);   // FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK
        if (mFl && mStart && !jx(E)) { (*E)->CallVoidMethod(E, a, mStart, it); if (!jx(E)) _exit(0); }   // at once: an activity made in this process would end with it, and the app would stay closed
    }
    (*g_act->vm)->DetachCurrentThread(g_act->vm); return NULL;
}
extern void mtl_drain(void);   // the backend's work done and its pipeline cache written
void dm_app_relaunch(void) {   // returns only when the app could not start itself again; the caller ends it then
    mtl_drain(); dm_perf_gpu_release();   // before the new activity is asked for: both can take a while, and the app ends in any case
    pthread_t t; if (g_act && !pthread_create(&t, NULL, relaunch_body, NULL)) pthread_join(t, NULL);
}
static int romfs_readable(ANativeActivity *act, int sdk) {   // 0: the game cannot read its RomFS, and the app ends
    const char *r = getenv("DM_ROMFS"), *own[] = {g_root, act->internalDataPath}; char rr[4096], orr[4096];
    const char *rp = r && realpath(r, rr) ? rr : r;   // canonical paths: /sdcard/… is the /storage/emulated/0/… Android names the files folder by
    for (int i = 0; i < 2; i++) { const char *o = own[i] && realpath(own[i], orr) ? orr : own[i]; size_t n = o ? strlen(o) : 0;
        if (!rp || (n && !strncmp(rp, o, n) && (rp[n] == '/' || !rp[n]))) return 1; }   // the app's own folders need no permission
    JNIEnv *E = act->env; jclass c; jmethodID m; int ok = -1;   // -1: not known
    if (sdk >= 30) { c = (*E)->FindClass(E, "android/os/Environment"); m = c ? (*E)->GetStaticMethodID(E, c, "isExternalStorageManager", "()Z") : NULL; if (m) ok = (*E)->CallStaticBooleanMethod(E, c, m) ? 1 : 0; }
    else { jstring s = (*E)->NewStringUTF(E, "android.permission.READ_EXTERNAL_STORAGE"); c = (*E)->GetObjectClass(E, act->clazz);
           m = s ? (*E)->GetMethodID(E, c, "checkSelfPermission", "(Ljava/lang/String;)I") : NULL; if (m) ok = (*E)->CallIntMethod(E, act->clazz, m, s) == 0; }   // PERMISSION_GRANTED
    if (jx(E)) ok = -1;
    const char *what = sdk >= 30 ? "All files access" : "the storage permission (READ_EXTERNAL_STORAGE)";
    if (!ok) {
        LOG("[RED] RomFS: %s is outside the app's files folder, and the app does not have %s, so the game cannot read its files there: the game is not started. "
            "Allow it on the device (%s), or install again with porter install, which grants it over adb; the app opens that page and ends",
            r, what, sdk >= 30 ? "Settings > Apps > the game > All files access" : "Settings > Apps > the game > Permissions > Files and media");
        open_access_page(act, sdk); return 0;
    }
    if (ok < 0) LOG("[RED] RomFS: %s is outside the app's files folder, and whether the app has %s is not known (a Java call failed): starting the game anyway", r, what);
    struct stat st; int e = stat(r, &st) ? errno : S_ISDIR(st.st_mode) ? 0 : ENOTDIR;
    if (e) { LOG("[RED] RomFS: %s is not there (errno=%d): an SD card that is not in, or a folder moved or renamed; porter install --romfs-at <folder> points the app at it "
                 "(--romfs-at app: back into the files folder). The game is not started", r, e); return 0; }
    LOG("RomFS: %s, outside the app's files folder (%s granted)", r, what);
    return 1;
}
__attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity *act, void *saved, size_t saved_size) {
    (void)saved; (void)saved_size;
    g_act = act;
    int sdk; { AConfiguration *cfg = AConfiguration_new(); AConfiguration_fromAssetManager(cfg, act->assetManager); g_dpi = AConfiguration_getDensity(cfg); sdk = AConfiguration_getSdkVersion(cfg); AConfiguration_delete(cfg); }
    act->callbacks->onNativeWindowCreated = on_window_created; act->callbacks->onNativeWindowDestroyed = on_window_destroyed;
    act->callbacks->onInputQueueCreated = on_queue_created; act->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    act->callbacks->onPause = on_pause; act->callbacks->onResume = on_resume; act->callbacks->onWindowFocusChanged = on_window_focus; act->callbacks->onDestroy = on_destroy;
    ANativeActivity_setWindowFlags(act, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    static int started; if (started++) return;   // a second onCreate (configuration change) keeps the running game
    JNIEnv *env = act->env;
    jclass activity_class = (*env)->GetObjectClass(env, act->clazz);
    if (activity_class) g_audio_menu_method = (*env)->GetMethodID(env, activity_class, "openAudioMenu", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) g_external_size_menu_method = (*env)->GetMethodID(env, activity_class, "openExternalCanvasMenu", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) g_assignment_menu_method = (*env)->GetMethodID(env, activity_class, "openControllerAssignment", "()V");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (activity_class) (*env)->DeleteLocalRef(env, activity_class);
    snprintf(g_root, sizeof g_root, "%s", act->externalDataPath ? act->externalDataPath : act->internalDataPath);
    assignment_load();
    char p[700];
    snprintf(p, sizeof p, "%s/log.txt", g_root); char prev[720]; snprintf(prev, sizeof prev, "%s/log.prev.txt", g_root); rename(p, prev);
    if (!freopen(p, "w", stderr)) __android_log_print(ANDROID_LOG_ERROR, "dmhost", "cannot write %s", p);
    setvbuf(stderr, NULL, _IOLBF, 0);
    log_build_line(sdk);
    setenv("DM_ROOT", g_root, 1);
    snprintf(p, sizeof p, "%s/RomFS", g_root); setenv("DM_ROMFS", p, 0);
    snprintf(p, sizeof p, "%s/save", act->internalDataPath); mkdir(p, 0700); setenv("DM_SAVE", p, 0);
    snprintf(p, sizeof p, "%s/temp", act->internalDataPath); mkdir(p, 0700); setenv("DM_TEMP", p, 0);
    snprintf(p, sizeof p, "%s/shaders.dmsv", g_root); setenv("DM_VK_SHADERS", p, 0);
    snprintf(p, sizeof p, "%s/env.txt", g_root); env_file(p);
    select_game_language(env);
    // DM_UID=auto (a profile's env row): this install's own user, a random Uid low word made once and kept in internal storage (uid.txt), so two phones in
    // local play are two users (hle_account.c reads DM_UID as hex)
    { const char *e = getenv("DM_UID");
      if (e && !strcmp(e, "auto")) {
          char path[720], hex[24] = ""; snprintf(path, sizeof path, "%s/uid.txt", act->internalDataPath);
          FILE *f = fopen(path, "r"); if (f) { if (!fgets(hex, sizeof hex, f)) hex[0] = 0; fclose(f); }
          hex[strcspn(hex, "\r\n")] = 0; char *end = hex; unsigned long long v = hex[0] ? strtoull(hex, &end, 16) : 0;
          if (!v || *end) {
              v = 0; if ((f = fopen("/dev/urandom", "rb"))) { if (fread(&v, sizeof v, 1, f) != 1) v = 0; fclose(f); }
              if (!v) v = (unsigned long long)time(NULL) * 2654435761ull ^ (unsigned long long)getpid();
              v |= 1; snprintf(hex, sizeof hex, "%016llx", v);
              if ((f = fopen(path, "w"))) { fprintf(f, "%s\n", hex); fclose(f); }
              LOG("[account] DM_UID=auto: made this install's user %s (%s)", hex, path);
          }
          setenv("DM_UID", hex, 1);
      } }
    { const char *e = getenv("DM_MENU_BUTTON"); if (e && *e && !atoi(e)) { atomic_store(&g_menu_btn, 0); LOG("[overlay] DM_MENU_BUTTON=0: no menu button (Back opens the menu)"); } }
#ifdef DM_RELEASE
    unsetenv("DM_CTL");   // a release build takes no remote key presses (the control file is a development tool)
#endif
    // the save manager's requests (saves_android.c), before the host mounts the save: an import chosen in the menu or pushed by porter, an export porter asks for
    if (dm_saves_start(g_root)) { LOG("[saves] the request asked the app to end: the game is not started"); g_quit = 1; return; }
    if (!romfs_readable(act, sdk)) { g_quit = 1; return; }   // after the save manager's requests, which need no RomFS
    settings_load(); dm_haptics_android_start(act, atomic_load(&g_set_rumble));
    if (g_lan_name[0]) dm_lan_set_name(g_lan_name);   // the User Name the player typed in an earlier run: the name other players see
    dm_lan_android_power_save(atomic_load(&g_set_lan_ps));   // (before the Wi-Fi lock is first taken)
    if (atomic_load(&g_set_lan) && dm_lan_on()) { dm_lan_android_start(act); dm_lan_hold(0); }   // a DM_LAN=1 game: Local Play on from the start, as on main, unless the player turned it off in an earlier run (lan=0) (the Wi-Fi lock, and no hold)
    g_vm = act->vm;
    { pthread_t w; if (!pthread_create(&w, NULL, pad_watch, act->vm)) pthread_detach(w); }
    { pthread_t w; if (!pthread_create(&w, NULL, temp_watch, act->vm)) pthread_detach(w); }
    LOG("NX2A host on Android: files %s, RomFS %s, saves %s", g_root, getenv("DM_ROMFS"), act->internalDataPath);
    pthread_t t; pthread_create(&t, NULL, input_thread, NULL); pthread_detach(t);
    // The game's main thread: a 16 MB stack mapped here and handed over whole (pthread_attr_setstack), so the range pthread_getattr_np reports, which
    // svcQueryMemory gives the game as its main thread stack (hle_svc.c), is exactly mapped memory: IL2CPP's garbage collector scans that range from
    // its bottom, and with bionic's own stack the bottom of the reported range was not readable (SIGSEGV at main+0x2a59b4). A guard page sits below it.
    size_t ssz = 16 << 20, guard = 64 << 10;
    uint8_t *stk = mmap(NULL, ssz + guard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    pthread_attr_t at; pthread_attr_init(&at);
    if (stk != MAP_FAILED) { mprotect(stk, guard, PROT_NONE); pthread_attr_setstack(&at, stk + guard, ssz); } else pthread_attr_setstacksize(&at, ssz);
    if (pthread_create(&t, &at, host_thread, NULL)) LOG("[RED] cannot start the host thread"); else pthread_detach(t);
    pthread_attr_destroy(&at);
}

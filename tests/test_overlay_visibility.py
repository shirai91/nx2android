"""Exercise the real Android input dispatch, visibility, menu action and hit testing."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from porter.upstream import android_profile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


ROOT = Path(__file__).resolve().parents[1]


class OverlayVisibility(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            raise unittest.SkipTest('a C compiler is needed for the overlay check')
        front = (ROOT / 'nxnative/dm/android/front_android.c').read_text(encoding='utf-8')
        pad_start = front.index('static int32_t axis(float v) {')
        pad = front[pad_start:front.index('JNIEXPORT void JNICALL Java_org_nx2a_ExternalActivity_assignmentPreview', pad_start)] + front[front.index('static void pad_publish(', pad_start):front.index('// ---- the on-screen gamepad', pad_start)]
        publish = front[front.index('static void assignment_publish(void) {'):front.index('static int assignment_device(')]
        visible = csrc.between(front, 'int dm_overlay_visible(void)', 'int dm_overlay_layout(void)')
        hidden = csrc.between(front, 'int dm_overlay_hidden(', 'float dm_overlay_opacity(')
        menu_btn = csrc.between(front, 'int dm_menu_btn_available(void)', 'static _Atomic int g_set_labels')
        fade = csrc.function(front, 'float dm_menu_btn_fade(')
        hit = csrc.between(front, 'static int ctl_at(', '// dragging the menu button:')
        menu = csrc.between(front, 'static void menu_do(', 'static void menu_touch(')
        zone = csrc.between(front, 'static int zone_stick(', 'static void touch_event(AInputEvent *e) {')   # Stick area half screen (issue #589)
        events = csrc.between(front, 'static void touch_event(AInputEvent *e) {', 'static int on_input(')
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32  // MinGW (the Windows release runner) has no setenv; "NAME=" removes the variable
static int setenv(const char *k, const char *v, int o) { char s[256]; (void)o; snprintf(s, sizeof s, "%s=%s", k, v); return _putenv(s); }
static int unsetenv(const char *k) { char s[256]; snprintf(s, sizeof s, "%s=", k); return _putenv(s); }
#endif
#include "front.h"
#include "overlay_layout.h"
#include "pad_slots.h"
#include "stick_axis.h"
#include "pad_assignment.h"
static _Atomic int g_assign_active, g_assign_dialog;
static pad_assignment_runtime g_assign;
static struct { int present; } g_assign_devices[PA_SOURCES];
static uint64_t g_assign_keys[PA_SOURCES], g_assign_axis_buttons[PA_SOURCES], g_assign_clock, g_shake_btn;
static int g_slot_mu;
#define pthread_mutex_lock(m) ((void)(m))
#define pthread_mutex_unlock(m) ((void)(m))
static void assignment_publish(void);
static void assignment_rumble_check(void) {}
static void assignment_rumble_use(int s, int id) { (void)s; (void)id; }
static void assignment_axes(int s, uint64_t b, const int32_t a[4]) { (void)s; (void)b; (void)a; }
static int assignment_device(int id) { (void)id; return 0; }
static int assignment_attach(int id, const char *key) { (void)id; (void)key; return 0; }
static void *g_assignment_menu_method;
static _Atomic int g_set_overlay, g_overlay, g_pads, g_edit, g_menu_btn = 1, g_set_menu_autohide;
static _Atomic int64_t g_menu_reveal_until;
static int g_menu_reveal_ptr = -1;
#define MENU_REVEAL_NS 4000000000ll
#define MENU_FADE_NS    500000000ll
static _Atomic int g_cust[2][2][OV_N][4];
static _Atomic int g_set_rumble, g_set_fps, g_set_sr, g_set_labels, g_menu_tab, g_sv_st, g_set_zone, g_set_touch, g_set_display, g_fps_ver, g_stick_at[2][2], g_menu;
static _Atomic int g_menu_exit_armed;   // front_android.c: Exit game armed (one press; the next press on it ends the game)
static int layout, saves;
int dm_menu_assignment_available(void) { return 0; }
int dm_menu_external_size_available(void) { return 0; }
int dm_menu_lan_available(void) { return 0; }   // local play off: no Multiplayer tab
int dm_menu_audio_available(void) { return 0; }   // (dm_menu_mode_available: front_android.c's own, in the copied part)
int dm_overlay_layout(void) { return layout; }
float dm_overlay_scale(void) { return 1; }
int dm_external_active(void) { return 0; }
int dm_overlay_dpi(void) { return 0; }
int dm_overlay_custom(int l, int c, float *x, float *y, float *s) {
    (void)l; (void)c; (void)x; (void)y; *s = 1; return 0;
}
static void settings_save(void) { saves++; }
static void dm_haptics_android_set(int on) { (void)on; }
static void dm_haptics_android_tap(void) {}
static int dm_opmode(void) { return 0; }
static void dm_set_opmode(int mode) { (void)mode; }
static int pad_labels(void) { return 0; }
static void menu_tab(int tab) { (void)tab; }
static void dm_lan_hold(int held) { (void)held; }   // hle_ldn.c, and front_android.c's copy of its view
static int dm_lan_held(void) { return 0; }
static void lan_refresh(void) {}
static _Atomic int g_set_lan, g_set_lan_ps;
static void *g_act;
static void dm_lan_android_start(void *act) { (void)act; }   // lan_android.c: the Wi-Fi locks
static void dm_lan_android_power_save(int on) { (void)on; }   // lan_android.c: the Wi-Fi lock follows the power save switch
static void dm_lan_android_hold(int held) { (void)held; }   // lan_android.c: the Wi-Fi locks follow Local Play
static void hold_sync(void) {}
static void *lan_name_entry(void *arg) { return arg; }   // the user name's text entry (no thread is started here)
#define pthread_t int
#define pthread_create(t, attr, fn, arg) ((void)(t), (void)(attr), (void)(fn), (void)(arg), 1)
#define pthread_detach(t) ((void)(t))
static void menu_display(int v) { atomic_store(&g_set_display, v); }
static int fps_opt_press(int item) { (void)item; return 0; }
static void ed_open(void) {}
static void sp_open(void) {}
static void save_export(void) {}
static void *g_audio_menu_method, *g_external_size_menu_method;
static void menu_java(void *method, const char *name) { (void)method; (void)name; }
static void menu_close(void) {}
static int exits;
static void menu_exit(void) { exits++; }   // front_android.c: the armed Exit game's second press ends the game
static void dm_overlay_redraw(void) {}
static int profile_fps_target;
static int dm_pacing_target(const char **src) { const char *e = getenv("DM_FPS_TARGET"); (void)src; return e ? atoi(e) : profile_fps_target; }   // dm_pacing.c
''' + menu_btn + visible + hidden + fade + hit + menu + r'''
// Synthetic Android events. The production dispatch and touch handlers below consume them.
enum { AINPUT_SOURCE_TOUCHSCREEN = 1, AINPUT_SOURCE_GAMEPAD = 2, AINPUT_SOURCE_JOYSTICK = 4, AINPUT_SOURCE_KEYBOARD = 8 };
enum { AINPUT_EVENT_TYPE_KEY = 1, AINPUT_EVENT_TYPE_MOTION };
enum { AKEYCODE_BACK = 1, AKEYCODE_BUTTON_MODE, AKEYCODE_MENU, TEST_PAD_KEY };
enum { AKEY_EVENT_ACTION_DOWN, AKEY_EVENT_ACTION_UP };
enum { AMOTION_EVENT_ACTION_DOWN, AMOTION_EVENT_ACTION_UP, AMOTION_EVENT_ACTION_CANCEL,
       AMOTION_EVENT_ACTION_POINTER_DOWN, AMOTION_EVENT_ACTION_POINTER_UP };
enum { AMOTION_EVENT_ACTION_MASK = 255, AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT = 8 };
enum { AMOTION_EVENT_AXIS_X, AMOTION_EVENT_AXIS_Y, AMOTION_EVENT_AXIS_Z, AMOTION_EVENT_AXIS_RZ,
       AMOTION_EVENT_AXIS_LTRIGGER, AMOTION_EVENT_AXIS_RTRIGGER, AMOTION_EVENT_AXIS_HAT_X,
       AMOTION_EVENT_AXIS_HAT_Y, AMOTION_EVENT_AXIS_BRAKE, AMOTION_EVENT_AXIS_GAS };
typedef struct { int source, type, action, key, device; float x, y, axis[10]; } AInputEvent;
typedef int ANativeWindow;
static int width, height, window, vibration = -1, touches, menu_opens, pad_publications, g_pad_used;
static uint64_t g_btn[DM_PLAYERS], touch_buttons;
static _Atomic uint64_t g_touch_btn;   // as in front_android.c: the touch handler swaps it with atomic_exchange
static float g_ax[DM_PLAYERS][8];
static int32_t pad_sticks[DM_PLAYERS][4];
static uint64_t pad_buttons[DM_PLAYERS];
static uint32_t players_mask;
// The players (each controller its own): the slots, and the Java side stubbed. Devices 7 (a keyboard) and -1 (`adb shell input`'s virtual one) are not
// controllers; every other id is one, until the test marks it gone. Device 45 is device 44 back under a new id, 46 another controller with 42's name
static pad_slots g_slots;
static int g_pad_merge = -1, g_ndev_key, key_reads, log_taken, dev_gone[256];
static struct { int id; char key[64]; } g_dev_key[16];
static int pad_dev_kind(int id) { return id == 7 || id == -1 ? 0 : id >= 0 && id < 256 && dev_gone[id] ? -1 : 1; }
static void pad_key_now(int id, char *out, size_t n) { key_reads++; snprintf(out, n, "pad-%d", id == 45 ? 44 : id == 46 ? 42 : id); }
static void log_line(const char *f, ...) { if (strstr(f, "are taken")) log_taken++; }
static int32_t touch_sticks[4];
static int g_ptr_ctl[32];
static float g_ptr_origin[32][2];
static struct { int id, moved; } g_drag = {-1, 0};
static _Atomic int g_sp_on, g_tx_on, g_pad_in, g_knob[2][2];
static _Atomic int64_t g_menu_t, g_press_t[16], g_stick_t[2];
static struct { int sel; } g_tx;
static int g_tx_mu;
#define LOG(...) log_line(__VA_ARGS__)
#define AInputEvent_getSource(e) ((e)->source)
#define AInputEvent_getType(e) ((e)->type)
#define AInputEvent_getDeviceId(e) ((e)->device)
#define AKeyEvent_getKeyCode(e) ((e)->key)
#define AKeyEvent_getAction(e) ((e)->action)
#define AKeyEvent_getRepeatCount(e) (0)
#define AMotionEvent_getAction(e) ((e)->action)
#define AMotionEvent_getPointerCount(e) (1u)
#define AMotionEvent_getPointerId(e, i) ((void)(i), 0)
#define AMotionEvent_getX(e, i) ((void)(i), (e)->x)
#define AMotionEvent_getY(e, i) ((void)(i), (e)->y)
#define AMotionEvent_getAxisValue(e, a, i) ((void)(i), (e)->axis[a])
#define ANativeWindow_getWidth(w) ((void)(w), width)
#define ANativeWindow_getHeight(w) ((void)(w), height)
#define menu_grab(ptr, ctl, x, y, W, H) ((void)(ctl), (void)(x), (void)(y), (void)(W), (void)(H), g_drag.id = (ptr))
#define menu_drag(ctl, x, y, W, H) ((void)(ctl), (void)(x), (void)(y), (void)(W), (void)(H))
#define ed_touch(e, W, H) ((void)(e), (void)(W), (void)(H))
#define sp_touch(e, W, H) ((void)(e), (void)(W), (void)(H))
#define menu_touch(e, W, H) ((void)(e), (void)(W), (void)(H))
#define tx_touch(e, W, H) ((void)(e), (void)(W), (void)(H))
static ANativeWindow *phone_window(void) { return &window; }
static int64_t fake_ns = 1000000000ll;
static int64_t mono_ns(void) { return fake_ns; }
static void dm_haptics_android_device(int id) { vibration = id; }
static void menu_open(int tab) { (void)tab; menu_opens++; }
static void menu_key(uint64_t bit) { (void)bit; }
static uint64_t key_bit(int code) { return code == TEST_PAD_KEY ? DM_BTN_A : 0; }
static int tx_key(AInputEvent *e) { (void)e; return 1; }
static void tx_changed(void) {}
void dm_pad_players(uint32_t n) { assert(n & 1); players_mask = n; }
void dm_pad_players_exact(uint32_t n) { players_mask = n; }
uint32_t dm_player_npad(int p) { return (uint32_t)p; }
static int one_player_game;   // hle_hid.c: a one-player game merges every player into player 1
int dm_player_seen_as(int p) { return p < 0 ? -1 : one_player_game ? 0 : p; }
void dm_pad_set_player(int p, uint64_t b, int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    assert(p >= 0 && p < DM_PLAYERS);
    pad_buttons[p] = b;
    pad_sticks[p][0] = lx; pad_sticks[p][1] = ly; pad_sticks[p][2] = rx; pad_sticks[p][3] = ry;
    pad_publications++;
}
void dm_input_set(uint64_t b, int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    touch_buttons = b; touch_sticks[0] = lx; touch_sticks[1] = ly; touch_sticks[2] = rx; touch_sticks[3] = ry;
}
void dm_touch_set(const dm_touch *points, int n) { (void)points; touches = n; }
static void (*dm_picture_rect)(float r[4]);
''' + pad + zone + publish + events + r'''
static void controls(int shown);
static void input_handoff(int test) {
    width = layout ? 2400 : 1920; height = 1080;
    atomic_store(&g_set_overlay, test != 6);
    atomic_store(&g_overlay, 1);
    atomic_store(&g_pads, test == 5 ? 0 : 1);
    AInputEvent pad = {.source = AINPUT_SOURCE_GAMEPAD, .type = AINPUT_EVENT_TYPE_KEY,
                       .key = TEST_PAD_KEY, .action = AKEY_EVENT_ACTION_DOWN, .device = 42};
    int before = pad_publications;
    assert(handle_event(&pad) == 1);
    assert(g_btn[0] & DM_BTN_A);
    assert(pad_publications == before + 1 && vibration == 42);
    assert(dm_overlay_visible() == 2); controls(0);
    AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                       .action = AMOTION_EVENT_ACTION_DOWN, .x = width * 0.5f, .y = height * 0.5f};
    assert(handle_event(&tap) == 1);
    assert(touches == 1 && touch_buttons == 0);
    assert(vibration == (test == 5 ? -1 : 42));
    assert(dm_overlay_visible() == (test == 6 ? 2 : 1)); controls(test != 6);
    pad = (AInputEvent){.source = AINPUT_SOURCE_JOYSTICK, .type = AINPUT_EVENT_TYPE_MOTION, .device = 42};
    pad.axis[AMOTION_EVENT_AXIS_X] = 0.7f;
    assert(handle_event(&pad) == 1);
    assert(g_ax[0][0] == 0.7f && pad_publications == before + 2 && vibration == 42);
    assert(dm_overlay_visible() == 2); controls(0);
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU) {
        float b[4]; ov_box(&OV_CTLS[i], width, height, b);
        tap.x = b[0]; tap.y = b[1];
        before = menu_opens;
        assert(handle_event(&tap) == 1 && touches == 0);
        tap.action = AMOTION_EVENT_ACTION_UP;
        assert(handle_event(&tap) == 1 && menu_opens == before + 1);
    }
}

static void motion_handoff(void) {
    width = layout ? 2400 : 1920; height = 1080;
    atomic_store(&g_set_overlay, 1);
    atomic_store(&g_overlay, 1);
    atomic_store(&g_pads, 0);
    atomic_store(&g_pad_in, -1);
    g_pad_used = 0; memset(g_btn, 0, sizeof g_btn); vibration = -1;
    AInputEvent idle = {.source = AINPUT_SOURCE_JOYSTICK, .type = AINPUT_EVENT_TYPE_MOTION, .device = 43};
    assert(handle_event(&idle) == 1);
    assert(dm_overlay_visible() == 1 && !g_pad_used && atomic_load(&g_pad_in) == -1 && vibration == -1);
    const struct { int code; float active, idle; int stick; uint64_t button; } cases[] = {
        {AMOTION_EVENT_AXIS_X,         0.12f,  0.119f,  0, 0},
        {AMOTION_EVENT_AXIS_Y,        -0.12f, -0.119f,  1, 0},
        {AMOTION_EVENT_AXIS_Z,         0.12f,  0.119f,  2, 0},
        {AMOTION_EVENT_AXIS_RZ,       -0.12f, -0.119f,  3, 0},
        {AMOTION_EVENT_AXIS_LTRIGGER,  0.51f,  0.5f,   -1, DM_BTN_ZL},
        {AMOTION_EVENT_AXIS_RTRIGGER,  0.51f,  0.5f,   -1, DM_BTN_ZR},
        {AMOTION_EVENT_AXIS_HAT_X,    -0.51f, -0.5f,   -1, DM_BTN_LEFT},
        {AMOTION_EVENT_AXIS_HAT_Y,     0.51f,  0.5f,   -1, DM_BTN_DOWN},
        {AMOTION_EVENT_AXIS_BRAKE,     0.51f,  0.5f,   -1, DM_BTN_ZL},
        {AMOTION_EVENT_AXIS_GAS,       0.51f,  0.5f,   -1, DM_BTN_ZR},
    };
    float a[4] = {0};
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].btn == DM_BTN_A) ov_box(&OV_CTLS[i], width, height, a);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int code = cases[i].code, stick = cases[i].stick;
        AInputEvent pad = {.source = AINPUT_SOURCE_JOYSTICK, .type = AINPUT_EVENT_TYPE_MOTION, .device = 42};
        pad.axis[code] = cases[i].active;
        assert(handle_event(&pad) == 1);
        assert(dm_overlay_visible() == 2 && g_pad_used && atomic_load(&g_pad_in) == 42 && vibration == 42);
        assert(pad_buttons[0] == cases[i].button);
        if (stick >= 0) assert(pad_sticks[0][stick] == (int32_t)(0.12f * DM_STICK_MAX));

        atomic_store(&g_pads, 1);
        AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                           .action = AMOTION_EVENT_ACTION_DOWN, .x = width * 0.5f, .y = height * 0.5f};
        assert(handle_event(&tap) == 1 && dm_overlay_visible() == 1);
        tap.action = AMOTION_EVENT_ACTION_UP;
        assert(handle_event(&tap) == 1);

        int before = pad_publications;
        pad.axis[code] = cases[i].idle;
        assert(handle_event(&pad) == 1);
        assert(handle_event(&idle) == 1);   // (device 43 holds no player: nothing of its idle report is published)
        assert(pad_publications == before + 1 && !pad_buttons[0]);
        for (int j = 0; j < 4; j++) assert(pad_sticks[0][j] == 0);
        assert(dm_overlay_visible() == 1 && atomic_load(&g_pad_in) == 42 && vibration == 42);

        tap.x = a[0]; tap.y = a[1]; tap.action = AMOTION_EVENT_ACTION_DOWN;
        assert(handle_event(&tap) == 1 && touch_buttons == DM_BTN_A && touches == 0);
        tap.action = AMOTION_EVENT_ACTION_UP;
        assert(handle_event(&tap) == 1 && !touch_buttons);
    }
}

// Each controller a player of its own (PR #238 review): only controllers take players, and only on input that counts; a refused one is logged once
static void players(void) {
    width = 1920; height = 1080; layout = 0;
    atomic_store(&g_set_overlay, 1); atomic_store(&g_overlay, 1);
    AInputEvent idle = {.source = AINPUT_SOURCE_JOYSTICK, .type = AINPUT_EVENT_TYPE_MOTION, .device = 43};
    assert(handle_event(&idle) == 1 && pad_slot_mask(&g_slots) == 0 && pad_publications == 0);   // an idle report takes no player (issue #210)
    AInputEvent key = {.source = AINPUT_SOURCE_KEYBOARD, .type = AINPUT_EVENT_TYPE_KEY, .key = TEST_PAD_KEY, .action = AKEY_EVENT_ACTION_DOWN, .device = 7};
    assert(handle_event(&key) == 1 && (g_btn[0] & DM_BTN_A) && pad_buttons[0] == DM_BTN_A && pad_slot_mask(&g_slots) == 0 && players_mask == 1);   // a keyboard: player 1's
    key.action = AKEY_EVENT_ACTION_UP; assert(handle_event(&key) == 1 && !pad_buttons[0]);
    key.device = -1; key.action = AKEY_EVENT_ACTION_DOWN;
    assert(handle_event(&key) == 1 && pad_buttons[0] == DM_BTN_A && pad_slot_mask(&g_slots) == 0);   // `adb shell input keyevent`: player 1's
    key.action = AKEY_EVENT_ACTION_UP; assert(handle_event(&key) == 1 && !pad_buttons[0]);
    AInputEvent pad = {.source = AINPUT_SOURCE_GAMEPAD, .type = AINPUT_EVENT_TYPE_KEY, .key = TEST_PAD_KEY, .action = AKEY_EVENT_ACTION_DOWN, .device = 42};
    pad.action = AKEY_EVENT_ACTION_UP; int pubs = pad_publications;
    assert(handle_event(&pad) == 1 && pad_slot_mask(&g_slots) == 0 && pad_publications == pubs && vibration != 42);   // a release takes no player (and, as #296, is no new input)
    pad.action = AKEY_EVENT_ACTION_DOWN;
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(42)) == 0 && vibration == 42);
    pad.device = 44;
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(44)) == 1 && pad_buttons[1] == DM_BTN_A && players_mask == 3 && vibration == 42);
    AInputEvent stick = {.source = AINPUT_SOURCE_JOYSTICK, .type = AINPUT_EVENT_TYPE_MOTION, .device = 42};
    stick.axis[AMOTION_EVENT_AXIS_X] = 0.7f;
    assert(handle_event(&stick) == 1 && pad_sticks[0][0] > 0);
    assert(handle_event(&idle) == 1 && pad_sticks[0][0] > 0 && pad_slot_of(&g_slots, pad_owner(43)) < 0);   // it does not let go of player 1's stick either
    for (int d = 0; d < DM_PLAYERS - 2; d++) { pad.device = 100 + d; assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(100 + d)) == 2 + d); }
    assert(pad_slot_mask(&g_slots) == (1u << DM_PLAYERS) - 1);
    int reads = key_reads; pad.device = 200;
    for (int i = 0; i < 3; i++) assert(handle_event(&pad) == 1);
    assert(log_taken == 1 && key_reads == reads + 1 && pad_slot_of(&g_slots, pad_owner(200)) < 0);   // refused: logged once, its descriptor read once
    pad_gone(101);
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(200)) == 3);   // a player went: the refused controller takes it at its next input
    dev_gone[44] = 1; pad.device = 45;   // player 2's controller back as device 45 before pad_watch saw 44 go
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(45)) == 1 && pad_slot_of(&g_slots, pad_owner(44)) < 0);
    pad_gone(44); assert(pad_slot_of(&g_slots, pad_owner(45)) == 1);   // pad_watch's later word on 44 changes nothing
    pad_gone(102); pad.device = 46;   // a controller with 42's name while 42 is still there: a player of its own
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(46)) == 4 && pad_slot_of(&g_slots, pad_owner(42)) == 0);
    pad_gone(103); pad_learn(47, "learned"); reads = key_reads; pad.device = 47;   // a descriptor pad_watch learned is not read again
    assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(47)) == 5 && key_reads == reads && !strcmp(g_slots.last[5], "learned"));
    assert(vibration == 42);   // the players that went were not player 1: its controller keeps the rumble
    pad_gone(42); assert(vibration == -1 && pad_slot_of(&g_slots, pad_owner(45)) == 1);   // player 1's went while player 2's is in use: the rumble back to the phone
    AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION, .action = AMOTION_EVENT_ACTION_DOWN, .x = width * 0.5f, .y = height * 0.5f};
    assert(handle_event(&tap) == 1 && dm_overlay_visible() == 1);   // player 1 plays on touch now
    tap.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&tap) == 1);
    pad.device = 45; assert(handle_event(&pad) == 1 && pad_buttons[1] == DM_BTN_A && dm_overlay_visible() == 1 && vibration == -1);   // player 2's press leaves player 1's controls up
    stick.device = 45; assert(handle_event(&stick) == 1 && pad_sticks[1][0] > 0 && dm_overlay_visible() == 1);   // and so does player 2's stick
    one_player_game = 1;   // in a one-player game player 2's slot plays as player 1 (hle_hid.c merged_players): its press hides the controls and takes the rumble, as on main
    pad.device = 45; assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(45)) == 1 && dm_overlay_visible() == 2 && vibration == 45);
    one_player_game = 0; tap.action = AMOTION_EVENT_ACTION_DOWN;
    assert(handle_event(&tap) == 1 && dm_overlay_visible() == 1); tap.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&tap) == 1);
    pad.device = 48; assert(handle_event(&pad) == 1 && pad_slot_of(&g_slots, pad_owner(48)) == 0 && vibration == 48 && dm_overlay_visible() == 2);   // the next player 1 takes it (and the rumble) at its input
}

static void controls(int shown) {
    float W = layout ? 2400 : 1920, H = 1080;
    int button = -1, menu = -1;
    for (int i = 0; i < OV_N; i++) {
        if (OV_CTLS[i].btn == DM_BTN_A) button = i;
        if (OV_CTLS[i].kind == OV_MENU) menu = i;
    }
    assert(button >= 0 && menu >= 0);
    float b[4], m[4];
    ov_box(&OV_CTLS[button], W, H, b); ov_box(&OV_CTLS[menu], W, H, m);
    assert(ctl_at(b[0], b[1], W, H) == (shown ? button : -1));
    assert(ctl_at(m[0], m[1], W, H) == menu);
    assert(ctl_at(W * 0.5f, H * 0.5f, W, H) == -1);
}
static void hidden_controls(void) {
    atomic_store(&g_set_overlay, 1); atomic_store(&g_overlay, 1);
    int button = -1;
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].btn == DM_BTN_A) button = i;
    assert(button >= 0);
    controls(1);
    atomic_store(&g_cust[0][layout][button][3], 1);
    assert(dm_overlay_hidden(layout, button) && dm_overlay_off(layout, button));
    assert(!dm_overlay_hidden(1 - layout, button));
    assert(!dm_overlay_hidden(-1, button) && !dm_overlay_hidden(layout, OV_N));
    controls(0);
    // Hidden controls remain selectable while editing either stored layout.
    atomic_store(&g_cust[1][layout][button][3], 1); atomic_store(&g_edit, 1);
    assert(dm_overlay_hidden(layout, button) && !dm_overlay_off(layout, button));
    controls(1);
    atomic_store(&g_edit, 0); atomic_store(&g_cust[0][layout][button][3], 0);
    controls(1);
}
static void assigned_keyboard(void) {
    width = 1920; height = 1080; atomic_store(&g_assign_active, 1);
    pa_runtime_init(&g_assign); pa_runtime_attach(&g_assign, 2);
    assert(pa_runtime_move(&g_assign, 1, 0, 0)); assert(pa_runtime_move(&g_assign, 2, 1, 0));
    atomic_store(&g_set_overlay, 1);
    menu_do(OVM_TOUCH);
    assert(dm_overlay_visible() == 3); controls(0);
    AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                       .action = AMOTION_EVENT_ACTION_DOWN, .x = width * .5f, .y = height * .5f};
    assert(handle_event(&tap) == 1 && touches == 1);
    tap.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&tap) == 1);
    menu_do(OVM_TOUCH);
    assert(dm_overlay_visible() == 1); controls(1);
    AInputEvent key = {.source = AINPUT_SOURCE_KEYBOARD, .type = AINPUT_EVENT_TYPE_KEY,
                       .key = TEST_PAD_KEY, .action = AKEY_EVENT_ACTION_DOWN, .device = 7};
    assert(handle_event(&key) == 1 && players_mask == 3 && (pad_buttons[0] & DM_BTN_A));
    key.action = AKEY_EVENT_ACTION_UP;
    assert(handle_event(&key) == 1 && players_mask == 3 && !(pad_buttons[0] & DM_BTN_A));
    atomic_store(&g_assign_active, 0);
}
// DM_MENU_BUTTON=0 (issue #397): the menu button is hidden in play with the gamepad shown or not, a touch on its place goes to the game,
// Back still opens and closes the menu, and the layout editor can still choose it (shown darkened there)
static void no_menu_button(void) {
    width = layout ? 2400 : 1920; height = 1080;
    int menu = -1;
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU) menu = i;
    assert(menu >= 0);
    atomic_store(&g_menu_btn, 0); atomic_store(&g_edit, 0); atomic_store(&g_menu, 0);
    assert(dm_overlay_hidden(layout, menu) && dm_overlay_off(layout, menu));
    float m[4]; ov_box(&OV_CTLS[menu], width, height, m);
    for (int shown = 0; shown < 2; shown++) {
        atomic_store(&g_set_overlay, shown); atomic_store(&g_overlay, 1); atomic_store(&g_pads, 0);
        assert(dm_overlay_visible() == (shown ? 1 : 2));
        assert(ctl_at(m[0], m[1], width, height) != menu);
        if (!shown) assert(ctl_at(m[0], m[1], width, height) == -1);
        int before = menu_opens;
        AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                           .action = AMOTION_EVENT_ACTION_DOWN, .x = m[0], .y = m[1]};
        assert(handle_event(&tap) == 1);
        if (!shown) assert(touches == 1);   // the game's touch
        tap.action = AMOTION_EVENT_ACTION_UP;
        assert(handle_event(&tap) == 1 && menu_opens == before);
        AInputEvent back = {.source = 0, .type = AINPUT_EVENT_TYPE_KEY, .key = AKEYCODE_BACK, .action = AKEY_EVENT_ACTION_DOWN};
        assert(handle_event(&back) == 1 && menu_opens == before + 1);
        back.action = AKEY_EVENT_ACTION_UP;
        assert(handle_event(&back) == 1 && menu_opens == before + 1);
    }
    atomic_store(&g_edit, 1);
    assert(dm_overlay_hidden(layout, menu) && !dm_overlay_off(layout, menu));
    assert(ctl_at(m[0], m[1], width, height) == menu);
    atomic_store(&g_edit, 0); atomic_store(&g_menu_btn, 1);
    assert(!dm_overlay_hidden(layout, menu) && !dm_overlay_off(layout, menu));
    atomic_store(&g_set_overlay, 0); controls(0);   // the default again: the menu button answers
}
static void edge_stick(void) {
    width = layout ? 2400 : 1920; height = 1080;
    atomic_store(&g_set_overlay, 1); atomic_store(&g_overlay, 1); atomic_store(&g_pads, 0);
    int stick = -1; for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_STICK_L) stick = i;
    assert(stick >= 0); float b[4]; ov_box(&OV_CTLS[stick], width, height, b);
    AInputEvent touch = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                         .action = AMOTION_EVENT_ACTION_DOWN, .x = b[2] * .9f, .y = b[1]};
    assert(ctl_at(touch.x, touch.y, width, height) == stick);
    assert(handle_event(&touch) == 1 && touch_sticks[0] < 0 && touch_sticks[0] > -DM_STICK_MAX / 4);
    touch.action = 5; touch.x = 0; assert(handle_event(&touch) == 1 && touch_sticks[0] <= -DM_STICK_MAX + 1);
    touch.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&touch) == 1 && touch_sticks[0] == 0);
    touch.action = AMOTION_EVENT_ACTION_DOWN; touch.x = b[2]; assert(ctl_at(touch.x, touch.y, width, height) == stick);
    assert(handle_event(&touch) == 1 && touch_sticks[0] == 0);
    touch.action = 5; touch.x = b[2] * 1.5f; assert(handle_event(&touch) == 1); int32_t half = touch_sticks[0];
    touch.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&touch) == 1);
    touch.action = AMOTION_EVENT_ACTION_DOWN; touch.x = b[2] * 1.2f; assert(ctl_at(touch.x, touch.y, width, height) == stick);
    assert(handle_event(&touch) == 1 && touch_sticks[0] == 0);
    touch.action = 5; touch.x += b[2] * .5f; assert(handle_event(&touch) == 1 && abs(touch_sticks[0] - half) <= 1);
    touch.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&touch) == 1 && touch_sticks[0] == 0);
    if (!layout) {   // the phone right stick reaches close to the bottom of the window
        stick = -1; for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_STICK_R) stick = i;
        assert(stick >= 0); ov_box(&OV_CTLS[stick], width, height, b);
        touch.action = AMOTION_EVENT_ACTION_DOWN; touch.x = b[0]; touch.y = height - b[2] * .9f;
        assert(ctl_at(touch.x, touch.y, width, height) == stick);
        assert(handle_event(&touch) == 1 && touch_sticks[3] < 0 && touch_sticks[3] > -DM_STICK_MAX / 4);
        touch.action = 5; touch.y = height; assert(handle_event(&touch) == 1 && touch_sticks[3] <= -DM_STICK_MAX + 1);
        touch.action = AMOTION_EVENT_ACTION_UP; assert(handle_event(&touch) == 1 && touch_sticks[3] == 0);
    }
}

static void menu_autohide(void) {
    width = layout ? 2400 : 1920; height = 1080;
    int menu = -1, minus = -1;
    for (int i = 0; i < OV_N; i++) {
        if (OV_CTLS[i].kind == OV_MENU) menu = i;
        if (OV_CTLS[i].btn == DM_BTN_MINUS) minus = i;
    }
    assert(menu >= 0 && minus >= 0);
    float m[4], mn[4]; ov_box(&OV_CTLS[menu], width, height, m); ov_box(&OV_CTLS[minus], width, height, mn);
    fake_ns = 10000000000ll;
    atomic_store(&g_menu_btn, 1); atomic_store(&g_set_menu_autohide, 0);
    atomic_store(&g_menu_reveal_until, 0); atomic_store(&g_edit, 0); atomic_store(&g_menu, 0);
    atomic_store(&g_set_overlay, 0); atomic_store(&g_overlay, 1); atomic_store(&g_pads, 0);
    g_menu_reveal_ptr = -1; saves = 0;

    // Default (Shown): always full alpha, available in menu, single tap opens menu.
    assert(dm_menu_btn_available() == 1 && dm_menu_btn_autohide() == 0);
    assert(ov_menu_item(0, 3) == OVM_MENU_BTN);
    assert(dm_menu_btn_fade(fake_ns) == 1.0f);

    // Toggling OVM_MENU_BTN enables Auto-hide and persists.
    menu_do(OVM_MENU_BTN);
    assert(saves == 1 && dm_menu_btn_autohide() == 1);
    assert(dm_menu_btn_fade(fake_ns) == 0.0f);

    // Pause menu and layout editor always show the menu button at full alpha.
    atomic_store(&g_menu, 1); assert(dm_menu_btn_fade(fake_ns) == 1.0f); atomic_store(&g_menu, 0);
    atomic_store(&g_edit, 1); assert(dm_menu_btn_fade(fake_ns) == 1.0f); atomic_store(&g_edit, 0);

    // Tap near the hidden menu button reveals it for 4 s without opening the menu or passing touch to the game.
    int before = menu_opens;
    AInputEvent tap = {.source = AINPUT_SOURCE_TOUCHSCREEN, .type = AINPUT_EVENT_TYPE_MOTION,
                       .action = AMOTION_EVENT_ACTION_DOWN, .x = m[0] + m[2] * 1.5f, .y = m[1]};
    assert(handle_event(&tap) == 1 && touches == 0 && menu_opens == before);
    assert(dm_menu_btn_fade(fake_ns) == 1.0f);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1 && menu_opens == before);

    // Mid-window still fully visible; tapping the revealed menu button opens the pause menu.
    fake_ns += 2000000000ll;
    assert(dm_menu_btn_fade(fake_ns) == 1.0f);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = m[0]; tap.y = m[1];
    assert(handle_event(&tap) == 1 && touches == 0);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1 && menu_opens == before + 1);

    // After the reveal window fades linearly over the last 0.5 s and hides again.
    fake_ns += MENU_REVEAL_NS - MENU_FADE_NS / 2;
    assert(fabsf(dm_menu_btn_fade(fake_ns) - 0.5f) < 0.01f);
    fake_ns += MENU_FADE_NS;
    assert(dm_menu_btn_fade(fake_ns) == 0.0f);

    // When the touch gamepad is shown, tapping an adjacent button (-) is not absorbed by the reveal halo.
    atomic_store(&g_set_overlay, 1); atomic_store(&g_overlay, 1);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = mn[0]; tap.y = mn[1];
    assert(handle_event(&tap) == 1 && (touch_buttons & DM_BTN_MINUS) && dm_menu_btn_fade(fake_ns) == 0.0f);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1 && !touch_buttons);

    // Tapping the middle of the screen still passes through to the game without revealing the menu button.
    atomic_store(&g_set_overlay, 0);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = width * 0.5f; tap.y = height * 0.5f;
    assert(handle_event(&tap) == 1 && touches == 1 && dm_menu_btn_fade(fake_ns) == 0.0f);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1);

    // With Stick area = Half and gamepad shown, tapping the hidden menu corner still reveals the menu button instead of grabbing a half-screen stick.
    atomic_store(&g_set_overlay, 1); atomic_store(&g_overlay, 1); atomic_store(&g_set_zone, 1);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = m[0] + m[2] * 1.5f; tap.y = m[1];
    assert(handle_event(&tap) == 1 && dm_menu_btn_fade(fake_ns) == 1.0f && touch_sticks[0] == 0 && touch_sticks[2] == 0);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1);
    fake_ns += MENU_REVEAL_NS + 1;
    atomic_store(&g_set_zone, 0); atomic_store(&g_set_overlay, 0);

    // With Touch input on (touch passthrough), tapping the hidden menu corner reveals the menu button without passing touch to the game or restoring the gamepad.
    atomic_store(&g_set_touch, 1); atomic_store(&g_overlay, 0);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = m[0] + m[2] * 1.5f; tap.y = m[1];
    assert(handle_event(&tap) == 1 && touches == 0 && dm_menu_btn_fade(fake_ns) == 1.0f && atomic_load(&g_overlay) == 0);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1);
    fake_ns += MENU_REVEAL_NS + 1;
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = width * 0.5f; tap.y = height * 0.5f;
    assert(handle_event(&tap) == 1 && touches == 1 && dm_menu_btn_fade(fake_ns) == 0.0f && atomic_load(&g_overlay) == 0);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1);
    atomic_store(&g_set_touch, 0); atomic_store(&g_overlay, 1);

    // With DM_MENU_BUTTON=0, the setting row is hidden and the top zone passes through to the game.
    atomic_store(&g_menu_btn, 0);
    assert(dm_menu_btn_available() == 0 && ov_menu_item(0, 3) == -1);
    tap.action = AMOTION_EVENT_ACTION_DOWN; tap.x = m[0]; tap.y = m[1];
    assert(handle_event(&tap) == 1 && touches == 1);
    tap.action = AMOTION_EVENT_ACTION_UP;
    assert(handle_event(&tap) == 1);

    // Reset back to defaults.
    atomic_store(&g_menu_btn, 1); atomic_store(&g_set_menu_autohide, 0); atomic_store(&g_menu_reveal_until, 0);
}

int main(int argc, char **argv) {
    assert(argc == 2); int test = atoi(argv[1]);
    if (test == 12) { for (layout = 0; layout < 2; layout++) menu_autohide(); return 0; }
    if (test == 13) {   // Exit game: the first press arms ("Exit game?"), the second ends the game; any other row's press takes it back to plain
        menu_do(OVM_EXIT);
        assert(exits == 0 && atomic_load(&g_menu_exit_armed) == 1);
        menu_do(OVM_EXIT);
        assert(exits == 1);
        menu_do(OVM_SHARP);   // (the slider's row does nothing: here it only stands for "another row")
        assert(atomic_load(&g_menu_exit_armed) == 0);
        return 0;
    }
    if (test == 14) { assigned_keyboard(); return 0; }
    if (test == 10) { players(); return 0; }
    if (test == 11) { for (layout = 0; layout < 2; layout++) edge_stick(); return 0; }
    if (test == 9) { for (layout = 0; layout < 2; layout++) no_menu_button(); return 0; }
    if (test == 8) { for (layout = 0; layout < 2; layout++) hidden_controls(); return 0; }
    if (test == 7) { for (layout = 0; layout < 2; layout++) motion_handoff(); return 0; }
    if (test >= 4) { for (layout = 0; layout < 2; layout++) input_handoff(test); return 0; }
    for (layout = 0; layout < 2; layout++) for (int pads = 0; pads < 3; pads++) for (int touch = 0; touch < 2; touch++) {
        atomic_store(&g_pads, pads); atomic_store(&g_overlay, touch);
        atomic_store(&g_edit, 0);
        if (test == 1) {
            // A connected or used pad does not override the current input mode.
            atomic_store(&g_set_overlay, 1);
            assert(dm_overlay_visible() == (touch ? 1 : 2)); controls(touch);
        } else if (test == 2) {
            // Off leaves a reachable menu and sends touches elsewhere to the game.
            atomic_store(&g_set_overlay, 0);
            assert(dm_overlay_visible() == 2); controls(0);
            atomic_store(&g_edit, 1); controls(1);
        } else {
            // The actual menu action enables controls even with a used pad present,
            // and persists both choices through the existing settings-save path.
            atomic_store(&g_set_overlay, 0); saves = 0;
            menu_do(OVM_OVERLAY);
            assert(saves == 1 && dm_overlay_visible() == 1); controls(1);
            menu_do(OVM_OVERLAY);
            assert(saves == 2 && dm_overlay_visible() == 2); controls(0);
            profile_fps_target = 60; assert(dm_overlay_rate60()); profile_fps_target = 0;   // no DM_FPS_TARGET: the profile's fps_target
            setenv("DM_FPS_TARGET", "30", 1); menu_do(OVM_RATE); assert(!dm_overlay_rate60() && !g_set_rate);   // Frame rate: only where the profile offers it
            setenv("DM_FPS_CHOICE", "1", 1); menu_do(OVM_RATE); assert(dm_overlay_rate60() && g_set_rate == 60 && !strcmp(getenv("DM_FPS_TARGET"), "60"));
            menu_do(OVM_RATE); assert(!dm_overlay_rate60() && g_set_rate == 30); unsetenv("DM_FPS_CHOICE"); unsetenv("DM_FPS_TARGET"); atomic_store(&g_set_rate, 0);
            menu_do(OVM_DISPLAY); assert(atomic_load(&g_set_display) == OV_FILL); menu_do(OVM_DISPLAY); menu_do(OVM_DISPLAY);   // a press steps Fit, Fill, Stretch and round
            assert(atomic_load(&g_set_display) == OV_FIT);
        }
    }
    return 0;
}
'''
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a_visibility_')
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = Path(cls.tmp.name)
        (tmp / 'android_profile.h').write_text(android_profile.header(None), encoding='utf-8')
        c, cls.exe = tmp / 'visibility.c', tmp / 'visibility'
        c.write_text(harness, encoding='utf-8')
        result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                                 f'-I{tmp}', f'-I{ROOT / "nxnative/dm/android"}',
                                 f'-I{ROOT / "nxnative/dm/host"}', str(c), '-lm', '-o', str(cls.exe)],
                                capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_case(self, case):
        result = subprocess.run([str(self.exe), str(case)], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_keyboard_preserves_assigned_players(self):
        self.run_case(14)

    def test_stick_edges_reach_full_output_with_fixed_sensitivity(self):
        self.run_case(11)

    def test_hidden_controls_are_omitted_in_play_and_selectable_in_editor(self):
        self.run_case(8)

    def test_no_menu_button_gives_its_place_to_the_game_and_back_opens_the_menu(self):
        self.run_case(9)

    def test_visibility_follows_last_input_when_enabled(self):
        self.run_case(1)

    def test_hidden_controls_keep_menu_accessible(self):
        self.run_case(2)

    def test_menu_toggle_with_active_controller(self):
        self.run_case(3)

    def test_touch_restores_controls_with_controller_in_use(self):
        self.run_case(4)

    def test_touch_restores_phone_vibration_without_used_controller(self):
        self.run_case(5)

    def test_show_gamepad_off_keeps_menu_accessible_through_input_handoff(self):
        self.run_case(6)

    def test_idle_controller_motion_leaves_touch_controls_usable(self):
        self.run_case(7)

    def test_each_controller_is_a_player_of_its_own(self):
        self.run_case(10)

    def test_menu_button_autohide_reveals_fades_and_opens(self):
        self.run_case(12)

    def test_exit_game_arms_then_exits_on_the_second_press(self):
        self.run_case(13)


if __name__ == '__main__':
    unittest.main()

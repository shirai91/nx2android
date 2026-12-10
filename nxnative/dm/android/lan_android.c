// Android port: local play over the LAN (the pause menu's Local Play, hle_ldn.c / hle_socket.c). Many Wi-Fi drivers drop broadcast and multicast frames to save power unless an app
// holds a WifiManager.MulticastLock: without it the device never sees the scans of the other players (ldn_mitm broadcasts them to UDP 11452), nor the game's own broadcasts.
// The locks are made when Local Play is first turned on (front_android.c), through JNI on a thread of its own, with the Wi-Fi lock that turns power save off. Both are
// held only while Local Play is on: turning it off releases them (dm_lan_android_hold), and the Multiplayer tab's Wi-Fi power save switch releases the Wi-Fi lock and
// takes it again while the game runs (dm_lan_android_power_save). The Wi-Fi lock is also released while the app is in the background and taken again when it returns
// (dm_lan_android_background): Android 9 and older keep a high-performance lock held in the background. The system drops them when the process ends.
#include "dm.h"
#include <jni.h>
#include <android/native_activity.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

static JavaVM *g_vm; static jobject g_actobj;
static pthread_mutex_t g_wl_mu = PTHREAD_MUTEX_INITIALIZER;   // the locks and their calls
static jobject g_wl, g_ml; static jmethodID g_wl_acq, g_wl_rel, g_ml_acq, g_ml_rel; static int g_wl_on, g_ml_on;   // the Wi-Fi and multicast locks, and whether each is held
static _Atomic int g_ps, g_ps_ready, g_lp, g_bg;   // g_ps: the switch (1: power save on, the Wi-Fi lock released); g_lp: Local Play on; g_bg: the app in the background
static void lock_set(JNIEnv *E, jobject l, jmethodID acq, jmethodID rel, int *on, int want, const char *what) {
    if (!l || !rel || *on == want) return;
    (*E)->CallVoidMethod(E, l, want ? acq : rel);
    if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [lan] the %s lock could not be %s", what, want ? "taken" : "released"); return; }
    *on = want; LOG("[lan] the %s lock %s", what, want ? "held" : "released");
}
// Takes or releases each lock as Local Play and the switch are (locks that are not counted: a second acquire or release does nothing). The caller is attached to the VM
static void locks_apply(JNIEnv *E) {
    pthread_mutex_lock(&g_wl_mu);
    int lp = atomic_load(&g_lp), ps = atomic_load(&g_ps), bg = atomic_load(&g_bg);
    lock_set(E, g_ml, g_ml_acq, g_ml_rel, &g_ml_on, lp, "Wi-Fi multicast");
    lock_set(E, g_wl, g_wl_acq, g_wl_rel, &g_wl_on, lp && !ps && !bg, "Wi-Fi power save");
    pthread_mutex_unlock(&g_wl_mu);
}
static void *lan_thread(void *a) {
    (void)a; JNIEnv *E;
    if ((*g_vm)->AttachCurrentThread(g_vm, &E, NULL) != JNI_OK) { LOG("[RED] [lan] cannot attach to the Java VM"); return NULL; }
    jclass cCtx = (*E)->FindClass(E, "android/content/Context"), cWifi = (*E)->FindClass(E, "android/net/wifi/WifiManager");
    jclass cLock = (*E)->FindClass(E, "android/net/wifi/WifiManager$MulticastLock");
    if ((*E)->ExceptionCheck(E) || !cCtx || !cWifi || !cLock) { (*E)->ExceptionClear(E); LOG("[RED] [lan] WifiManager classes missing"); goto out; }
    jmethodID mApp = (*E)->GetMethodID(E, cCtx, "getApplicationContext", "()Landroid/content/Context;");
    jmethodID mSvc = (*E)->GetMethodID(E, cCtx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jmethodID mMake = (*E)->GetMethodID(E, cWifi, "createMulticastLock", "(Ljava/lang/String;)Landroid/net/wifi/WifiManager$MulticastLock;");
    jmethodID mRef = (*E)->GetMethodID(E, cLock, "setReferenceCounted", "(Z)V"), mAcq = (*E)->GetMethodID(E, cLock, "acquire", "()V");
    jmethodID mRel = (*E)->GetMethodID(E, cLock, "release", "()V");
    if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [lan] WifiManager methods missing"); goto out; }
    jobject app = (*E)->CallObjectMethod(E, g_actobj, mApp);
    jstring name = (*E)->NewStringUTF(E, "wifi");
    jobject wifi = app ? (*E)->CallObjectMethod(E, app, mSvc, name) : NULL;
    if ((*E)->ExceptionCheck(E) || !wifi) { (*E)->ExceptionClear(E); LOG("[RED] [lan] no WifiManager: broadcasts from other players may not arrive"); goto out; }
    jstring tag = (*E)->NewStringUTF(E, "nx2android local play");
    jobject lock = (*E)->CallObjectMethod(E, wifi, mMake, tag);
    if (!(*E)->ExceptionCheck(E) && lock) { (*E)->CallVoidMethod(E, lock, mRef, JNI_FALSE); (*E)->CallVoidMethod(E, lock, mAcq); }
    if ((*E)->ExceptionCheck(E) || !lock) { (*E)->ExceptionClear(E); LOG("[RED] [lan] the multicast lock was refused: broadcasts from other players may not arrive"); goto out; }
    jobject mkeep = (*E)->NewGlobalRef(E, lock);   // kept for the life of the process
    LOG("[lan] Wi-Fi multicast lock held: broadcasts from other players arrive");
    pthread_mutex_lock(&g_wl_mu); g_ml = mkeep; g_ml_acq = mAcq; g_ml_rel = mRel; g_ml_on = 1; pthread_mutex_unlock(&g_wl_mu);
    // Wi-Fi power save holds incoming frames until the next beacon wake-up, so a packet from the other player can wait 100 ms or more and the game stops on it (short freezes
    // while moving in a fight, Super Smash Bros. Ultimate). A low-latency Wi-Fi lock (Android 10+, mode 4) turns power save off while the app is in front; older systems take
    // the high-performance lock (mode 3). Needs WAKE_LOCK (a normal permission, mkapk.py)
    jclass cWl = (*E)->FindClass(E, "android/net/wifi/WifiManager$WifiLock");
    jmethodID mWl = (*E)->GetMethodID(E, cWifi, "createWifiLock", "(ILjava/lang/String;)Landroid/net/wifi/WifiManager$WifiLock;");
    jmethodID mWlRef = cWl ? (*E)->GetMethodID(E, cWl, "setReferenceCounted", "(Z)V") : NULL, mWlAcq = cWl ? (*E)->GetMethodID(E, cWl, "acquire", "()V") : NULL;
    if ((*E)->ExceptionCheck(E) || !mWl || !mWlRef || !mWlAcq) { (*E)->ExceptionClear(E); LOG("[RED] [lan] WifiLock methods missing: Wi-Fi power save stays on"); goto out; }
    for (int mode = 4; mode >= 3; mode--) {
        jobject wl = (*E)->CallObjectMethod(E, wifi, mWl, mode, tag);
        if (!(*E)->ExceptionCheck(E) && wl) { (*E)->CallVoidMethod(E, wl, mWlRef, JNI_FALSE); (*E)->CallVoidMethod(E, wl, mWlAcq); }
        if ((*E)->ExceptionCheck(E) || !wl) { (*E)->ExceptionClear(E); continue; }
        jmethodID mWlRel = (*E)->GetMethodID(E, cWl, "release", "()V");
        if ((*E)->ExceptionCheck(E) || !mWlRel) { (*E)->ExceptionClear(E); mWlRel = NULL; }
        jobject keep = (*E)->NewGlobalRef(E, wl);   // kept for the life of the process
        LOG("[lan] Wi-Fi %s lock held: power save off while playing", mode == 4 ? "low-latency" : "high-performance");
        if (keep && mWlRel) { pthread_mutex_lock(&g_wl_mu); g_wl = keep; g_wl_acq = mWlAcq; g_wl_rel = mWlRel; g_wl_on = 1; pthread_mutex_unlock(&g_wl_mu); }
        else LOG("[RED] [lan] WifiLock.release missing: the Wi-Fi power save switch does nothing");
        goto out;
    }
    LOG("[RED] [lan] the Wi-Fi lock was refused: Wi-Fi power save stays on, packets from other players may arrive late");
out:
    locks_apply(E);   // the switch or Local Play may have changed before the locks were there
    (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}
void dm_lan_android_start(ANativeActivity *act) {
    static _Atomic int started; int dm_lan_on(void);   // hle_ldn.c: DM_LAN=0 turns local play off
    if (!act || !dm_lan_on() || atomic_exchange(&started, 1)) return;
    g_vm = act->vm; g_actobj = act->clazz; atomic_store(&g_lp, 1); atomic_store(&g_ps_ready, 1);
    pthread_t t; if (!pthread_create(&t, NULL, lan_thread, NULL)) pthread_detach(t);
}
static void *ps_thread(void *a) {
    (void)a; JNIEnv *E;
    if ((*g_vm)->AttachCurrentThread(g_vm, &E, NULL) != JNI_OK) { LOG("[RED] [lan] cannot attach to the Java VM"); return NULL; }
    locks_apply(E); (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}
// The Multiplayer tab's Wi-Fi power save switch (front_android.c, settings.txt lan_ps=), at any time: before Local Play first goes on it only sets what the Wi-Fi
// lock does once taken; after, a thread of its own releases the lock (power save on) or takes it again (off)
void dm_lan_android_power_save(int on) {
    atomic_store(&g_ps, on != 0);
    if (!atomic_load(&g_ps_ready)) return;
    pthread_t t; if (!pthread_create(&t, NULL, ps_thread, NULL)) pthread_detach(t);
}
// Local Play turned on or off (front_android.c), after dm_lan_android_start made the locks: off releases both locks, so the Wi-Fi radio saves power again; on takes
// them again (the Wi-Fi lock only with power save off)
void dm_lan_android_hold(int held) {
    atomic_store(&g_lp, !held);
    if (!atomic_load(&g_ps_ready)) return;
    pthread_t t; if (!pthread_create(&t, NULL, ps_thread, NULL)) pthread_detach(t);
}
// The app went to the background (onPause) or came back (onResume), front_android.c: the Wi-Fi lock is released in the background and taken again in front (with Local Play
// on and power save off). The multicast lock stays as Local Play is
void dm_lan_android_background(int bg) {
    if (atomic_exchange(&g_bg, bg != 0) == (bg != 0) || !atomic_load(&g_ps_ready)) return;
    pthread_t t; if (!pthread_create(&t, NULL, ps_thread, NULL)) pthread_detach(t);
}

// Android port: local play over the LAN (the pause menu's Local Play, hle_ldn.c / hle_socket.c). Many Wi-Fi drivers drop broadcast and multicast frames to save power unless an app
// holds a WifiManager.MulticastLock: without it the device never sees the scans of the other players (ldn_mitm broadcasts them to UDP 11452), nor the game's own broadcasts.
// The lock is taken once, when Local Play is first turned on (front_android.c), through JNI on a thread of its own, and kept while the app runs (the system drops it
// when the process ends). The Wi-Fi lock that turns power save off is taken with it and kept, but the Multiplayer tab's Wi-Fi power save switch releases it and
// takes it again while the game runs (dm_lan_android_power_save).
#include "dm.h"
#include <jni.h>
#include <android/native_activity.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

static JavaVM *g_vm; static jobject g_actobj;
static pthread_mutex_t g_wl_mu = PTHREAD_MUTEX_INITIALIZER;   // the Wi-Fi lock and its calls
static jobject g_wl; static jmethodID g_wl_acq, g_wl_rel; static _Atomic int g_ps, g_ps_ready;   // g_ps: the switch (1: power save on, the lock released)
// Takes or releases the Wi-Fi lock as the switch is (a lock that is not counted: a second acquire or release does nothing). The caller is attached to the VM
static void wl_apply(JNIEnv *E) {
    pthread_mutex_lock(&g_wl_mu);
    if (g_wl) {
        int ps = atomic_load(&g_ps); (*E)->CallVoidMethod(E, g_wl, ps ? g_wl_rel : g_wl_acq);
        if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [lan] the Wi-Fi lock could not be %s", ps ? "released" : "taken"); }
        else LOG("[lan] Wi-Fi power save %s", ps ? "on: the Wi-Fi lock released" : "off: the Wi-Fi lock held");
    }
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
    if ((*E)->ExceptionCheck(E)) { (*E)->ExceptionClear(E); LOG("[RED] [lan] WifiManager methods missing"); goto out; }
    jobject app = (*E)->CallObjectMethod(E, g_actobj, mApp);
    jstring name = (*E)->NewStringUTF(E, "wifi");
    jobject wifi = app ? (*E)->CallObjectMethod(E, app, mSvc, name) : NULL;
    if ((*E)->ExceptionCheck(E) || !wifi) { (*E)->ExceptionClear(E); LOG("[RED] [lan] no WifiManager: broadcasts from other players may not arrive"); goto out; }
    jstring tag = (*E)->NewStringUTF(E, "nx2android local play");
    jobject lock = (*E)->CallObjectMethod(E, wifi, mMake, tag);
    if (!(*E)->ExceptionCheck(E) && lock) { (*E)->CallVoidMethod(E, lock, mRef, JNI_FALSE); (*E)->CallVoidMethod(E, lock, mAcq); }
    if ((*E)->ExceptionCheck(E) || !lock) { (*E)->ExceptionClear(E); LOG("[RED] [lan] the multicast lock was refused: broadcasts from other players may not arrive"); goto out; }
    (*E)->NewGlobalRef(E, lock);   // kept for the life of the process
    LOG("[lan] Wi-Fi multicast lock held: broadcasts from other players arrive");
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
        if (keep && mWlRel) {   // the switch may have turned power save on before the lock was there
            pthread_mutex_lock(&g_wl_mu); g_wl = keep; g_wl_acq = mWlAcq; g_wl_rel = mWlRel; pthread_mutex_unlock(&g_wl_mu);
            if (atomic_load(&g_ps)) wl_apply(E);
        } else LOG("[RED] [lan] WifiLock.release missing: the Wi-Fi power save switch does nothing");
        goto out;
    }
    LOG("[RED] [lan] the Wi-Fi lock was refused: Wi-Fi power save stays on, packets from other players may arrive late");
out:
    (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}
void dm_lan_android_start(ANativeActivity *act) {
    static _Atomic int started; int dm_lan_on(void);   // hle_ldn.c: DM_LAN=0 turns local play off
    if (!act || !dm_lan_on() || atomic_exchange(&started, 1)) return;
    g_vm = act->vm; g_actobj = act->clazz; atomic_store(&g_ps_ready, 1);
    pthread_t t; if (!pthread_create(&t, NULL, lan_thread, NULL)) pthread_detach(t);
}
static void *ps_thread(void *a) {
    (void)a; JNIEnv *E;
    if ((*g_vm)->AttachCurrentThread(g_vm, &E, NULL) != JNI_OK) { LOG("[RED] [lan] cannot attach to the Java VM"); return NULL; }
    wl_apply(E); (*g_vm)->DetachCurrentThread(g_vm);
    return NULL;
}
// The Multiplayer tab's Wi-Fi power save switch (front_android.c, settings.txt lan_ps=), at any time: before Local Play first goes on it only sets what the Wi-Fi
// lock does once taken; after, a thread of its own releases the lock (power save on) or takes it again (off)
void dm_lan_android_power_save(int on) {
    atomic_store(&g_ps, on != 0);
    if (!atomic_load(&g_ps_ready)) return;
    pthread_t t; if (!pthread_create(&t, NULL, ps_thread, NULL)) pthread_detach(t);
}

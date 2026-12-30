// Android port: the file picker for the save manager (save_picker_android.h). The class comes from this library (save_picker_dex.h, which build.py makes of
// save_picker.dex), loaded once with InMemoryDexClassLoader: the ordinary APK has no Java code, and an activity's result reaches Java code only
#include "save_picker_android.h"
#include "dm.h"
#include "save_picker_dex.h"
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static jclass g_class; static jmethodID g_open, g_pull, g_push, g_release;

static int threw(JNIEnv *e) { if (!(*e)->ExceptionCheck(e)) return 0; (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); return 1; }
static JNIEXPORT void JNICALL picked(JNIEnv *e, jclass c, jint what, jint status, jbyteArray text) {
    (void)c; char s[1024]; jsize n = (*e)->GetArrayLength(e, text); if (n > (jsize)sizeof s - 1) n = sizeof s - 1;
    (*e)->GetByteArrayRegion(e, text, 0, n, (jbyte *)s); s[n] = 0;
    dm_save_picked(what, status, s);
}
static int load(JNIEnv *e, jobject activity) {
    if (g_class) return 0;
    jobject buf = (*e)->NewDirectByteBuffer(e, (void *)save_picker_dex, sizeof save_picker_dex);
    jclass ac = (*e)->GetObjectClass(e, activity), cc = (*e)->FindClass(e, "java/lang/Class"), lc = (*e)->FindClass(e, "dalvik/system/InMemoryDexClassLoader");
    if (threw(e) || !buf || !ac || !cc || !lc) return -1;
    jmethodID gl = (*e)->GetMethodID(e, cc, "getClassLoader", "()Ljava/lang/ClassLoader;"), mk = (*e)->GetMethodID(e, lc, "<init>", "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V"),
              find = (*e)->GetMethodID(e, lc, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    if (threw(e) || !gl || !mk || !find) return -1;
    jobject parent = (*e)->CallObjectMethod(e, ac, gl); if (threw(e)) return -1;   // null for a code-less app: NativeActivity is the system's own class
    jobject loader = (*e)->NewObject(e, lc, mk, buf, parent); if (threw(e) || !loader) return -1;
    jstring name = (*e)->NewStringUTF(e, "org.nx2a.SavePicker"); jclass k = name ? (*e)->CallObjectMethod(e, loader, find, name) : NULL; if (threw(e) || !k) return -1;
    static const JNINativeMethod nm = {"picked", "(II[B)V", (void *)picked};
    if ((*e)->RegisterNatives(e, k, &nm, 1) || threw(e)) return -1;
    g_open = (*e)->GetStaticMethodID(e, k, "open", "(Landroid/app/Activity;I[B[B)V"); if (threw(e) || !g_open) return -1;
    g_pull = (*e)->GetStaticMethodID(e, k, "pull", "(Landroid/app/Activity;[B[B[B)I"); if (threw(e) || !g_pull) return -1;
    g_push = (*e)->GetStaticMethodID(e, k, "push", "(Landroid/app/Activity;[B[B[B)I"); if (threw(e) || !g_push) return -1;
    g_release = (*e)->GetStaticMethodID(e, k, "release", "(Landroid/app/Activity;[B)V"); if (threw(e) || !g_release) return -1;
    g_class = (*e)->NewGlobalRef(e, k); return g_class ? 0 : -1;
}
static jbyteArray bytes(JNIEnv *e, const char *s) { jsize n = (jsize)strlen(s); jbyteArray a = (*e)->NewByteArray(e, n); if (a) (*e)->SetByteArrayRegion(e, a, 0, n, (const jbyte *)s); return a; }

static const char *k_id(void) { static char s[24]; snprintf(s, sizeof s, "%016llX", (unsigned long long)DM_GAME_PROGRAM_ID); return s; }   // the name of this game's folder in a sync folder
typedef struct { ANativeActivity *act; int what, r; const char *path, *name, *tree; } pick;   // what: DM_PICK_*, or a sync folder's TREE_*
enum { TREE_PULL = 16, TREE_PUSH, TREE_RELEASE };
static void *pick_run(void *a) {
    pick *p = a; JNIEnv *e = NULL; p->r = -1;
    if ((*p->act->vm)->AttachCurrentThread(p->act->vm, &e, NULL) != JNI_OK) return NULL;
    if (!(*e)->PushLocalFrame(e, 24)) {
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;   // for the class alone: a sync folder that does not answer must not hold the file picker
        pthread_mutex_lock(&mu); int bad = load(e, p->act->clazz); pthread_mutex_unlock(&mu);
        if (!bad) {
            jbyteArray f = bytes(e, p->path), n = bytes(e, p->name), t = bytes(e, p->tree), s = bytes(e, k_id());
            if (threw(e) || !f || !n || !t || !s) ;
            else if (p->what == TREE_PULL) { p->r = (*e)->CallStaticIntMethod(e, g_class, g_pull, p->act->clazz, t, s, f); if (threw(e)) p->r = -1; }
            else if (p->what == TREE_PUSH) { p->r = (*e)->CallStaticIntMethod(e, g_class, g_push, p->act->clazz, t, s, f); if (threw(e)) p->r = -1; }
            else if (p->what == TREE_RELEASE) { (*e)->CallStaticVoidMethod(e, g_class, g_release, p->act->clazz, t); p->r = threw(e) ? -1 : 0; }
            else { (*e)->CallStaticVoidMethod(e, g_class, g_open, p->act->clazz, (jint)p->what, f, p->what == DM_PICK_FOLDER ? s : n); p->r = threw(e) ? -1 : 0; }
        }
        (*e)->PopLocalFrame(e, NULL);
    } else threw(e);
    (*p->act->vm)->DetachCurrentThread(p->act->vm);
    return NULL;
}
static int call(ANativeActivity *act, int what, const char *path, const char *name, const char *tree) {
    pick p = {act, what, -1, path, name, tree}; pthread_t t;   // on a thread of its own: the caller may be attached already, and must stay so
    if (!pthread_create(&t, NULL, pick_run, &p)) pthread_join(t, NULL);
    return p.r;
}
int dm_save_pick(ANativeActivity *act, int what, const char *path, const char *name) {
    int r = call(act, what, path, name, ""); if (r) LOG("[RED] [saves] the file picker's class could not be loaded or started"); return r;
}
int dm_save_tree_pull(ANativeActivity *act, const char *tree, const char *path) { return call(act, TREE_PULL, path, "", tree); }
int dm_save_tree_push(ANativeActivity *act, const char *tree, const char *path) { return call(act, TREE_PUSH, path, "", tree); }
void dm_save_tree_release(ANativeActivity *act, const char *tree) { call(act, TREE_RELEASE, "", "", tree); }
void dm_app_label(ANativeActivity *act, char *out, int cap) {
    JNIEnv *e = act->env; out[0] = 0;
    if ((*e)->PushLocalFrame(e, 16)) { threw(e); return; }
    jclass c = (*e)->GetObjectClass(e, act->clazz);
    jmethodID gi = (*e)->GetMethodID(e, c, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;"), gp = (*e)->GetMethodID(e, c, "getPackageManager", "()Landroid/content/pm/PackageManager;");
    jobject info = gi && gp ? (*e)->CallObjectMethod(e, act->clazz, gi) : NULL, pm = info && !(*e)->ExceptionCheck(e) ? (*e)->CallObjectMethod(e, act->clazz, gp) : NULL;
    if (pm && !(*e)->ExceptionCheck(e)) {
        jmethodID ll = (*e)->GetMethodID(e, (*e)->GetObjectClass(e, info), "loadLabel", "(Landroid/content/pm/PackageManager;)Ljava/lang/CharSequence;");
        jobject cs = ll ? (*e)->CallObjectMethod(e, info, ll, pm) : NULL;
        jmethodID ts = cs && !(*e)->ExceptionCheck(e) ? (*e)->GetMethodID(e, (*e)->FindClass(e, "java/lang/Object"), "toString", "()Ljava/lang/String;") : NULL;
        jstring s = ts ? (*e)->CallObjectMethod(e, cs, ts) : NULL; const char *u = s && !(*e)->ExceptionCheck(e) ? (*e)->GetStringUTFChars(e, s, NULL) : NULL;
        if (u) { snprintf(out, (size_t)cap, "%s", u); (*e)->ReleaseStringUTFChars(e, s, u); }
    }
    threw(e); (*e)->PopLocalFrame(e, NULL);
}

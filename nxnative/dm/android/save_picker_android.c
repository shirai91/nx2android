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

static jclass g_class; static jmethodID g_open;

static int threw(JNIEnv *e) { if (!(*e)->ExceptionCheck(e)) return 0; (*e)->ExceptionDescribe(e); (*e)->ExceptionClear(e); return 1; }
static JNIEXPORT void JNICALL picked(JNIEnv *e, jclass c, jint what, jint status, jbyteArray text) {
    (void)c; char s[512]; jsize n = (*e)->GetArrayLength(e, text); if (n > (jsize)sizeof s - 1) n = sizeof s - 1;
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
    g_class = (*e)->NewGlobalRef(e, k); return g_class ? 0 : -1;
}
static jbyteArray bytes(JNIEnv *e, const char *s) { jsize n = (jsize)strlen(s); jbyteArray a = (*e)->NewByteArray(e, n); if (a) (*e)->SetByteArrayRegion(e, a, 0, n, (const jbyte *)s); return a; }

typedef struct { ANativeActivity *act; int what, r; const char *path, *name; } pick;
static void *pick_run(void *a) {
    pick *p = a; JNIEnv *e = NULL; p->r = -1;
    if ((*p->act->vm)->AttachCurrentThread(p->act->vm, &e, NULL) != JNI_OK) return NULL;
    if (!(*e)->PushLocalFrame(e, 24)) {
        if (!load(e, p->act->clazz)) {
            jbyteArray f = bytes(e, p->path), n = bytes(e, p->name);
            if (!threw(e) && f && n) { (*e)->CallStaticVoidMethod(e, g_class, g_open, p->act->clazz, (jint)p->what, f, n); p->r = threw(e) ? -1 : 0; }
        }
        (*e)->PopLocalFrame(e, NULL);
    } else threw(e);
    (*p->act->vm)->DetachCurrentThread(p->act->vm);
    return NULL;
}
int dm_save_pick(ANativeActivity *act, int what, const char *path, const char *name) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; pick p = {act, what, -1, path, name}; pthread_t t;
    pthread_mutex_lock(&mu);   // on a thread of its own: the caller may be attached already, and must stay so
    if (!pthread_create(&t, NULL, pick_run, &p)) pthread_join(t, NULL);
    pthread_mutex_unlock(&mu);
    if (p.r) LOG("[RED] [saves] the file picker's class could not be loaded or started");
    return p.r;
}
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

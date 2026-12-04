#include <jni.h>
#include <dlfcn.h>
#include <string.h>
#include <stdio.h>
#include <android/log.h>

#define TAG "NeonSAF"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

typedef jint (*GetVMs_t)(JavaVM**, jsize, jsize*);

static JavaVM* g_vm = nullptr;
static jobject g_loader = nullptr;
static jobject g_safClass = nullptr;

static JNIEnv* getEnv() {
    if (!g_vm) {
        void* h = dlopen("libnativehelper.so", RTLD_NOW);
        if (!h) { LOGE("dlopen nativehelper failed: %s", dlerror()); return nullptr; }
        auto fn = (GetVMs_t)dlsym(h, "JNI_GetCreatedJavaVMs");
        if (!fn) { LOGE("no JNI_GetCreatedJavaVMs"); return nullptr; }
        jsize n = 0;
        if (fn(&g_vm, 1, &n) != 0 || n < 1 || !g_vm) { LOGE("GetCreatedJavaVMs n=%d", n); g_vm = nullptr; return nullptr; }
    }
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) { LOGE("attach failed"); return nullptr; }
    }
    return env;
}

static bool ensureClass(JNIEnv* env, const char* dexPath) {
    if (g_safClass) return true;
    jclass at = env->FindClass("android/app/ActivityThread");
    if (!at) { LOGE("no ActivityThread"); return false; }
    jmethodID curApp = env->GetStaticMethodID(at, "currentApplication", "()Landroid/app/Application;");
    jobject app = env->CallStaticObjectMethod(at, curApp);
    if (!app) { LOGE("no Application"); return false; }
    jclass appCls = env->GetObjectClass(app);
    jmethodID getCl = env->GetMethodID(appCls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject parent = env->CallObjectMethod(app, getCl);

    jclass dexCls = env->FindClass("dalvik/system/DexClassLoader");
    if (!dexCls) { LOGE("no DexClassLoader"); return false; }
    jmethodID ctor = env->GetMethodID(dexCls, "<init>", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V");
    jstring jdex = env->NewStringUTF(dexPath);
    jstring jopt = env->NewStringUTF("/data/local/tmp");
    jobject loader = env->NewObject(dexCls, ctor, jdex, jopt, nullptr, parent);
    if (!loader) { LOGE("DexClassLoader ctor failed"); return false; }
    jmethodID loadClass = env->GetMethodID(env->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring cn = env->NewStringUTF("com.neonau.saf.SafBridge");
    jobject cls = env->CallObjectMethod(loader, loadClass, cn);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); LOGE("loadClass failed"); return false; }
    g_loader = env->NewGlobalRef(loader);
    g_safClass = env->NewGlobalRef(cls);
    LOGI("SafBridge loaded via %s", dexPath);
    return g_safClass != nullptr;
}

extern "C" JNIEXPORT jint JNICALL bpx_saf_start(const char* mode, const char* name, const char* outPath, const char* dexPath) {
    JNIEnv* env = getEnv();
    if (!env) return -1;
    if (!ensureClass(env, dexPath)) return -2;
    jclass at = env->FindClass("android/app/ActivityThread");
    jmethodID curApp = env->GetStaticMethodID(at, "currentApplication", "()Landroid/app/Application;");
    jobject app = env->CallStaticObjectMethod(at, curApp);
    jclass appCls = env->GetObjectClass(app);
    jmethodID getCl = env->GetMethodID(appCls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject cl = env->CallObjectMethod(app, getCl);
    jclass clCls = env->FindClass("java/lang/ClassLoader");
    jmethodID loadClass = env->GetMethodID(clCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jobject upCls = env->CallObjectMethod(cl, loadClass, env->NewStringUTF("com.unity3d.player.UnityPlayer"));
    if (env->ExceptionCheck()) { env->ExceptionClear(); LOGE("no UnityPlayer"); return -3; }
    jfieldID fid = env->GetStaticFieldID((jclass)upCls, "currentActivity", "Landroid/app/Activity;");
    jobject act = env->GetStaticObjectField((jclass)upCls, fid);
    if (!act) { LOGE("no currentActivity"); return -4; }
    jmethodID mid = env->GetStaticMethodID((jclass)g_safClass, "start",
        "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!mid) { LOGE("no start method"); return -5; }
    env->CallStaticVoidMethod((jclass)g_safClass, mid, act, env->NewStringUTF(mode), env->NewStringUTF(name), env->NewStringUTF(outPath));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); return -6; }
    LOGI("started mode=%s out=%s", mode, outPath);
    return 0;
}

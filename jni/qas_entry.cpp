// ============================================================================
//  qas_entry.cpp — JNI entry of Quest Advanced Settings (libquest_as.so).
//
//  The module's Java class (Entry.java) is loaded by the Vector framework into every
//  process in its scope and calls System.loadLibrary("quest_as"), which lands here.
//  Entry then opts the process in to the OpenXR space tools (xrspace.cpp).
// ============================================================================
#define LOG_TAG "QAS-Entry"
#include "hookutil.h"
#include <jni.h>
#include <string.h>
#include <sys/system_properties.h>

extern "C" void xr_enable();
extern "C" int  xr_set(const char* name, float v);
extern "C" int  xr_status(char* out, int cap);
extern "C" void xr_scan();

extern "C" int  xr_poll();

static void native_xr_enable(JNIEnv*, jclass) { xr_enable(); xr_scan(); }
static jint native_xr_poll(JNIEnv*, jclass) { return xr_poll(); }

extern "C" int xr_live(float* head, float* offset);
// {head above the real floor, vertical offset applied here} or null when this process is not
// drawing frames right now.
static jfloatArray native_xr_live(JNIEnv* env, jclass) {
    float v[2];
    if (!xr_live(&v[0], &v[1])) return nullptr;
    jfloatArray a = env->NewFloatArray(2);
    if (a) env->SetFloatArrayRegion(a, 0, 2, v);
    return a;
}

static jboolean native_xr_set(JNIEnv* env, jclass, jstring jname, jfloat v) {
    if (!jname) return JNI_FALSE;
    const char* n = env->GetStringUTFChars(jname, nullptr);
    if (!n) return JNI_FALSE;
    int ok = xr_set(n, v);
    env->ReleaseStringUTFChars(jname, n);
    return ok ? JNI_TRUE : JNI_FALSE;
}

static jstring native_xr_status(JNIEnv* env, jclass) {
    char b[640]; xr_status(b, sizeof b);
    return env->NewStringUTF(b);
}

// Set (value != null) or clear (value == null) one debug.oculus.* runtime property. Meta's
// runtime reads these for every app (render size, refresh rate, foveation, CPU/GPU level…).
// An ordinary app may not set them; the shell process may, so Entry calls this only there.
static jstring native_sys_prop(JNIEnv* env, jclass, jstring jname, jstring jval) {
    if (!jname) return nullptr;
    const char* n = env->GetStringUTFChars(jname, nullptr);
    const char* v = jval ? env->GetStringUTFChars(jval, nullptr) : nullptr;
    char out[PROP_VALUE_MAX + 160];
    if (!n || strncmp(n, "debug.oculus.", 13) != 0) {
        snprintf(out, sizeof out, "ERR only debug.oculus.* properties are handled");
    } else {
        int rc = __system_property_set(n, v ? v : "");
        char cur[PROP_VALUE_MAX] = {0};
        __system_property_get(n, cur);
        if (rc != 0) snprintf(out, sizeof out, "ERR the system refused %s (rc=%d)", n, rc);
        else snprintf(out, sizeof out, "OK %s=%s", n, cur[0] ? cur : "(system default)");
    }
    if (v) env->ReleaseStringUTFChars(jval, v);
    if (n) env->ReleaseStringUTFChars(jname, n);
    return env->NewStringUTF(out);
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK || !env) return JNI_ERR;
    jclass cls = env->FindClass("com/xastroboy/questadvancedsettings/Entry");
    if (!cls) { env->ExceptionClear(); LOGE("Entry class not found — natives not registered"); return JNI_VERSION_1_6; }
    static const JNINativeMethod m[] = {
        { "nativeXrEnable", "()V", (void*)native_xr_enable },
        { "nativeXrSet", "(Ljava/lang/String;F)Z", (void*)native_xr_set },
        { "nativeXrStatus", "()Ljava/lang/String;", (void*)native_xr_status },
        { "nativeSysProp", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", (void*)native_sys_prop },
        { "nativeXrPoll", "()I", (void*)native_xr_poll },
        { "nativeXrLive", "()[F", (void*)native_xr_live },
    };
    if (env->RegisterNatives(cls, m, 6) != JNI_OK) { env->ExceptionClear(); LOGE("RegisterNatives failed — natives unavailable"); }
    return JNI_VERSION_1_6;
}

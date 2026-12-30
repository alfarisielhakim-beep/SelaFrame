#include <android/native_window_jni.h>
#include <jni.h>

#include <memory>
#include <mutex>
#include <string>

#include "calibrator.h"
#include "mirror.h"

namespace {

JavaVM* g_vm = nullptr;
jclass g_class = nullptr;
jmethodID g_reportError = nullptr;
jmethodID g_reportStall = nullptr;
jmethodID g_reportCalibration = nullptr;

// Guards the four below. The render and calibration threads never take it.
std::mutex g_api;
std::unique_ptr<Mirror> g_mirror;
std::unique_ptr<Calibrator> g_calibrator;
std::string g_error;
std::string g_summary = "{}";

thread_local bool t_attached = false;

// The environment of the calling (native) thread, attaching it on first use.
JNIEnv* threadEnv() {
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
        t_attached = true;
    }
    return env;
}

// The reports run on a native thread. The Kotlin side only posts to the main thread.
void reportCalibration(jint id, const LoadResult& result) {
    JNIEnv* env = threadEnv();
    if (env == nullptr) return;
    jstring error = result.error.empty() ? nullptr : env->NewStringUTF(result.error.c_str());
    env->CallStaticVoidMethod(g_class, g_reportCalibration, id, static_cast<jint>(result.iterations),
                              static_cast<jdouble>(result.idleMs), error);
    if (error != nullptr) env->DeleteLocalRef(error);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void reportError(const std::string& message) {
    JNIEnv* env = threadEnv();
    if (env == nullptr) return;
    jstring text = env->NewStringUTF(message.c_str());
    if (text != nullptr) {
        env->CallStaticVoidMethod(g_class, g_reportError, text);
        env->DeleteLocalRef(text);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void reportStall() {
    JNIEnv* env = threadEnv();
    if (env == nullptr) return;
    env->CallStaticVoidMethod(g_class, g_reportStall);
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void detach() {
    if (t_attached) g_vm->DetachCurrentThread();
    t_attached = false;
}

jobject toSurface(JNIEnv* env, ANativeWindow* window) {
    return window == nullptr ? nullptr : ANativeWindow_toSurface(env, window);
}

}  // namespace

extern "C" {

JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass local = env->FindClass("dev/selaframe/NativeEngine");
    if (local == nullptr) return JNI_ERR;
    g_class = static_cast<jclass>(env->NewGlobalRef(local));
    g_reportError = env->GetStaticMethodID(g_class, "reportError", "(Ljava/lang/String;)V");
    if (g_reportError == nullptr) return JNI_ERR;
    g_reportStall = env->GetStaticMethodID(g_class, "reportStall", "()V");
    if (g_reportStall == nullptr) return JNI_ERR;
    g_reportCalibration =
        env->GetStaticMethodID(g_class, "reportCalibration", "(IIDLjava/lang/String;)V");
    return g_reportCalibration == nullptr ? JNI_ERR : JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL Java_dev_selaframe_NativeEngine_nativeCalibrate(JNIEnv*, jobject,
                                                                           jint loadMs, jint id) {
    std::lock_guard lock(g_api);
    g_calibrator.reset();  // the previous one finishes first
    g_calibrator = std::make_unique<Calibrator>(
        loadMs, [id](const LoadResult& result) { reportCalibration(id, result); }, detach);
}

JNIEXPORT void JNICALL Java_dev_selaframe_NativeEngine_nativeCancelCalibration(JNIEnv*, jobject) {
    std::lock_guard lock(g_api);
    g_calibrator.reset();
}

JNIEXPORT jobject JNICALL Java_dev_selaframe_NativeEngine_start(JNIEnv* env, jobject, jint w,
                                                                    jint h, jint loadMs,
                                                                    jint iterations,
                                                                    jdouble idleMs, jint mode,
                                                                    jboolean info, jint lockFps) {
    std::lock_guard lock(g_api);
    g_mirror.reset();
    g_error.clear();
    g_summary = "{}";
    g_mirror = std::make_unique<Mirror>(reportError, reportStall, detach);
    const LoadSettings load{loadMs, static_cast<uint32_t>(iterations), idleMs};
    const Mode chosen = mode == 1 ? Mode::FrameGen : mode == 2 ? Mode::Auto : Mode::Mirror;
    jobject surface = toSurface(env, g_mirror->start(w, h, load, chosen, info == JNI_TRUE, lockFps));
    if (surface == nullptr) {
        g_error = g_mirror->error();
        g_mirror.reset();
    }
    return surface;
}

JNIEXPORT void JNICALL Java_dev_selaframe_NativeEngine_setOverlay(JNIEnv* env, jobject,
                                                                      jobject surface) {
    ANativeWindow* window = surface == nullptr ? nullptr : ANativeWindow_fromSurface(env, surface);
    std::lock_guard lock(g_api);
    if (g_mirror) {
        g_mirror->setOverlay(window);
    } else if (window != nullptr) {
        ANativeWindow_release(window);
    }
}

JNIEXPORT jobject JNICALL Java_dev_selaframe_NativeEngine_resize(JNIEnv* env, jobject, jint w,
                                                                     jint h) {
    std::lock_guard lock(g_api);
    if (!g_mirror) {
        g_error = "The recorder has not been started.";
        return nullptr;
    }
    return toSurface(env, g_mirror->resize(w, h));
}

JNIEXPORT jstring JNICALL Java_dev_selaframe_NativeEngine_lastError(JNIEnv* env, jobject) {
    std::lock_guard lock(g_api);
    return env->NewStringUTF((g_mirror ? g_mirror->error() : g_error).c_str());
}

JNIEXPORT jstring JNICALL Java_dev_selaframe_NativeEngine_summary(JNIEnv* env, jobject) {
    std::lock_guard lock(g_api);
    return env->NewStringUTF((g_mirror ? g_mirror->summary() : g_summary).c_str());
}

JNIEXPORT void JNICALL Java_dev_selaframe_NativeEngine_stop(JNIEnv*, jobject) {
    std::lock_guard lock(g_api);
    if (!g_mirror) return;
    g_summary = g_mirror->summary();
    g_mirror.reset();
}

// No g_api: it has its own instance and device, so it need not hold up a session.
JNIEXPORT jstring JNICALL Java_dev_selaframe_NativeEngine_deviceInfo(JNIEnv* env, jobject) {
    VkContext vk;
    std::string error;
    std::string reason;
    if (!vk.init(error)) {
        LOGE("%s", error.c_str());
        reason = vk.missingExtension.empty() ? "no_vulkan"
                                             : "missing_extension: " + vk.missingExtension;
    } else if (!vk.displayTiming) {
        reason = "no_display_timing";
    }
    const std::string json = deviceJson(reason, vk.gpuName, vk.apiVersion, vk.displayTiming);
    vk.destroy();
    return env->NewStringUTF(json.c_str());
}

}  // extern "C"

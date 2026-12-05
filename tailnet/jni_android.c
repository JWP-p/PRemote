#include <jni.h>
#include <stdint.h>

extern uint64_t premote_tailnet_start(char *config);
extern int premote_tailnet_port(uint64_t handle);
extern int premote_tailnet_status(uint64_t handle, char *dest, int size);
extern void premote_tailnet_stop(uint64_t handle);

JNIEXPORT jlong JNICALL
Java_app_premote_android_DirectConnection_startEmbeddedNative(JNIEnv *env, jclass type, jstring config) {
    if (config == NULL) return 0;
    const char *raw = (*env)->GetStringUTFChars(env, config, NULL);
    if (raw == NULL) return 0;
    uint64_t handle = premote_tailnet_start((char *)raw);
    (*env)->ReleaseStringUTFChars(env, config, raw);
    return (jlong)handle;
}

JNIEXPORT jint JNICALL
Java_app_premote_android_DirectConnection_portNative(JNIEnv *env, jclass type, jlong handle) {
    return (jint)premote_tailnet_port((uint64_t)handle);
}

JNIEXPORT jstring JNICALL
Java_app_premote_android_DirectConnection_statusNative(JNIEnv *env, jclass type, jlong handle) {
    char status[4096];
    if (!premote_tailnet_status((uint64_t)handle, status, sizeof status)) return NULL;
    return (*env)->NewStringUTF(env, status);
}

JNIEXPORT void JNICALL
Java_app_premote_android_DirectConnection_stopNative(JNIEnv *env, jclass type, jlong handle) {
    premote_tailnet_stop((uint64_t)handle);
}

extern int premote_tailnet_adb_start(uint64_t handle, char *authorization);
extern void premote_tailnet_adb_ports(uint64_t handle, int pair, int connect);
extern void premote_tailnet_adb_stop(uint64_t handle);

JNIEXPORT jboolean JNICALL
Java_app_premote_android_DirectConnection_startDebugNative(JNIEnv *env, jclass type, jlong handle, jstring authorization) {
    const char *raw = (*env)->GetStringUTFChars(env, authorization, NULL);
    if (raw == NULL) return JNI_FALSE;
    int started = premote_tailnet_adb_start((uint64_t)handle, (char *)raw);
    (*env)->ReleaseStringUTFChars(env, authorization, raw);
    return started ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_app_premote_android_DirectConnection_setDebugPortsNative(JNIEnv *env, jclass type, jlong handle, jint pair, jint connect) {
    premote_tailnet_adb_ports((uint64_t)handle, pair, connect);
}

JNIEXPORT void JNICALL
Java_app_premote_android_DirectConnection_stopDebugNative(JNIEnv *env, jclass type, jlong handle) {
    premote_tailnet_adb_stop((uint64_t)handle);
}

extern int premote_tailnet_cellular_start(uint64_t handle, char *authorization, int port, char *key);
extern void premote_tailnet_cellular_stop(uint64_t handle);
extern void premote_tailnet_android_network_changed(uint64_t handle, char *interface_name);

JNIEXPORT void JNICALL
Java_app_premote_android_DirectConnection_updateNetworkNative(JNIEnv *env, jclass type, jlong handle, jstring interface_name) {
    const char *name = (*env)->GetStringUTFChars(env, interface_name, NULL);
    if (name == NULL) return;
    premote_tailnet_android_network_changed((uint64_t)handle, (char *)name);
    (*env)->ReleaseStringUTFChars(env, interface_name, name);
}

JNIEXPORT jboolean JNICALL
Java_app_premote_android_DirectConnection_startCellularNative(JNIEnv *env, jclass type, jlong handle,
                                                             jstring authorization, jint port, jstring key) {
    const char *proof = (*env)->GetStringUTFChars(env, authorization, NULL);
    if (proof == NULL) return JNI_FALSE;
    const char *secret = (*env)->GetStringUTFChars(env, key, NULL);
    int started = 0;
    if (secret != NULL) {
        started = premote_tailnet_cellular_start((uint64_t)handle, (char *)proof, port, (char *)secret);
        (*env)->ReleaseStringUTFChars(env, key, secret);
    }
    (*env)->ReleaseStringUTFChars(env, authorization, proof);
    return started ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_app_premote_android_DirectConnection_stopCellularNative(JNIEnv *env, jclass type, jlong handle) {
    premote_tailnet_cellular_stop((uint64_t)handle);
}

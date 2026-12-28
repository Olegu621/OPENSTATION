#include <jni.h>

// Keep JNI table access in the NDK header. Rust borrows the storage only
// for this call and never caches the VM-owned address.
void * __attribute__((visibility("hidden"))) os_saver_buffer(JNIEnv *env, jobject buffer, jlong bytes) {
    if (!buffer || (*env)->GetDirectBufferCapacity(env, buffer) != bytes) return NULL;
    return (*env)->GetDirectBufferAddress(env, buffer);
}

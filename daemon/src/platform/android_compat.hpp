#pragma once

// Minimal no-op shims for Android Bionic <sys/system_properties.h> when compiling
// native Linux aarch64 builds (e.g. Yandex Station Midi / cucumber / Buildroot).
#if !defined(__ANDROID__)
#ifndef PROP_VALUE_MAX
#define PROP_VALUE_MAX 92
#endif
inline int __system_property_get(const char*, char* value) {
    if (value) value[0] = '\0';
    return 0;
}
#endif

# Cross-compilation toolchain for Yandex Station Midi (YNDX-00054 / cucumber)
# Target: Amlogic A5 (quad Cortex-A55, aarch64), Buildroot 2023.11.1, Linux 5.4.180
# Recommended compiler: aarch64-linux-musl-gcc/g++ (or zig c++ -target aarch64-linux-musl)
# for a fully static binary with zero glibc version coupling.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED CMAKE_C_COMPILER)
    find_program(MIDI_C_COMPILER NAMES aarch64-linux-musl-gcc aarch64-linux-gnu-gcc)
    if(MIDI_C_COMPILER)
        set(CMAKE_C_COMPILER "${MIDI_C_COMPILER}")
    elseif(CMAKE_HOST_WIN32 AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/zig-aarch64-musl-cc.cmd")
        set(CMAKE_C_COMPILER "${CMAKE_CURRENT_LIST_DIR}/zig-aarch64-musl-cc.cmd")
    endif()
endif()

if(NOT DEFINED CMAKE_CXX_COMPILER)
    find_program(MIDI_CXX_COMPILER NAMES aarch64-linux-musl-g++ aarch64-linux-gnu-g++)
    if(MIDI_CXX_COMPILER)
        set(CMAKE_CXX_COMPILER "${MIDI_CXX_COMPILER}")
    elseif(CMAKE_HOST_WIN32 AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/zig-aarch64-musl-cxx.cmd")
        set(CMAKE_CXX_COMPILER "${CMAKE_CURRENT_LIST_DIR}/zig-aarch64-musl-cxx.cmd")
    endif()
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Zig's Windows wrappers do not have a neighbouring 'ar'. LLVM's archive
# tools work with Linux ELF objects too. Resolve them before compiler tests,
# otherwise CMake persists CMAKE_AR-NOTFOUND in CMakeCCompiler.cmake.
if(CMAKE_HOST_WIN32 AND CMAKE_C_COMPILER MATCHES "zig-aarch64-musl-cc\\.cmd$")
    set(_llvm_bins "$ENV{ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/windows-x86_64/bin")
    foreach(_sdk IN ITEMS "$ENV{ANDROID_SDK_ROOT}" "$ENV{ANDROID_HOME}" "$ENV{LOCALAPPDATA}/Android/Sdk")
        if(_sdk AND IS_DIRECTORY "${_sdk}/ndk")
            file(GLOB _bins LIST_DIRECTORIES true "${_sdk}/ndk/*/toolchains/llvm/prebuilt/windows-x86_64/bin")
            list(SORT _bins COMPARE NATURAL ORDER DESCENDING)
            list(APPEND _llvm_bins ${_bins})
        endif()
    endforeach()
    find_program(CMAKE_AR NAMES llvm-ar.exe HINTS ${_llvm_bins} NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    find_program(CMAKE_RANLIB NAMES llvm-ranlib.exe HINTS ${_llvm_bins} NO_CMAKE_FIND_ROOT_PATH REQUIRED)
endif()

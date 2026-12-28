option(OPENSTATION_RUST_CORE "Build the Rust station core" ON)
if(NOT OPENSTATION_RUST_CORE)
    return()
endif()

option(OPENSTATION_RUST_WIFI "Parse Wi-Fi scans with the Rust core" ON)
option(OPENSTATION_RUST_VOLUME "Use Rust startup and Android volume policy" ON)
option(OPENSTATION_RUST_RESAMPLER "Use Rust for streaming resampling and live PCM packet encoding" ON)
option(OPENSTATION_RUST_YOUTUBE "Use Rust YouTube ID extraction" ON)
option(OPENSTATION_RUST_PLAYER "Confirm voice playback and select the player UI with Rust" ON)
option(OPENSTATION_RUST_AUDIO_RECOVERY "Use Rust for audio capture recovery and playback timing" ON)
option(OPENSTATION_RUST_WAKE "Use Rust wake phrase, cooldown and echo policies" ON)
option(OPENSTATION_RUST_IOT "Validate Yandex Smart Home pairing and route assistant commands in Rust" ON)
option(OPENSTATION_RUST_DISPLAY "Calibrate Android screen margins with automatic rollback" ON)
option(OPENSTATION_RUST_OTA "Use Rust for OTA versions, storage, release tracks and APK state" ON)
option(OPENSTATION_RUST_DNS "Use Rust for resolver checks, DNS packets and route selection" ON)
option(OPENSTATION_RUST_GEMINI "Decode Gemini Live frames with the Rust core" ON)
if(NOT ANDROID)
    set(OPENSTATION_RUST_DISPLAY OFF)
endif()
if(NOT (OPENSTATION_RUST_WIFI OR OPENSTATION_RUST_VOLUME OR OPENSTATION_RUST_RESAMPLER
        OR OPENSTATION_RUST_YOUTUBE OR OPENSTATION_RUST_PLAYER
        OR OPENSTATION_RUST_AUDIO_RECOVERY OR OPENSTATION_RUST_WAKE OR OPENSTATION_RUST_IOT
        OR OPENSTATION_RUST_DISPLAY OR OPENSTATION_RUST_OTA OR OPENSTATION_RUST_DNS OR OPENSTATION_RUST_GEMINI))
    return()
endif()

set(OPENSTATION_RUST_TARGET "" CACHE STRING "Override the Rust target triple for cross builds")
set(_crate "${CMAKE_CURRENT_SOURCE_DIR}/rust")
set(_cargo_dir "${CMAKE_CURRENT_BINARY_DIR}/cargo")
set(_rust_bins "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
find_program(OPENSTATION_CARGO cargo HINTS ${_rust_bins} NO_CMAKE_FIND_ROOT_PATH REQUIRED)
find_program(OPENSTATION_RUSTC rustc HINTS ${_rust_bins} NO_CMAKE_FIND_ROOT_PATH REQUIRED)

if(ANDROID)
    if(ANDROID_ABI STREQUAL "arm64-v8a")
        set(_triple aarch64-linux-android)
    elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
        set(_triple armv7-linux-androideabi)
    elseif(ANDROID_ABI STREQUAL "x86_64")
        set(_triple x86_64-linux-android)
    else()
        message(FATAL_ERROR "Unsupported Rust Android ABI: ${ANDROID_ABI}")
    endif()
    if(OPENSTATION_RUST_TARGET AND NOT OPENSTATION_RUST_TARGET STREQUAL _triple)
        message(FATAL_ERROR "${ANDROID_ABI} requires OPENSTATION_RUST_TARGET=${_triple}")
    endif()
elseif(OPENSTATION_RUST_TARGET)
    set(_triple "${OPENSTATION_RUST_TARGET}")
elseif(OPENSTATION_PLATFORM_MIDI AND CMAKE_CXX_COMPILER MATCHES "aarch64(-linux)?-musl-")
    set(_triple aarch64-unknown-linux-musl)
elseif(OPENSTATION_PLATFORM_MIDI AND CMAKE_CXX_COMPILER MATCHES "aarch64-linux-gnu-")
    set(_triple aarch64-unknown-linux-gnu)
elseif(CMAKE_CROSSCOMPILING OR OPENSTATION_PLATFORM_MIDI)
    message(FATAL_ERROR "Set OPENSTATION_RUST_TARGET to match the cross compiler and target libc")
else()
    execute_process(COMMAND "${OPENSTATION_RUSTC}" -vV WORKING_DIRECTORY "${_crate}"
        OUTPUT_VARIABLE _version RESULT_VARIABLE _rc)
    if(_rc OR NOT _version MATCHES "host: ([a-zA-Z0-9_.-]+)")
        message(FATAL_ERROR "Cannot determine native Rust target from rustc -vV")
    endif()
    set(_triple "${CMAKE_MATCH_1}")
endif()

execute_process(COMMAND "${OPENSTATION_RUSTC}" --print target-libdir --target "${_triple}"
    WORKING_DIRECTORY "${_crate}" OUTPUT_VARIABLE _libdir OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _rc)
if(_rc OR NOT IS_DIRECTORY "${_libdir}")
    message(FATAL_ERROR "Missing Rust target ${_triple}. Install with rustup target add ${_triple}")
endif()

set(_archive "${_cargo_dir}/${_triple}/release/${CMAKE_STATIC_LIBRARY_PREFIX}openstation_core${CMAKE_STATIC_LIBRARY_SUFFIX}")
# New Rust modules (including nested modules and generated coefficient tables)
# must trigger a relink even when lib.rs itself has not changed.
file(GLOB_RECURSE _core_sources CONFIGURE_DEPENDS "${_crate}/src/*.rs")
message(STATUS "OpenStation Rust core: ${_triple}")
add_custom_command(OUTPUT "${_archive}"
    COMMAND "${CMAKE_COMMAND}" -E env "RUSTC=${OPENSTATION_RUSTC}"
        "${OPENSTATION_CARGO}" build --locked --release
        --target "${_triple}" --target-dir "${_cargo_dir}"
    WORKING_DIRECTORY "${_crate}"
    DEPENDS "${_crate}/Cargo.toml" "${_crate}/Cargo.lock"
            ${_core_sources}
    COMMENT "Building OpenStation Rust core for ${_triple}"
    VERBATIM)
add_custom_target(openstation_core_build DEPENDS "${_archive}")
add_library(openstation_core STATIC IMPORTED)
set_target_properties(openstation_core PROPERTIES IMPORTED_LOCATION "${_archive}")
if(MSVC)
    # Rust's static library uses the Windows synchronization and debug APIs.
    target_link_libraries(openstation_core INTERFACE
        kernel32 ntdll userenv ws2_32 dbghelp synchronization bcrypt)
endif()
add_dependencies(openstation_core openstation_core_build)

# Each switch controls the daemon and the matching existing and comparison
# tests. All translation units in a target must agree on class layouts.
function(openstation_rust_backend switch parity)
    if(NOT ${switch})
        return()
    endif()
    if(OPENSTATION_BUILD_TESTS)
        openstation_add_test(${parity} tests/${parity}.cpp)
    endif()
    foreach(consumer IN ITEMS openstationd ${parity} ${ARGN})
        if(TARGET ${consumer})
            target_compile_definitions(${consumer} PRIVATE ${switch}=1)
            get_target_property(linked ${consumer} OPENSTATION_HAS_CORE)
            if(NOT linked)
                target_link_libraries(${consumer} PRIVATE openstation_core)
                set_property(TARGET ${consumer} PROPERTY OPENSTATION_HAS_CORE TRUE)
            endif()
        endif()
    endforeach()
endfunction()

openstation_rust_backend(OPENSTATION_RUST_WIFI wifi_scan_parity_test agent_runner_test)
openstation_rust_backend(OPENSTATION_RUST_VOLUME startup_volume_parity_test startup_volume_policy_test)
openstation_rust_backend(OPENSTATION_RUST_RESAMPLER resampler_parity_test
    resampler_16_24_test openai_realtime_test chatgpt_oauth_test)
openstation_rust_backend(OPENSTATION_RUST_RESAMPLER realtime_audio_parity_test)
openstation_rust_backend(OPENSTATION_RUST_YOUTUBE youtube_id_parity_test local_commands_test station_weather_test)
openstation_rust_backend(OPENSTATION_RUST_PLAYER player_parity_test agent_action_test)
openstation_rust_backend(OPENSTATION_RUST_AUDIO_RECOVERY audio_recovery_parity_test
    audio_recovery_policy_test playback_gap_policy_test audio_engine_policy_test
    audio_capture_test audio_acoustic_probe)
openstation_rust_backend(OPENSTATION_RUST_WAKE wake_policy_parity_test
    wake_interrupt_policy_test wake_recovery_test wake_word_tokens_test volume_command_test fast_wake_test
    artist_request_test short_music_command_test soundcloud_selection_test pulsar_wake_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE gate_policy_parity_test
    wake_word_policy_test voice_gain_policy_test audio_engine_policy_test audio_capture_test
    audio_acoustic_probe wake_engine_smoke wake_interrupt_engine_probe wake_recovery_engine_probe)
openstation_rust_backend(OPENSTATION_RUST_WAKE voice_command_parity_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE wake_input_parity_test
    wake_word_diagnostics_test wake_speech_probe voice_stop_manager_probe)
openstation_rust_backend(OPENSTATION_RUST_WAKE onset_parity_test
    live_turn_policy_test barge_onset_buffer_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE live_policy_parity_test listening_deadline_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE listening_parity_test recording_parity_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE wyoming_capture_parity_test wyoming_handshake_test)
openstation_rust_backend(OPENSTATION_RUST_IOT yandex_policy_parity_test
    yandex_iot_oauth_test yandex_iot_access_test pc_and_yandex_rules_test)
openstation_rust_backend(OPENSTATION_RUST_DISPLAY display_request_test)
openstation_rust_backend(OPENSTATION_RUST_OTA ota_policy_parity_test
    ota_health_test apk_path_test download_progress_test)
openstation_rust_backend(OPENSTATION_RUST_DNS dns_policy_parity_test smart_dns_test)
openstation_rust_backend(OPENSTATION_RUST_GEMINI gemini_frame_parity_test
    live_event_gemini_parser_test short_music_command_test)
if(TARGET gemini_frame_parity_test)
    target_compile_definitions(gemini_frame_parity_test PRIVATE OPENSTATION_GEMINI_PARITY=1)
    target_sources(gemini_frame_parity_test PRIVATE
        src/assistant/gemini_live_parser.cpp)
endif()

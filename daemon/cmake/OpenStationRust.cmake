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
option(OPENSTATION_RUST_CATALOG "Use Rust for assistant model lists, selection and account cache" ON)
option(OPENSTATION_RUST_MEDIA "Use Rust for Android media dispatch, focus and verification" ON)
option(OPENSTATION_RUST_EQ16 "Run PCM conversion, stereo equalization and dynamics in Rust" ON)
option(OPENSTATION_RUST_HA "Validate Home Assistant service requests in Rust" ON)
option(OPENSTATION_RUST_ZIGBEE "Route Zigbee relays and decode sensor reports with Rust" ON)
option(OPENSTATION_RUST_IOT "Validate Yandex Smart Home pairing and route assistant commands in Rust" ON)
option(OPENSTATION_RUST_DISPLAY "Calibrate Android screen margins with automatic rollback" ON)
option(OPENSTATION_RUST_OTA "Use Rust for OTA versions, storage, release tracks and APK state" ON)
option(OPENSTATION_RUST_PERSONA "Use Rust for profile identity and character controls" ON)
option(OPENSTATION_RUST_FACE "Use Rust for the matrix face catalogue and renderer" ON)
option(OPENSTATION_RUST_DNS "Use Rust for resolver checks, DNS packets and route selection" ON)
option(OPENSTATION_RUST_PLUGIN_HOST "Enable opt-in plugin host v4" ON)
option(OPENSTATION_RUST_SETUP "Coordinate first run, OTA and presentation in Rust" ON)
option(OPENSTATION_RUST_ACCESSIBILITY "Verify Android service binding and stop competing writers" ${ANDROID})
option(OPENSTATION_RUST_WS "Parse Live WebSocket handshakes and close reasons in Rust" ON)
option(OPENSTATION_RUST_GEMINI "Decode Gemini Live frames with the Rust core" ON)
if(NOT ANDROID)
    set(OPENSTATION_RUST_DISPLAY OFF)
endif()
if(NOT (OPENSTATION_RUST_ACCESSIBILITY OR OPENSTATION_RUST_WIFI OR OPENSTATION_RUST_VOLUME OR OPENSTATION_RUST_RESAMPLER
        OR OPENSTATION_RUST_YOUTUBE OR OPENSTATION_RUST_PLAYER
        OR OPENSTATION_RUST_AUDIO_RECOVERY OR OPENSTATION_RUST_WAKE OR OPENSTATION_RUST_CATALOG OR OPENSTATION_RUST_MEDIA OR OPENSTATION_RUST_ZIGBEE OR OPENSTATION_RUST_IOT OR OPENSTATION_RUST_HA
        OR OPENSTATION_RUST_EQ16
        OR OPENSTATION_RUST_DISPLAY OR OPENSTATION_RUST_OTA OR OPENSTATION_RUST_FACE OR OPENSTATION_RUST_DNS OR OPENSTATION_RUST_GEMINI OR OPENSTATION_RUST_WS OR OPENSTATION_RUST_SETUP OR OPENSTATION_RUST_PLUGIN_HOST))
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
        # Match the NDK's actual floating-point register set. A generic ARMv7
        # build (including explicit non-NEON toolchains) remains supported.
        set(_triple armv7-linux-androideabi)
        include(CheckCXXSourceCompiles)
        unset(_openstation_v7_neon CACHE)
        check_cxx_source_compiles("
            #ifndef __ARM_NEON
            #error generic ARMv7
            #endif
            int main() { return 0; }" _openstation_v7_neon)
        if(_openstation_v7_neon)
            set(_neon_target thumbv7neon-linux-androideabi)
            execute_process(COMMAND "${OPENSTATION_RUSTC}" --print target-libdir --target "${_neon_target}"
                WORKING_DIRECTORY "${_crate}" OUTPUT_VARIABLE _neon_dir OUTPUT_STRIP_TRAILING_WHITESPACE
                RESULT_VARIABLE _neon_rc ERROR_QUIET)
            if(NOT _neon_rc AND IS_DIRECTORY "${_neon_dir}")
                set(_triple "${_neon_target}")
            else()
                message(STATUS "Using generic ARMv7. For NEON install rustup target add ${_neon_target}")
            endif()
        endif()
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
file(GLOB_RECURSE _core_sources CONFIGURE_DEPENDS "${_crate}/src/*.rs" "${_crate}/host-sdk/src/*.rs")
message(STATUS "OpenStation Rust core: ${_triple}")
# Give Cargo's native dependencies the same compiler, ABI and archiver
# as the daemon, even when the NDK toolchain is not on PATH.
set(_cargo_tools)
if(ANDROID OR CMAKE_CROSSCOMPILING)
    string(REPLACE "-" "_" _cc_id "${_triple}")
    list(APPEND _cargo_tools "CC_${_cc_id}=${CMAKE_C_COMPILER}" "AR_${_cc_id}=${CMAKE_AR}")
    if(OPENSTATION_PLATFORM_MIDI AND CMAKE_C_COMPILER MATCHES "zig-aarch64-musl-cc[.]cmd$")
        # The Zig wrapper already supplies aarch64-linux-musl. The default
        # Clang spelling aarch64-unknown-linux-musl is not a Zig target.
        list(APPEND _cargo_tools "CRATE_CC_NO_DEFAULTS=1"
            "CFLAGS_${_cc_id}=-O3 -fPIC -ffunction-sections -fdata-sections")
    elseif(ANDROID AND CMAKE_C_COMPILER_TARGET)
        list(APPEND _cargo_tools "CFLAGS_${_cc_id}=--target=${CMAKE_C_COMPILER_TARGET}")
    endif()
endif()
# Legacy Midi OTA requires the external helper to be ELF32. Build both from
# the same source, and embed the aarch64 variant only in the Midi daemon.
set(_wake_features)
if(OPENSTATION_PLATFORM_MIDI AND _triple MATCHES "^aarch64-unknown-linux-")
    set(_wake_src "${_crate}/midi-wake")
    set(_wake_32 "${CMAKE_CURRENT_BINARY_DIR}/midi_alice_wake")
    set(_wake_64 "${CMAKE_CURRENT_BINARY_DIR}/midi_alice_wake_aarch64")
    set(_wake_driver "${CMAKE_CURRENT_BINARY_DIR}/build_midi_wake")
    if(CMAKE_HOST_WIN32)
        string(APPEND _wake_driver ".exe")
    endif()
    if(DEFINED ENV{OPENSTATION_ZIG} AND NOT "$ENV{OPENSTATION_ZIG}" STREQUAL "")
        set(_wake_zig "$ENV{OPENSTATION_ZIG}")
    else()
        find_program(_wake_zig zig HINTS "G:/toolchains/zig-windows-x86_64-0.13.0"
            NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    endif()
    add_custom_command(OUTPUT "${_wake_32}" "${_wake_64}"
        COMMAND "${OPENSTATION_RUSTC}" --edition=2024 build_wake.rs -o "${_wake_driver}"
        COMMAND "${CMAKE_COMMAND}" -E env "OPENSTATION_ZIG=${_wake_zig}"
            "${_wake_driver}" "${OPENSTATION_RUSTC}" "${CMAKE_CURRENT_BINARY_DIR}"
        WORKING_DIRECTORY "${_wake_src}"
        DEPENDS "${_wake_src}/build_wake.rs" "${_wake_src}/main.rs"
            "${_wake_src}/wake.rs" "${_wake_src}/abi.rs"
        COMMENT "Building Rust Midi wake helpers for armhf and aarch64"
        VERBATIM)
    list(APPEND _core_sources "${_wake_32}" "${_wake_64}")
    list(APPEND _cargo_tools "OPENSTATION_MIDI_WAKE64=${_wake_64}")
    set(_wake_features --features midi-wake)
    target_compile_definitions(openstationd PRIVATE OPENSTATION_RUST_MIDI_WAKE=1)
endif()
add_custom_command(OUTPUT "${_archive}"
    COMMAND "${CMAKE_COMMAND}" -E env "RUSTC=${OPENSTATION_RUSTC}" ${_cargo_tools}
        "${OPENSTATION_CARGO}" build --locked --release ${_wake_features}
        --target "${_triple}" --target-dir "${_cargo_dir}"
    WORKING_DIRECTORY "${_crate}"
    DEPENDS "${_crate}/Cargo.toml" "${_crate}/Cargo.lock" "${_crate}/host-sdk/Cargo.toml"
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
    if(OPENSTATION_BUILD_TESTS AND NOT "${parity}" STREQUAL "")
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

openstation_rust_backend(OPENSTATION_RUST_ZIGBEE "" zigbee_battery_test)
openstation_rust_backend(OPENSTATION_RUST_ACCESSIBILITY "")
openstation_rust_backend(OPENSTATION_RUST_ZIGBEE "" zigbee_button_test zigbee_color_test zigbee_worker_test zigbee_protocol_test zigbee_mqtt_test)
openstation_rust_backend(OPENSTATION_RUST_CATALOG "" chatgpt_oauth_test openai_realtime_test
    assistant_personality_config_test yandex_iot_access_test stability_test tuya_runtime_test
    connect_test native_vqe_config_test station_weather_test local_commands_test pulsar_config_test)
openstation_rust_backend(OPENSTATION_RUST_MEDIA "" music_router_test spotify_live_state_test stereo_capture_test
    spotify_voice_search_test spotify_track_match_test spotify_runtime_patch_test)
openstation_rust_backend(OPENSTATION_RUST_WIFI wifi_scan_parity_test agent_runner_test)
openstation_rust_backend(OPENSTATION_RUST_VOLUME startup_volume_parity_test startup_volume_policy_test)
openstation_rust_backend(OPENSTATION_RUST_RESAMPLER resampler_parity_test
    resampler_16_24_test openai_realtime_test chatgpt_oauth_test)
openstation_rust_backend(OPENSTATION_RUST_RESAMPLER realtime_audio_parity_test)
openstation_rust_backend(OPENSTATION_RUST_YOUTUBE youtube_id_parity_test local_commands_test station_weather_test)
openstation_rust_backend(OPENSTATION_RUST_PLAYER player_parity_test agent_action_test
    music_router_test music_reply_policy_test music_speech_gate_test music_account_test artist_request_test
    golden_setup short_music_command_test)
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
openstation_rust_backend(OPENSTATION_RUST_WAKE bluetooth_voice_parity_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE spoken_command_parity_test
    quick_media_commands_test local_commands_test deepseek_voice_test smart_home_test pc_and_yandex_rules_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE wake_input_parity_test
    wake_word_diagnostics_test wake_speech_probe voice_stop_manager_probe)
openstation_rust_backend(OPENSTATION_RUST_WAKE onset_parity_test
    live_turn_policy_test barge_onset_buffer_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE live_policy_parity_test listening_deadline_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE listening_parity_test recording_parity_test)
openstation_rust_backend(OPENSTATION_RUST_WAKE wyoming_capture_parity_test wyoming_handshake_test
    framebuffer_scroll_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 studio_parity_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 pcm_parity_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 limiter_parity_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 compressor_parity_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 dsp_delivery_parity_test dsp_plugin_test)
openstation_rust_backend(OPENSTATION_RUST_EQ16 eq16_parity_test
    pro_dynamics_f64_test audio_engine_policy_test audio_capture_test audio_acoustic_probe)
openstation_rust_backend(OPENSTATION_RUST_HA ha_service_parity_test ha_client_test)
openstation_rust_backend(OPENSTATION_RUST_IOT yandex_policy_parity_test
    yandex_iot_oauth_test yandex_iot_access_test pc_and_yandex_rules_test)
openstation_rust_backend(OPENSTATION_RUST_DISPLAY display_request_test)
openstation_rust_backend(OPENSTATION_RUST_OTA ota_policy_parity_test
    ota_health_test apk_path_test download_progress_test)
openstation_rust_backend(OPENSTATION_RUST_PERSONA "" live_personas_test persona_settings_test
    plugins_integration_test)
openstation_rust_backend(OPENSTATION_RUST_FACE "" face_styles_test framebuffer_scroll_test
    live_personas_test plugin_manager_test plugin_install_regression_test plugin_host_test
    plugins_integration_test dsp_plugin_test assistant_personality_config_test)
openstation_rust_backend(OPENSTATION_RUST_DNS dns_policy_parity_test smart_dns_test bounded_resolver_test
    navidrome_openclaw_test mqtt_bridge_test internet_radio_test agent_runner_test chatgpt_oauth_test
    plugin_manager_test plugin_install_regression_test plugin_host_test plugins_integration_test
    dsp_plugin_test spotify_live_state_test spotify_voice_search_test)
openstation_rust_backend(OPENSTATION_RUST_GEMINI gemini_resume_parity_test persona_settings_test)
openstation_rust_backend(OPENSTATION_RUST_GEMINI gemini_diagnostics_parity_test)
openstation_rust_backend(OPENSTATION_RUST_WS ws_handshake_parity_test)
openstation_rust_backend(OPENSTATION_RUST_SETUP "")
openstation_rust_backend(OPENSTATION_RUST_PLUGIN_HOST "" plugin_manager_test plugin_install_regression_test
    plugin_host_test plugins_integration_test dsp_plugin_test)
openstation_rust_backend(OPENSTATION_RUST_GEMINI gemini_frame_parity_test
    live_event_gemini_parser_test short_music_command_test)
if(TARGET gemini_frame_parity_test)
    target_compile_definitions(gemini_frame_parity_test PRIVATE OPENSTATION_GEMINI_PARITY=1)
    target_sources(gemini_frame_parity_test PRIVATE
        src/assistant/gemini_live_parser.cpp)
endif()

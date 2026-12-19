cmake_minimum_required(VERSION 3.25)
project(lattice_hyperdriver_client LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3 REQUIRED)
pkg_check_modules(SSL REQUIRED IMPORTED_TARGET openssl>=3.5)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(HD_LINUX ON)
  pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
  pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
  pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)  # sd-bus, for the desktop portal
  pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)
elseif(APPLE)
  set(HD_MAC ON)
  enable_language(OBJCXX)
  # "-": ad hoc (permissions may need granting again after a rebuild); a stable identity keeps them
  set(HD_CODESIGN_IDENTITY "-" CACHE STRING "codesign identity for the app bundle")
  # a keychain of its own for that identity (it must be on the user's keychain search list), unlocked with the
  # password in this file before signing: builds over ssh cannot use the login keychain, which stays locked there
  set(HD_CODESIGN_KEYCHAIN "" CACHE FILEPATH "keychain holding HD_CODESIGN_IDENTITY (optional)")
  set(HD_CODESIGN_KEYCHAIN_PASSWORD_FILE "" CACHE FILEPATH "file with that keychain's password (optional)")
else()
  message(FATAL_ERROR "Hyperdriver client: Linux or macOS")
endif()

if(HD_LINUX)
  # Wayland protocol glue (ext-image-copy-capture-v1 and its source protocol)
  set(GEN ${CMAKE_BINARY_DIR}/protocols)
  file(MAKE_DIRECTORY ${GEN})
  set(PROTO_SRCS)
  foreach(p ext-foreign-toplevel-list-v1 ext-image-capture-source-v1 ext-image-copy-capture-v1
            wlr-foreign-toplevel-management-unstable-v1)
    set(xml ${CMAKE_SOURCE_DIR}/protocols/${p}.xml)
    add_custom_command(OUTPUT ${GEN}/${p}-client-protocol.h ${GEN}/${p}-protocol.c
      COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${GEN}/${p}-client-protocol.h
      COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${GEN}/${p}-protocol.c
      DEPENDS ${xml})
    list(APPEND PROTO_SRCS ${GEN}/${p}-protocol.c ${GEN}/${p}-client-protocol.h)
  endforeach()
  enable_language(C)
endif()

# portable: transport, session, safety policy, recorder, encoder, audio files
add_library(hd_core STATIC
  src/net/quic.cpp
  src/session/action_policy.cpp
  src/session/recorder.cpp
  src/media/frame_encoder.cpp
  src/session/client_session.cpp
  src/session/frame_history.cpp
  src/audio/audio_source.cpp
  src/audio/mic_level.cpp
  src/audio/voice_gate.cpp)
target_include_directories(hd_core PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(hd_core PUBLIC PkgConfig::SSL PkgConfig::TURBOJPEG nlohmann_json::nlohmann_json Threads::Threads)
# platform back ends (ADR 0001 D12): Linux here; macOS per docs/mac-client.md
if(HD_LINUX)
  target_sources(hd_core PRIVATE
    src/capture/wayland_capture.cpp
    src/capture/focus_watcher_wayland.cpp
    src/capture/portal_capture.cpp
    src/session/setup_check_linux.cpp
    src/session/environment_linux.cpp
    src/input/input_sink_linux.cpp
    src/input/input_monitor_linux.cpp
    src/input/focused_field_linux.cpp
    src/audio/audio_pipewire.cpp
    src/audio/mic_volume_linux.cpp
    ${PROTO_SRCS})
  target_include_directories(hd_core PUBLIC ${GEN})
  target_link_libraries(hd_core PUBLIC PkgConfig::WAYLAND PkgConfig::PIPEWIRE PkgConfig::SYSTEMD)
endif()
if(HD_MAC)
  set(HD_MAC_SRCS src/capture/screen_source_mac.mm src/session/environment_mac.mm src/session/setup_check_mac.mm
                  src/input/input_sink_mac.mm src/input/input_monitor_mac.mm src/input/focused_field_mac.mm src/audio/audio_mac.mm
                  src/audio/mic_volume_mac.mm src/capture/focus_watcher_mac.mm)
  target_sources(hd_core PRIVATE ${HD_MAC_SRCS})
  set_source_files_properties(${HD_MAC_SRCS} PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(hd_core PUBLIC "-framework Foundation" "-framework AppKit" "-framework ApplicationServices"
                                       "-framework AVFoundation" "-framework Carbon" "-framework CoreGraphics" "-framework CoreMedia"
                                       "-framework CoreVideo" "-framework CoreAudio" "-framework ScreenCaptureKit")
endif()
target_compile_options(hd_core PRIVATE -O3 -Wall)

# the client and its tools (macOS back ends: docs/mac-client.md)
set(HD_CLIENT ON)

add_executable(policy_check tools/policy_check.cpp)
target_link_libraries(policy_check PRIVATE hd_core)
add_executable(frame_history_check tools/frame_history_check.cpp)
target_link_libraries(frame_history_check PRIVATE hd_core)
add_executable(mic_level_check tools/mic_level_check.cpp)
target_link_libraries(mic_level_check PRIVATE hd_core)
add_executable(voice_gate_check tools/voice_gate_check.cpp)
target_link_libraries(voice_gate_check PRIVATE hd_core)
add_executable(capture_probe tools/capture_probe.cpp)
target_link_libraries(capture_probe PRIVATE hd_core)

if(HD_CLIENT)
  add_executable(hyperdriver-cli src/app/cli.cpp)
  target_link_libraries(hyperdriver-cli PRIVATE hd_core)
endif()

# test tools: a stand-in user (override / kill), fault injection (stuck inputs), window probes
if(HD_LINUX)
  add_executable(click_at tools/click_at.cpp)
  target_link_libraries(click_at PRIVATE hd_core)
  add_executable(focus_probe tools/focus_probe.cpp)
  target_link_libraries(focus_probe PRIVATE hd_core)
  add_executable(fake_user tools/fake_user.cpp)
  add_executable(crash_press tools/crash_press.cpp)
  target_link_libraries(crash_press PRIVATE hd_core)
endif()

# Qt 6 tools and (later) the desktop app
find_package(Qt6 COMPONENTS Widgets)
if(Qt6_FOUND)
  add_executable(reaction_bench tools/reaction_bench.cpp)
  target_link_libraries(reaction_bench PRIVATE Qt6::Widgets)

  add_executable(input_probe tools/input_probe.cpp)
  target_link_libraries(input_probe PRIVATE Qt6::Widgets)

  if(HD_CLIENT)
    add_executable(hyperdriver src/app/app.cpp)
    target_link_libraries(hyperdriver PRIVATE hd_core Qt6::Widgets)
    if(HD_MAC)  # the gate tests' stand-ins (a bundle too: posting events needs Accessibility, ssh never has it)
      add_executable(hd-tools MACOSX_BUNDLE tools/hd_tools_mac.cpp)
      target_link_libraries(hd-tools PRIVATE hd_core Qt6::Widgets)
      set_target_properties(hd-tools PROPERTIES MACOSX_BUNDLE_GUI_IDENTIFIER dev.lattice.hyperdriver.tools
                            MACOSX_BUNDLE_BUNDLE_NAME hd-tools)
      add_custom_command(TARGET hd-tools POST_BUILD
                         COMMAND ${CMAKE_SOURCE_DIR}/packaging/macos/sign.sh "${HD_CODESIGN_IDENTITY}"
                                 $<TARGET_BUNDLE_DIR:hd-tools> "${HD_CODESIGN_KEYCHAIN}"
                                 "${HD_CODESIGN_KEYCHAIN_PASSWORD_FILE}"
                         COMMENT "signing hd-tools.app")
    endif()
    if(HD_MAC)  # an app bundle: macOS ties the privacy permissions to it (signed in place, see docs/mac-client.md)
      target_sources(hyperdriver PRIVATE src/app/mac_focus.mm)
      set_source_files_properties(src/app/mac_focus.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
      set_target_properties(hyperdriver PROPERTIES MACOSX_BUNDLE ON OUTPUT_NAME hyperdriver
                            MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in)
      add_custom_command(TARGET hyperdriver POST_BUILD
                         COMMAND ${CMAKE_SOURCE_DIR}/packaging/macos/sign.sh "${HD_CODESIGN_IDENTITY}"
                                 $<TARGET_BUNDLE_DIR:hyperdriver> "${HD_CODESIGN_KEYCHAIN}"
                                 "${HD_CODESIGN_KEYCHAIN_PASSWORD_FILE}"
                         COMMENT "signing the app bundle (${HD_CODESIGN_IDENTITY})")
    endif()
    find_package(LayerShellQt QUIET)
    if(LayerShellQt_FOUND)
      target_link_libraries(hyperdriver PRIVATE LayerShellQt::Interface)
      target_compile_definitions(hyperdriver PRIVATE HD_LAYER_SHELL)
    endif()
  endif()
endif()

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
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
pkg_check_modules(SYSTEMD REQUIRED IMPORTED_TARGET libsystemd)  # sd-bus, for the desktop portal
pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)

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

add_library(hd_core STATIC
  src/net/quic.cpp
  src/capture/wayland_capture.cpp
  src/capture/focus_watcher.cpp
  src/capture/portal_capture.cpp
  src/session/action_policy.cpp
  src/session/recorder.cpp
  src/session/setup_check.cpp
  src/media/frame_encoder.cpp
  src/input/uinput_sink.cpp
  src/input/evdev_monitor.cpp
  src/session/client_session.cpp
  src/audio/audio_source.cpp
  src/audio/mic_level.cpp
  ${PROTO_SRCS})
target_include_directories(hd_core PUBLIC ${CMAKE_SOURCE_DIR}/src ${GEN})
target_link_libraries(hd_core PUBLIC PkgConfig::SSL PkgConfig::WAYLAND PkgConfig::TURBOJPEG PkgConfig::PIPEWIRE PkgConfig::SYSTEMD nlohmann_json::nlohmann_json Threads::Threads)
target_compile_options(hd_core PRIVATE -O3 -Wall)

add_executable(hyperdriver-cli src/app/cli.cpp)
target_link_libraries(hyperdriver-cli PRIVATE hd_core)

# test tools: a stand-in user (override / kill) and fault injection (stuck inputs)
add_executable(click_at tools/click_at.cpp)
target_link_libraries(click_at PRIVATE hd_core)
add_executable(focus_probe tools/focus_probe.cpp)
target_link_libraries(focus_probe PRIVATE hd_core)
add_executable(mic_level_check tools/mic_level_check.cpp)
target_link_libraries(mic_level_check PRIVATE hd_core)
add_executable(policy_check tools/policy_check.cpp)
target_link_libraries(policy_check PRIVATE hd_core)
add_executable(fake_user tools/fake_user.cpp)
add_executable(crash_press tools/crash_press.cpp)
target_link_libraries(crash_press PRIVATE hd_core)

# Qt 6 tools and (later) the desktop app
find_package(Qt6 COMPONENTS Widgets)
if(Qt6_FOUND)
  add_executable(reaction_bench tools/reaction_bench.cpp)
  target_link_libraries(reaction_bench PRIVATE Qt6::Widgets)

  add_executable(input_probe tools/input_probe.cpp)
  target_link_libraries(input_probe PRIVATE Qt6::Widgets)

  add_executable(hyperdriver src/app/app.cpp)
  target_link_libraries(hyperdriver PRIVATE hd_core Qt6::Widgets)
  find_package(LayerShellQt QUIET)
  if(LayerShellQt_FOUND)
    target_link_libraries(hyperdriver PRIVATE LayerShellQt::Interface)
    target_compile_definitions(hyperdriver PRIVATE HD_LAYER_SHELL)
  endif()
endif()

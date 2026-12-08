# hod - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(hod LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.13.1 REQUIRED CONFIG)
endif ()
if (ANDROID)
  # The NDK turns on stack canaries for every function with a local array or address-taken local,
  # which is most recompiled functions. They cost a load and a compare per call, so leave them out
  # of this project's code (the SDK above keeps them).
  add_compile_options(-fno-stack-protector)
endif ()
rexglue_project(hod OUTPUT_DIR generated/default)

# Online play: the castle_net engine (no SDK dependency) and the SDK net provider.
add_subdirectory(src/online online)

# Host sources. src/main.cpp stays on the executable.
set(HOD_HOST_SOURCES src/hod_hooks.cpp src/online/hod_online.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(hod_common OBJECT ${HOD_HOST_SOURCES})
rexglue_setup_host_library(hod_common)
target_link_libraries(hod_common PUBLIC castle_net)
target_include_directories(hod_common PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if (WIN32)
  add_executable(hod WIN32 src/main.cpp)
elseif (ANDROID)
  # SDL's Java activity loads libmain.so and calls SDL_main (src/android_main.cpp).
  add_library(hod SHARED src/main.cpp src/android_main.cpp)
  set_target_properties(hod PROPERTIES OUTPUT_NAME main)
else ()
  add_executable(hod src/main.cpp)
endif ()

rexglue_setup_target(hod)

# Two net providers against a running lobby, with faked guest memory (docs/ONLINE.md). Linux only.
option(CASTLE_ONLINE_TESTS "Build hod_online_test" OFF)
if (CASTLE_ONLINE_TESTS)
  add_executable(hod_online_test src/online/tools/hod_online_test.cpp src/online/hod_online.cpp)
  target_include_directories(hod_online_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(hod_online_test PRIVATE castle_net rex::sdk)
endif ()
target_link_libraries(hod PRIVATE hod_common castle_net)
if (ANDROID)
  target_link_libraries(hod PRIVATE SDL3::SDL3-shared android log)
endif ()

# Split screen launcher (docs/SPLITSCREEN.md): one window, one copy of the game per player.
if (NOT ANDROID)
  if (WIN32)
    add_executable(castle_splitscreen WIN32 src/splitscreen/splitscreen.cpp)
  else ()
    add_executable(castle_splitscreen src/splitscreen/splitscreen.cpp)
    find_package(X11 REQUIRED)
    target_link_libraries(castle_splitscreen PRIVATE X11::X11)
    # Shipped in one folder with hod and the SDK's libraries.
    set_target_properties(castle_splitscreen PROPERTIES BUILD_RPATH "\$ORIGIN" INSTALL_RPATH "\$ORIGIN")
  endif ()
  target_link_libraries(castle_splitscreen PRIVATE SDL3::SDL3)
endif ()

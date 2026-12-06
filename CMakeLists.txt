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
rexglue_project(hod OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(HOD_HOST_SOURCES src/hod_hooks.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(hod_common OBJECT ${HOD_HOST_SOURCES})
rexglue_setup_host_library(hod_common)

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
target_link_libraries(hod PRIVATE hod_common)
if (ANDROID)
  target_link_libraries(hod PRIVATE SDL3::SDL3-shared android log)
endif ()

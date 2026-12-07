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
# HOD_SPLIT_GAME builds the app without any recompiled code. The code recompiled from the player's
# copy goes into a separate game pack (hod_game), which the app loads at run time from
# REX_LIBRARY_PATH or its own folder. The app can then be published; the game pack never is.
option(HOD_SPLIT_GAME "Build the app and the game pack separately" OFF)
# HOD_APP_ONLY builds just the split app, from a checkout without game files or generated code:
# the build that gets published. The game pack then comes from hod_builder.
option(HOD_APP_ONLY "Build only the split app (no game files needed)" OFF)
if (HOD_APP_ONLY)
  set(HOD_SPLIT_GAME ON)
endif ()

if (NOT HOD_APP_ONLY)
  if (HOD_SPLIT_GAME)
    # The DLC modules belong to the game pack, so building the app never needs them.
    set(REXGLUE_HOST_TARGET hod_game)
  endif ()
  rexglue_project(hod OUTPUT_DIR generated/default)

  # Host sources that use the recompiled code. They go with the recompiled code.
  set(HOD_HOST_SOURCES src/hod_hooks.cpp)

  # OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
  add_library(hod_common OBJECT ${HOD_HOST_SOURCES})
  rexglue_setup_host_library(hod_common)
endif ()

if (WIN32)
  add_executable(hod WIN32 src/main.cpp)
elseif (ANDROID)
  # SDL's Java activity loads libmain.so and calls SDL_main (src/android_main.cpp).
  add_library(hod SHARED src/main.cpp src/android_main.cpp)
  set_target_properties(hod PROPERTIES OUTPUT_NAME main)
else ()
  add_executable(hod src/main.cpp)
endif ()

if (HOD_SPLIT_GAME)
  if (NOT HOD_APP_ONLY)
    add_library(hod_game SHARED src/game_entry.cpp)
    rexglue_setup_target(hod_game NO_COPY)
    target_link_libraries(hod_game PRIVATE hod_common)
    set_target_properties(hod_game PROPERTIES CXX_VISIBILITY_PRESET hidden)
    rexglue_configure_module_target(hod_game)
  endif ()

  target_compile_definitions(hod PRIVATE HOD_SPLIT_GAME=1)
  target_include_directories(hod PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(hod PRIVATE rex::sdk)
  rexglue_configure_target(hod)
else ()
  rexglue_setup_target(hod)
  target_link_libraries(hod PRIVATE hod_common)
endif ()
if (ANDROID)
  target_link_libraries(hod PRIVATE SDL3::SDL3-shared android log)
endif ()

# hod_builder turns the player's packages into the game pack (src/builder/hod_builder.cpp).
# It needs only the C++ standard library, so it builds for every platform the app does.
add_executable(hod_builder src/builder/hod_builder.cpp)
target_compile_features(hod_builder PRIVATE cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(hod_builder PRIVATE Threads::Threads)

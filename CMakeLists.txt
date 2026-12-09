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

if (ANDROID)
  # The NDK turns on stack canaries for every function with a local array or address-taken local,
  # which is most recompiled functions. They cost a load and a compare per call, so leave them out
  # of this project's code (the SDK above keeps them).
  add_compile_options(-fno-stack-protector)
endif ()

# Online play: the castle_net engine (no SDK dependency) and the SDK net provider. Both belong to
# the app: they use no recompiled code.
add_subdirectory(src/online online)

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

# The net provider runs in the app, whether or not the game code is split off.
target_sources(hod PRIVATE src/online/hod_online.cpp)
target_include_directories(hod PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(hod PRIVATE castle_net)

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

# Two net providers against a running lobby, with faked guest memory (docs/ONLINE.md). Linux only.
option(CASTLE_ONLINE_TESTS "Build hod_online_test" OFF)
if (CASTLE_ONLINE_TESTS)
  add_executable(hod_online_test src/online/tools/hod_online_test.cpp src/online/hod_online.cpp)
  target_include_directories(hod_online_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(hod_online_test PRIVATE castle_net rex::sdk)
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

# The Linux launcher (Steam Deck): builds the game pack and starts the game, all by controller
# (src/linux_launcher/launcher.cpp). It needs SDL3 (from the SDK) and Dear ImGui's sources:
# CASTLE_IMGUI_DIR, else the SDK source tree's copy, else a download of the same version.
if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
  option(HOD_LINUX_LAUNCHER "Build the Linux launcher (castlecoop)" ON)
endif ()
if (HOD_LINUX_LAUNCHER)
  set(CASTLE_VERSION "0.3.1" CACHE STRING "Version the launcher reports and compares with releases")
  if (NOT CASTLE_IMGUI_DIR AND REXSDK_DIR AND EXISTS "${REXSDK_DIR}/thirdparty/imgui/imgui.cpp")
    set(CASTLE_IMGUI_DIR "${REXSDK_DIR}/thirdparty/imgui")
  endif ()
  if (NOT CASTLE_IMGUI_DIR)
    include(FetchContent)
    FetchContent_Declare(castle_imgui URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.5.tar.gz)
    FetchContent_MakeAvailable(castle_imgui)
    set(CASTLE_IMGUI_DIR "${castle_imgui_SOURCE_DIR}")
  endif ()
  find_package(SDL3 CONFIG REQUIRED)
  find_package(CURL REQUIRED)
  add_executable(castlecoop src/linux_launcher/launcher.cpp
    ${CASTLE_IMGUI_DIR}/imgui.cpp ${CASTLE_IMGUI_DIR}/imgui_draw.cpp
    ${CASTLE_IMGUI_DIR}/imgui_tables.cpp ${CASTLE_IMGUI_DIR}/imgui_widgets.cpp
    ${CASTLE_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
    ${CASTLE_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  target_include_directories(castlecoop PRIVATE ${CASTLE_IMGUI_DIR} ${CASTLE_IMGUI_DIR}/backends)
  target_compile_definitions(castlecoop PRIVATE CASTLE_VERSION="${CASTLE_VERSION}")
  target_link_libraries(castlecoop PRIVATE SDL3::SDL3 CURL::libcurl)
  set_target_properties(castlecoop PROPERTIES BUILD_RPATH "\$ORIGIN:\$ORIGIN/../lib"
    INSTALL_RPATH "\$ORIGIN:\$ORIGIN/../lib")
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
    # Next to hod and the SDK's libraries, or in the Linux app's bin/ with them in ../lib.
    set_target_properties(castle_splitscreen PROPERTIES BUILD_RPATH "\$ORIGIN:\$ORIGIN/../lib"
      INSTALL_RPATH "\$ORIGIN:\$ORIGIN/../lib")
  endif ()
  target_link_libraries(castle_splitscreen PRIVATE SDL3::SDL3)
endif ()

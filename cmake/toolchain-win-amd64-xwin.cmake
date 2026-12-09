# Cross-compile for Windows x64 from Linux with clang-cl and an xwin splat
# (cargo install xwin; xwin --accept-license splat --output <dir>).
# Pass -DXWIN_DIR=<dir> (default ~/xwin).
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
if (NOT XWIN_DIR)
  set(XWIN_DIR "$ENV{HOME}/xwin")
endif ()
set(XWIN_DIR "${XWIN_DIR}" CACHE PATH "xwin splat output")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES XWIN_DIR)

# The GNU-style driver with an MSVC target, as the SDK's win presets use.
set(CMAKE_C_COMPILER clang-20)
set(CMAKE_CXX_COMPILER clang++-20)
set(CMAKE_LINKER lld-link-20)
set(CMAKE_AR llvm-ar-20)
set(CMAKE_RANLIB llvm-ranlib-20)
set(CMAKE_RC_COMPILER llvm-rc-20)
set(CMAKE_MT llvm-mt-20)
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

set(_inc "-fuse-ld=lld -idirafter ${XWIN_DIR}/crt/include -idirafter ${XWIN_DIR}/sdk/include/ucrt -idirafter ${XWIN_DIR}/sdk/include/um -idirafter ${XWIN_DIR}/sdk/include/shared -idirafter ${XWIN_DIR}/sdk/include/winrt")
set(CMAKE_C_FLAGS_INIT "${_inc}")
set(CMAKE_CXX_FLAGS_INIT "${_inc}")
set(_lib "-fuse-ld=lld -L${XWIN_DIR}/crt/lib/x86_64 -L${XWIN_DIR}/sdk/lib/um/x86_64 -L${XWIN_DIR}/sdk/lib/ucrt/x86_64")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_lib}")
set(CMAKE_RC_FLAGS_INIT "-I${XWIN_DIR}/sdk/include/um -I${XWIN_DIR}/sdk/include/shared")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# xwin ships only the release CRT.
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

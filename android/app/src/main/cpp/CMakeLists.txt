# libmain.so: loader, HLE runtime, ARM64 translator and the Vulkan library in one shared object.
# Dependencies come from android/build_deps.sh.
cmake_minimum_required(VERSION 3.24)
project(ctrnf LANGUAGES C CXX ASM)
get_filename_component(ANDROID_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
get_filename_component(ENGINE "${ANDROID_DIR}/../CTR-NitroFueled-PC" ABSOLUTE)
set(DEPS "${ANDROID_DIR}/deps/prefix")
if (NOT EXISTS "${DEPS}/lib/libSDL3.so")
    message(FATAL_ERROR "Run android/build_deps.sh first")
endif()
list(APPEND CMAKE_PREFIX_PATH "${DEPS}")
list(APPEND CMAKE_FIND_ROOT_PATH "${DEPS}")
set(ENV{PKG_CONFIG_LIBDIR} "${DEPS}/lib/pkgconfig:${DEPS}/share/pkgconfig")
set(Vulkan_INCLUDE_DIR "${DEPS}/include" CACHE PATH "" FORCE) # newer than the NDK's
set(BB_LTO OFF CACHE BOOL "" FORCE)
set(BB_PGO off CACHE STRING "" FORCE)
# Every phone with a Vulkan 1.3 driver has an ARMv8.2 CPU or newer.
set(ARCH -march=armv8.2-a+crypto+fp16+dotprod)
# libc++ keeps std::jthread and std::stop_token behind this switch (header-only).
add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:_LIBCPP_ENABLE_EXPERIMENTAL>)
add_compile_options(${ARCH} -O2 -Wno-unknown-warning-option)

set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON) # Zydis and Vulkan are linked here too
add_subdirectory("${ENGINE}/gpu" gpu EXCLUDE_FROM_ALL)

file(GLOB RUNTIME CONFIGURE_DEPENDS "${ENGINE}/src/runtime*.c")
file(GLOB ATRAC9 CONFIGURE_DEPENDS "${ENGINE}/third_party/LibAtrac9/C/src/*.c")
add_library(atrac9 STATIC ${ATRAC9})
target_compile_options(atrac9 PRIVATE -w)
add_library(main SHARED android_main.c "${ENGINE}/src/probe.c" ${RUNTIME}
    "${ENGINE}/src/jit_arm64.c" "${ENGINE}/src/compat_linux_arm64.c"
    "${ENGINE}/src/cpu_check.c" "${ENGINE}/src/vulkan_smoke.c")
set_target_properties(main PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
set_source_files_properties("${ENGINE}/src/probe.c" PROPERTIES COMPILE_DEFINITIONS "main=ctr_engine_main")
target_compile_options(main PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra -Wno-unused-function -Wno-misleading-indentation>)
target_include_directories(main PRIVATE "${ENGINE}" "${ENGINE}/src")
target_link_libraries(main PRIVATE bbgpu atrac9 Zydis::Zydis Vulkan::Vulkan android log m dl)

# FFmpeg's assembly refers to its tables directly: they must bind inside this library.
target_link_options(main PRIVATE -Wl,-Bsymbolic)

# The launcher's device check: no engine code, loaded in the launcher's process.
add_library(ctrcheck SHARED device_check.c)
target_include_directories(ctrcheck PRIVATE "${DEPS}/include")
target_link_libraries(ctrcheck PRIVATE vulkan)

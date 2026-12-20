# Cross-compiles for 64-bit ARM Linux with clang, to check ARM64 builds from an x86-64 machine
# (run the result with qemu-aarch64). Usage:
#   cmake -S . -B build-arm64 -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-clang.cmake -DPARROCHA_SYSROOT=/path/to/sysroot
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
if(PARROCHA_SYSROOT)
  set(CMAKE_SYSROOT ${PARROCHA_SYSROOT})
endif()
if(PARROCHA_LINKER)
  set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=${PARROCHA_LINKER}")
else()
  set(CMAKE_EXE_LINKER_FLAGS_INIT "-fuse-ld=lld")
endif()
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

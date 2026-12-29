# Cross-compiling for SGI IRIX 6.5 (n32 ABI) with GCC.
#
# Compiler and sysroot: https://github.com/kulichbulich/SGI_Toolchain
#
#   . /opt/irix-gcc-16.2.0-n32/env.sh
#   cmake -S . -B build-irix -DCMAKE_TOOLCHAIN_FILE=build-scripts/cmake-toolchain-irix.cmake
#
# Instead of env.sh, IRIX_GCC_PREFIX can name the directory of the toolchain,
# as a CMake or an environment variable.
#
# IRIX_ARCH   mips3 (default): every machine that runs IRIX 6.5
#             mips4: R5000, R8000, R10000 and newer; not on an R4400
# IRIX_TUNE   r5000 (default): measured to be the best choice for the R10000 too

set(CMAKE_SYSTEM_NAME IRIX)
set(CMAKE_SYSTEM_VERSION 6.5)
set(CMAKE_SYSTEM_PROCESSOR mips)

# CMake no longer has a Platform/IRIX.cmake
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/irix")
list(REMOVE_DUPLICATES CMAKE_MODULE_PATH)

if(NOT IRIX_GCC_PREFIX AND DEFINED ENV{IRIX_GCC_PREFIX})
  set(IRIX_GCC_PREFIX "$ENV{IRIX_GCC_PREFIX}")
endif()
if(IRIX_GCC_PREFIX)
  set(IRIX_GCC_PREFIX "${IRIX_GCC_PREFIX}" CACHE PATH "Directory of the IRIX cross toolchain")
  set(_irix_hints NO_DEFAULT_PATH PATHS "${IRIX_GCC_PREFIX}/bin")
else()
  set(_irix_hints)
endif()
set(IRIX_ARCH "mips3" CACHE STRING "Instruction set: mips3 or mips4")
set(IRIX_TUNE "r5000" CACHE STRING "Processor to schedule for (-mtune)")

# The files of a try_compile() project read this file again
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES IRIX_GCC_PREFIX IRIX_ARCH IRIX_TUNE)

set(_irix_target mips-sgi-irix6n32)
find_program(CMAKE_C_COMPILER NAMES ${_irix_target}-gcc ${_irix_hints})
if(NOT CMAKE_C_COMPILER)
  message(FATAL_ERROR "${_irix_target}-gcc not found. Source env.sh of the toolchain or set IRIX_GCC_PREFIX.")
endif()
find_program(CMAKE_CXX_COMPILER NAMES ${_irix_target}-g++ ${_irix_hints})
# The gcc- wrappers, because plain ar writes no index for objects with LTO code
find_program(CMAKE_AR NAMES ${_irix_target}-gcc-ar ${_irix_hints})
find_program(CMAKE_RANLIB NAMES ${_irix_target}-gcc-ranlib ${_irix_hints})
find_program(CMAKE_NM NAMES ${_irix_target}-gcc-nm ${_irix_hints})
find_program(CMAKE_STRIP NAMES ${_irix_target}-strip ${_irix_hints})
find_program(CMAKE_OBJCOPY NAMES ${_irix_target}-objcopy ${_irix_hints})
find_program(CMAKE_OBJDUMP NAMES ${_irix_target}-objdump ${_irix_hints})

if(NOT CMAKE_SYSROOT)
  execute_process(
    COMMAND "${CMAKE_C_COMPILER}" -print-sysroot
    OUTPUT_VARIABLE _irix_sysroot
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  get_filename_component(CMAKE_SYSROOT "${_irix_sysroot}" ABSOLUTE)
endif()

# -ffp-contract=off: the multiply-add of MIPS IV rounds differently from MIPS III
set(_irix_flags "-march=${IRIX_ARCH} -mtune=${IRIX_TUNE} -fno-schedule-insns -ffp-contract=off")
set(CMAKE_C_FLAGS_INIT "${_irix_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_irix_flags}")

# Programs come from this machine, everything else from the sysroot or from the
# directories in CMAKE_PREFIX_PATH, which hold other libraries built for IRIX.
list(APPEND CMAKE_FIND_ROOT_PATH ${CMAKE_PREFIX_PATH})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Keep pkg-config from offering the libraries of this machine
if(NOT DEFINED ENV{PKG_CONFIG_LIBDIR})
  set(ENV{PKG_CONFIG_LIBDIR} "${CMAKE_SYSROOT}/usr/lib32/pkgconfig")
endif()

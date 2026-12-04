set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(DKP "$ENV{DEVKITPRO}")
if(NOT DKP)
    message(FATAL_ERROR "Set DEVKITPRO to your devkitPro installation")
endif()

set(DKA "$ENV{DEVKITA64}")
if(NOT DKA)
    set(DKA "${DKP}/devkitA64")
endif()

set(CMAKE_C_COMPILER "${DKA}/bin/aarch64-none-elf-gcc")
set(CMAKE_CXX_COMPILER "${DKA}/bin/aarch64-none-elf-g++")
set(CMAKE_AR "${DKA}/bin/aarch64-none-elf-ar")
set(CMAKE_RANLIB "${DKA}/bin/aarch64-none-elf-ranlib")

set(arch "-march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE")
set(CMAKE_C_FLAGS_INIT "${arch}")
set(CMAKE_CXX_FLAGS_INIT "${arch}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${arch} -specs=${DKP}/libnx/switch.specs")

set(CMAKE_FIND_ROOT_PATH "${DKP}/portlibs/switch" "${DKP}/libnx")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

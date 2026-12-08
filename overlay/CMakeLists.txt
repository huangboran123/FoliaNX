cmake_minimum_required(VERSION 3.20)
project(FoliaOvlSwitch LANGUAGES C CXX)

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DKP "$ENV{DEVKITPRO}")

add_compile_definitions(__SWITCH__ FOLIANX_SWITCH=1 FOLIANX_OVERLAY=1)

add_executable(folia_ovl
    "${CMAKE_CURRENT_SOURCE_DIR}/source/main.cpp"
)

set_target_properties(folia_ovl PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "FoliaOvl"
    SUFFIX ".elf"
)

target_include_directories(folia_ovl PRIVATE
    "${ROOT}/core/include"
)

target_include_directories(folia_ovl SYSTEM PRIVATE
    "${ROOT}/third_party/libtesla/include"
    "${DKP}/libnx/include"
)

target_compile_options(folia_ovl PRIVATE
    -Os
    -fPIE
    -ffunction-sections
    -fdata-sections
    -Wall -Wextra -Wno-unused-parameter
    -finput-charset=UTF-8
    -fexec-charset=UTF-8
)

target_link_directories(folia_ovl PRIVATE
    "${DKP}/libnx/lib"
)

target_link_libraries(folia_ovl PRIVATE
    nx m
)

target_link_options(folia_ovl PRIVATE
    -Wl,--gc-sections
    "LINKER:-Map,${CMAKE_CURRENT_BINARY_DIR}/FoliaOvl.map"
)

set(FOLIANX_APP_NAME "浮叶音乐")
set(FOLIANX_AUTHOR "huangboran")
set(FOLIANX_VERSION "v0.1.4")
set(OVL "${CMAKE_CURRENT_BINARY_DIR}/FoliaNX.ovl")
set(OVL_NACP "${CMAKE_CURRENT_BINARY_DIR}/FoliaNX.nacp")

add_custom_command(OUTPUT "${OVL}"
    COMMAND "${DKP}/tools/bin/nacptool" --create "${FOLIANX_APP_NAME}" "${FOLIANX_AUTHOR}" "${FOLIANX_VERSION}" "${OVL_NACP}"
    COMMAND "${DKP}/tools/bin/elf2nro" "$<TARGET_FILE:folia_ovl>" "${OVL}" "--nacp=${OVL_NACP}"
    DEPENDS folia_ovl
    VERBATIM
)

add_custom_target(folia_ovl_file ALL DEPENDS "${OVL}")

cmake_minimum_required(VERSION 3.20)
project(FoliaSysSwitch LANGUAGES C CXX)

set(FOLIANX_BOREALIS_DIR "" CACHE PATH "Borealis checkout (for nlohmann/json headers only)")
set(MEDIA_PORTLIBS "$ENV{DEVKITPRO}/portlibs/switch" CACHE PATH "Switch portlibs containing libmbedcrypto")
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DKP "$ENV{DEVKITPRO}")

add_compile_definitions(__SWITCH__ FOLIANX_SWITCH=1 FOLIANX_SYSMODULE=1 FOLIANX_HAS_MBEDTLS=1)

# Only the minimal pure-core sources needed for 4-source streaming + lyrics + vault (zero FFmpeg/curl/Borealis!)
set(CORE_SYS_SOURCES
    "${ROOT}/core/source/audio_cache.cpp"
    "${ROOT}/core/source/color_extractor.cpp"
    "${ROOT}/core/source/crypto_vault.cpp"
    "${ROOT}/core/source/lyric_parser.cpp"
    "${ROOT}/core/source/amll_lyrics.cpp"
    "${ROOT}/core/source/music_source.cpp"
    "${ROOT}/core/source/local_source.cpp"
    "${ROOT}/core/source/netease_crypto.cpp"
    "${ROOT}/core/source/netease_source.cpp"
    "${ROOT}/core/source/qq_source.cpp"
    "${ROOT}/core/source/navidrome_source.cpp"
    "${ROOT}/core/source/curl_http_client.cpp"
)

set(SYS_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/source/switch_native_http.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/source/bg_audio_engine.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/source/bg_controller.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/source/main.cpp"
)

add_executable(folia_sys ${CORE_SYS_SOURCES} ${SYS_SOURCES})

set_target_properties(folia_sys PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "FoliaSys"
    SUFFIX ".elf"
)

target_include_directories(folia_sys PRIVATE
    "${ROOT}/core/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_include_directories(folia_sys SYSTEM PRIVATE
    "${ROOT}/third_party"
    "${FOLIANX_BOREALIS_DIR}/library/lib/extern/nlohmann/include"
    "${MEDIA_PORTLIBS}/include"
    "${DKP}/portlibs/switch/include"
    "${DKP}/libnx/include"
)

target_compile_options(folia_sys PRIVATE
    -Os
    -ffunction-sections
    -fdata-sections
    -Wall -Wextra
    -finput-charset=UTF-8
    -fexec-charset=UTF-8
)

# Compile audio decode + resampler hot path with -O2 for glitch-free FLAC/MP3 playback on Core 3
set_source_files_properties(
    "${CMAKE_CURRENT_SOURCE_DIR}/source/bg_audio_engine.cpp"
    PROPERTIES COMPILE_OPTIONS "-O2"
)

target_link_directories(folia_sys PRIVATE
    "${MEDIA_PORTLIBS}/lib"
    "${DKP}/portlibs/switch/lib"
    "${DKP}/libnx/lib"
)

target_link_libraries(folia_sys PRIVATE
    mbedcrypto nx m
)

target_link_options(folia_sys PRIVATE
    -Wl,--gc-sections
    "LINKER:-Map,${CMAKE_CURRENT_BINARY_DIR}/FoliaSys.map"
)

set(EXEFS_DIR "${CMAKE_CURRENT_BINARY_DIR}/exefs")
set(EXEFS_NSP "${CMAKE_CURRENT_BINARY_DIR}/exefs.nsp")

add_custom_command(OUTPUT "${EXEFS_NSP}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${EXEFS_DIR}"
    COMMAND "${DKP}/tools/bin/elf2nso" "$<TARGET_FILE:folia_sys>" "${EXEFS_DIR}/main"
    COMMAND "${DKP}/tools/bin/npdmtool" "${CMAKE_CURRENT_SOURCE_DIR}/folia-sys.json" "${EXEFS_DIR}/main.npdm"
    COMMAND "${DKP}/tools/bin/build_pfs0" "${EXEFS_DIR}" "${EXEFS_NSP}"
    DEPENDS folia_sys "${CMAKE_CURRENT_SOURCE_DIR}/folia-sys.json"
    VERBATIM
)

add_custom_target(folia_sys_nsp ALL DEPENDS "${EXEFS_NSP}")

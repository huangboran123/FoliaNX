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
    "${ROOT}/core/source/audio_probe.cpp"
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

# Lightweight third-party audio decoders for the background engine:
# FAAD2 (AAC, GPL-2.0+), Apple ALAC (Apache-2.0), libopus (BSD-3-Clause).
# Note: FAAD2 is built as float (not FIXED_POINT) with the source-specific defines below.
set(FAAD2_DIR "${ROOT}/third_party/faad2")
file(GLOB FAAD2_SOURCES "${FAAD2_DIR}/libfaad/*.c")

set(OPUS_DIR "${ROOT}/third_party/opus")
set(OPUS_SOURCES
    "${OPUS_DIR}/src/opus.c"
    "${OPUS_DIR}/src/opus_decoder.c"
    "${OPUS_DIR}/src/opus_multistream.c"
    "${OPUS_DIR}/src/opus_multistream_decoder.c"
    "${OPUS_DIR}/src/repacketizer.c"
    "${OPUS_DIR}/src/opus_projection_decoder.c"
    "${OPUS_DIR}/src/mapping_matrix.c"
    "${OPUS_DIR}/src/extensions.c"
    "${OPUS_DIR}/celt/bands.c"
    "${OPUS_DIR}/celt/celt.c"
    "${OPUS_DIR}/celt/celt_decoder.c"
    "${OPUS_DIR}/celt/celt_lpc.c"
    "${OPUS_DIR}/celt/cwrs.c"
    "${OPUS_DIR}/celt/entcode.c"
    "${OPUS_DIR}/celt/entdec.c"
    "${OPUS_DIR}/celt/entenc.c"
    "${OPUS_DIR}/celt/kiss_fft.c"
    "${OPUS_DIR}/celt/laplace.c"
    "${OPUS_DIR}/celt/mathops.c"
    "${OPUS_DIR}/celt/mdct.c"
    "${OPUS_DIR}/celt/modes.c"
    "${OPUS_DIR}/celt/pitch.c"
    "${OPUS_DIR}/celt/quant_bands.c"
    "${OPUS_DIR}/celt/rate.c"
    "${OPUS_DIR}/celt/vq.c"
)
file(GLOB OPUS_SILK_SOURCES "${OPUS_DIR}/silk/*.c" "${OPUS_DIR}/silk/float/*.c")

set(ALAC_DIR "${ROOT}/third_party/alac")
set(ALAC_SOURCES
    "${ALAC_DIR}/ALACBitUtilities.c"
    "${ALAC_DIR}/EndianPortable.c"
    "${ALAC_DIR}/ag_dec.c"
    "${ALAC_DIR}/dp_dec.c"
    "${ALAC_DIR}/matrix_dec.c"
    "${ALAC_DIR}/ALACDecoder.cpp"
)

# Keep the decoder code quiet under the sysmodule's -Wall -Wextra (third-party warnings would drown real ones).
set(THIRD_PARTY_AUDIO_SOURCES ${FAAD2_SOURCES} ${OPUS_SOURCES} ${OPUS_SILK_SOURCES} ${ALAC_SOURCES})
set_source_files_properties(${THIRD_PARTY_AUDIO_SOURCES} PROPERTIES COMPILE_OPTIONS "-w;-O2")
set_source_files_properties(${FAAD2_SOURCES} PROPERTIES COMPILE_DEFINITIONS
    "HAVE_INTTYPES_H=1;HAVE_STDINT_H=1;HAVE_STRING_H=1;HAVE_STRINGS_H=1;HAVE_SYS_TYPES_H=1;HAVE_SYS_STAT_H=1;PACKAGE_VERSION=\"2.11.4\";FAAD2_VERSION=\"2.11.4\"")
set_source_files_properties(${OPUS_SOURCES} ${OPUS_SILK_SOURCES} PROPERTIES COMPILE_DEFINITIONS
    "HAVE_CONFIG_H=1;OPUS_BUILD=1;VAR_ARRAYS=1;OPUS_ENABLE_FLOAT_API=1")
# Per-library include dirs only: FAAD2 and libopus both ship a header named "structs.h", so neither
# may be visible to the other's translation units.
set_source_files_properties(${FAAD2_SOURCES} PROPERTIES INCLUDE_DIRECTORIES
    "${FAAD2_DIR}/libfaad;${FAAD2_DIR}/include")
set_source_files_properties(${OPUS_SOURCES} ${OPUS_SILK_SOURCES} PROPERTIES INCLUDE_DIRECTORIES
    "${OPUS_DIR}/include;${OPUS_DIR};${OPUS_DIR}/celt;${OPUS_DIR}/silk;${OPUS_DIR}/silk/float;${OPUS_DIR}/src")
set_source_files_properties(${ALAC_SOURCES} PROPERTIES INCLUDE_DIRECTORIES
    "${ALAC_DIR}")

add_executable(folia_sys ${CORE_SYS_SOURCES} ${SYS_SOURCES} ${THIRD_PARTY_AUDIO_SOURCES})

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
    "${ROOT}/third_party/minimp4"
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

cmake_minimum_required(VERSION 3.20)
project(FoliaNXSwitch LANGUAGES C CXX)

set(FOLIANX_APP_NAME "浮叶音乐")
set(FOLIANX_AUTHOR "huangboran")
set(FOLIANX_VERSION "v0.2.4")
set(FOLIANX_BOREALIS_DIR "" CACHE PATH "Pinned xfangfang/borealis checkout")
set(MEDIA_PORTLIBS "$ENV{DEVKITPRO}/portlibs/switch" CACHE PATH "Switch FFmpeg/mbedTLS/FreeType/Mesa portlibs")
set(GLFW_PORTLIBS "$ENV{DEVKITPRO}/portlibs/switch" CACHE PATH "Switch glfw3 portlibs")
set(FOLIANX_FONTS_DIR "" CACHE PATH "Directory containing NotoSansSC.ttf and NotoSerifSC.ttf")

if(NOT EXISTS "${FOLIANX_BOREALIS_DIR}/library/include/borealis.hpp")
    message(FATAL_ERROR "Set FOLIANX_BOREALIS_DIR to Borealis checkout")
endif()

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(DKP "$ENV{DEVKITPRO}")

set(PLATFORM_SWITCH ON)
set(USE_GLFW ON)
set(BOREALIS_USE_DEKO3D OFF)
set(USE_DEKO3D OFF)
set(USE_SDL2 OFF)
set(USE_LIBROMFS OFF)
set(BRLS_UNITY_BUILD ON)
set(CMAKE_UNITY_BUILD_BATCH_SIZE 16)
add_compile_definitions(__SWITCH__ __GLFW__)

include_directories(SYSTEM
    "${MEDIA_PORTLIBS}/include"
    "${GLFW_PORTLIBS}/include"
    "${DKP}/portlibs/switch/include"
    "${DKP}/libnx/include"
)
link_directories(
    "${MEDIA_PORTLIBS}/lib"
    "${GLFW_PORTLIBS}/lib"
    "${DKP}/portlibs/switch/lib"
    "${DKP}/libnx/lib"
)

add_subdirectory("${FOLIANX_BOREALIS_DIR}/library" borealis-build)

set(CORE_SOURCES
    "${ROOT}/core/source/audio_cache.cpp"
    "${ROOT}/core/source/audio_probe.cpp"
    "${ROOT}/core/source/crypto_vault.cpp"
    "${ROOT}/core/source/lyric_parser.cpp"
    "${ROOT}/core/source/amll_lyrics.cpp"
    "${ROOT}/core/source/color_extractor.cpp"
    "${ROOT}/core/source/dsp_engine.cpp"
    "${ROOT}/core/source/music_source.cpp"
    "${ROOT}/core/source/local_source.cpp"
    "${ROOT}/core/source/netease_crypto.cpp"
    "${ROOT}/core/source/netease_source.cpp"
    "${ROOT}/core/source/qq_source.cpp"
    "${ROOT}/core/source/navidrome_source.cpp"
    "${ROOT}/core/source/curl_http_client.cpp"
    "${ROOT}/third_party/qrcodegen.c"
)

set(APP_SOURCES
    "${ROOT}/app/source/main.cpp"
    "${ROOT}/app/source/switch_init.c"
    "${ROOT}/app/source/audio_engine.cpp"
    "${ROOT}/app/source/fluid_renderer.cpp"
    "${ROOT}/app/source/stage_gl_effects.cpp"
    "${ROOT}/app/source/lyric_choreography.cpp"
    "${ROOT}/app/source/lyric_stage_view.cpp"
    "${ROOT}/app/source/lyric_stage_phase2.cpp"
    "${ROOT}/app/source/lyric_stage_phase3.cpp"
    "${ROOT}/app/source/vector_icons.cpp"
    "${ROOT}/app/source/unified_panel_view.cpp"
    "${ROOT}/app/source/folia_home_view.cpp"
    "${ROOT}/app/source/folia_app.cpp"
)

add_executable(folianx ${CORE_SOURCES} ${APP_SOURCES})

set_target_properties(folianx PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME "FoliaNX"
    SUFFIX ".elf"
)

target_compile_definitions(folianx PRIVATE
    FOLIANX_SWITCH=1
    FOLIANX_HAS_CURL=1
    FOLIANX_HAS_MBEDTLS=1
    FOLIANX_HAS_FFMPEG=1
    FOLIANX_VERSION="${FOLIANX_VERSION}"
)

target_include_directories(folianx PRIVATE
    "${ROOT}/core/include"
    "${ROOT}/app/include"
)
target_include_directories(folianx SYSTEM PRIVATE
    "${ROOT}/third_party"
    "${FOLIANX_BOREALIS_DIR}/library/include"
    "${FOLIANX_BOREALIS_DIR}/library/include/borealis/extern"
    "${FOLIANX_BOREALIS_DIR}/library/include/borealis/extern/nanovg"
)

target_compile_options(folianx PRIVATE
    -Wall -Wextra -finput-charset=UTF-8 -fexec-charset=UTF-8
)

target_link_libraries(folianx PRIVATE
    "-Wl,--start-group"
    borealis
    avformat avcodec swresample avutil
    dav1d harfbuzz fribidi freetype png16 webp bz2
    glfw3 EGL glapi drm_nouveau
    mbedtls mbedx509 mbedcrypto curl z nx m
    "-Wl,--end-group"
)

target_link_options(folianx PRIVATE
    "LINKER:-Map,${CMAKE_CURRENT_BINARY_DIR}/FoliaNX.map"
)

set(ROMFS "${CMAKE_CURRENT_BINARY_DIR}/FoliaNX-romfs")
set(NRO "${CMAKE_CURRENT_BINARY_DIR}/FoliaNX.nro")
set(NACP "${CMAKE_CURRENT_BINARY_DIR}/FoliaNX.nacp")
set(ICON "${ROOT}/art/icon.jpg")

set(ROMFS_CMDS
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${ROMFS}/fonts"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${ROMFS}/shaders"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${FOLIANX_BOREALIS_DIR}/resources/i18n" "${ROMFS}/i18n"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${FOLIANX_BOREALIS_DIR}/resources/material" "${ROMFS}/material"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${ROOT}/resources/shaders" "${ROMFS}/shaders"
)

if(EXISTS "${FOLIANX_FONTS_DIR}/NotoSansSC.ttf")
    list(APPEND ROMFS_CMDS COMMAND "${CMAKE_COMMAND}" -E copy "${FOLIANX_FONTS_DIR}/NotoSansSC.ttf" "${ROMFS}/fonts/NotoSansSC.ttf")
endif()
if(EXISTS "${FOLIANX_FONTS_DIR}/NotoSerifSC.ttf")
    list(APPEND ROMFS_CMDS COMMAND "${CMAKE_COMMAND}" -E copy "${FOLIANX_FONTS_DIR}/NotoSerifSC.ttf" "${ROMFS}/fonts/NotoSerifSC.ttf")
endif()
if(EXISTS "${FOLIANX_FONTS_DIR}/NotoSansKR.ttf")
    list(APPEND ROMFS_CMDS COMMAND "${CMAKE_COMMAND}" -E copy "${FOLIANX_FONTS_DIR}/NotoSansKR.ttf" "${ROMFS}/fonts/NotoSansKR.ttf")
endif()

add_custom_command(OUTPUT "${NRO}"
    ${ROMFS_CMDS}
    COMMAND "${DKP}/tools/bin/nacptool" --create "${FOLIANX_APP_NAME}" "${FOLIANX_AUTHOR}" "${FOLIANX_VERSION}" "${NACP}"
    COMMAND "${DKP}/tools/bin/elf2nro" "$<TARGET_FILE:folianx>" "${NRO}" "--icon=${ICON}" "--nacp=${NACP}" "--romfsdir=${ROMFS}"
    DEPENDS folianx "${ICON}"
    VERBATIM
)
add_custom_target(folianx_nro ALL DEPENDS "${NRO}")

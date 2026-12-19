cmake_minimum_required(VERSION 3.20)
project(FoliaNXCore LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FOLIANX_ENABLE_CURL "Compile libcurl HTTP client backend" OFF)
option(FOLIANX_ENABLE_MBEDTLS "Compile mbedTLS crypto vault & Netease WEAPI/EAPI" OFF)
option(FOLIANX_ENABLE_FFMPEG_TAGS "Use FFmpeg libavformat to read local audio metadata" OFF)

add_library(folia_core STATIC
    core/source/crypto_vault.cpp
    core/source/lyric_parser.cpp
    core/source/amll_lyrics.cpp
    core/source/color_extractor.cpp
    core/source/audio_probe.cpp
    core/source/dsp_engine.cpp
    core/source/music_source.cpp
    core/source/local_source.cpp
    core/source/netease_crypto.cpp
    core/source/netease_source.cpp
    core/source/qq_source.cpp
    core/source/navidrome_source.cpp
    third_party/qrcodegen.c
)

target_include_directories(folia_core PUBLIC core/include)
target_include_directories(folia_core SYSTEM PUBLIC third_party)

find_package(Threads REQUIRED)
target_link_libraries(folia_core PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(folia_core PUBLIC /utf-8 /W4)
else()
    target_compile_options(folia_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

if(FOLIANX_ENABLE_CURL)
    find_package(CURL REQUIRED)
    target_sources(folia_core PRIVATE core/source/curl_http_client.cpp)
    target_compile_definitions(folia_core PUBLIC FOLIANX_HAS_CURL=1)
    target_link_libraries(folia_core PUBLIC CURL::libcurl)
endif()

if(FOLIANX_ENABLE_MBEDTLS)
    find_path(MBEDTLS_INCLUDE_DIR mbedtls/aes.h REQUIRED)
    find_library(MBEDTLS_CRYPTO_LIB mbedcrypto REQUIRED)
    target_compile_definitions(folia_core PUBLIC FOLIANX_HAS_MBEDTLS=1)
    target_include_directories(folia_core SYSTEM PUBLIC "${MBEDTLS_INCLUDE_DIR}")
    target_link_libraries(folia_core PUBLIC "${MBEDTLS_CRYPTO_LIB}")
endif()

if(FOLIANX_ENABLE_FFMPEG_TAGS)
    target_compile_definitions(folia_core PUBLIC FOLIANX_HAS_FFMPEG=1)
endif()

enable_testing()

foreach(test_name test_lyrics test_netease_crypto test_color_dsp test_sources)
    add_executable(folia_${test_name} "core/tests/${test_name}.cpp")
    target_link_libraries(folia_${test_name} PRIVATE folia_core)
    add_test(NAME "folia_${test_name}" COMMAND "folia_${test_name}")
endforeach()

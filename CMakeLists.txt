# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

cmake_minimum_required(VERSION 3.10)

project(luneos-circlesearchd CXX)

include(webOS/webOS)
webos_modules_init(1 0 0 QUALIFIER RC2)
webos_component(0 1 0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FindPkgConfig)

pkg_check_modules(GLIB2 REQUIRED glib-2.0)
include_directories(${GLIB2_INCLUDE_DIRS})

pkg_check_modules(LUNASERVICE2 REQUIRED luna-service2)
include_directories(${LUNASERVICE2_INCLUDE_DIRS})

pkg_check_modules(OPENCV REQUIRED opencv4)
include_directories(${OPENCV_INCLUDE_DIRS})

# Tesseract ships a tesseract.pc; it pulls in leptonica (lept.pc) as a private
# dependency, but we touch Leptonica types directly, so ask for both.
pkg_check_modules(TESSERACT REQUIRED tesseract)
include_directories(${TESSERACT_INCLUDE_DIRS})

pkg_check_modules(LEPTONICA REQUIRED lept)
include_directories(${LEPTONICA_INCLUDE_DIRS})

pkg_check_modules(CURL REQUIRED libcurl)
include_directories(${CURL_INCLUDE_DIRS})

# OpenSSL (libcrypto) signs the service-account JWT (RS256) for the Vision backend.
pkg_check_modules(CRYPTO REQUIRED libcrypto)
include_directories(${CRYPTO_INCLUDE_DIRS})

# Tells what language a word is in, by the system's spelling dictionaries
pkg_check_modules(HUNSPELL REQUIRED hunspell)
include_directories(${HUNSPELL_INCLUDE_DIRS})

# Reads QR codes
pkg_check_modules(ZBAR REQUIRED zbar)
include_directories(${ZBAR_INCLUDE_DIRS})

webos_add_compiler_flags(ALL -Wall -Wextra)
webos_add_linker_options(ALL --no-undefined)

include_directories(src)
file(GLOB SOURCE_FILES src/*.cpp)

add_executable(luneos-circlesearchd ${SOURCE_FILES})
target_link_libraries(luneos-circlesearchd
    ${GLIB2_LDFLAGS}
    ${LUNASERVICE2_LDFLAGS}
    ${OPENCV_LDFLAGS}
    ${TESSERACT_LDFLAGS}
    ${LEPTONICA_LDFLAGS}
    ${CURL_LDFLAGS}
    ${CRYPTO_LDFLAGS}
    ${HUNSPELL_LDFLAGS}
    ${ZBAR_LDFLAGS}
    pthread)

webos_build_daemon()
webos_build_system_bus_files()

install(DIRECTORY translate-app/ DESTINATION ${WEBOS_INSTALL_WEBOS_APPLICATIONSDIR}/org.webosports.circlesearch.translate)

# Unit tests, off unless asked for. See tests/README.md.
option(BUILD_TESTING "Build the luneos-circlesearchd unit tests" OFF)
if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()

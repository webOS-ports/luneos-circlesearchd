# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
#
# Unit tests for the parts of the service that need no bus: reading a payload,
# the reading engine, the spelling dictionaries and the image search page.
# They are cross-compiled with the service and run on a device, where
# Tesseract, its reading model and OpenCV are. See README.md here.
#
# Off by default, so that an image build needs no googletest:
#   cmake -DBUILD_TESTING=ON ...

pkg_check_modules(GTEST REQUIRED gtest_main)
include_directories(${GTEST_INCLUDE_DIRS})

file(GLOB TEST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/unit/*.cpp)

add_executable(luneos-circlesearchd-tests
    ${TEST_SOURCES}
    ${PROJECT_SOURCE_DIR}/src/code_reader.cpp
    ${PROJECT_SOURCE_DIR}/src/image_search.cpp
    ${PROJECT_SOURCE_DIR}/src/known_words.cpp
    ${PROJECT_SOURCE_DIR}/src/ocr_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/text_search.cpp)

target_link_libraries(luneos-circlesearchd-tests
    ${GTEST_LDFLAGS}
    ${GLIB2_LDFLAGS}
    ${OPENCV_LDFLAGS}
    ${TESSERACT_LDFLAGS}
    ${LEPTONICA_LDFLAGS}
    ${CURL_LDFLAGS}
    ${HUNSPELL_LDFLAGS}
    ${ZBAR_LDFLAGS}
    pthread)

add_test(NAME luneos-circlesearchd-unit COMMAND luneos-circlesearchd-tests)

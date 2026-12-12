cmake_minimum_required(VERSION 3.16)

# The version lives in main/watch_version.h only; PROJECT_VER is read from it.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/main/watch_version.h" WATCH_VER_LINE REGEX "#define WATCH_FW_VERSION")
string(REGEX REPLACE ".*\"([^\"]+)\".*" "\\1" WATCH_VERSION "${WATCH_VER_LINE}")
# The git hash of this folder's newest commit ("+" when the tree is dirty): the flash tool refuses a stale image.
execute_process(COMMAND git log -1 --format=%h -- . WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} OUTPUT_VARIABLE WATCH_GIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git status --porcelain -- . WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR} OUTPUT_VARIABLE WATCH_DIRTY ERROR_QUIET)
if(WATCH_DIRTY)
    set(WATCH_GIT "${WATCH_GIT}+")
endif()
set(PROJECT_VER "${WATCH_VERSION}+${WATCH_GIT}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

add_compile_options(-Wno-format)
project(watch_hello)

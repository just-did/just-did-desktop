cmake_minimum_required(VERSION 3.20)
project(JustDid VERSION 1.2.5 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

# Qt 模块
find_package(Qt6 REQUIRED COMPONENTS Core Quick Network Sql)

# yaml-cpp (FetchContent 自动获取)
include(FetchContent)
# Keep PR, developer and release builds on identical dependency revisions.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build third-party libraries statically" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    yaml-cpp
    GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
    GIT_TAG        f7320141120f720aecc4c32be25586e7da9eb978 # 0.8.0
)
FetchContent_MakeAvailable(yaml-cpp)

# minizip-ng (FetchContent 自动获取，ZIP 解压)
set(MZ_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MZ_BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(MZ_BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(MZ_BZIP2 OFF CACHE BOOL "" FORCE)
set(MZ_LZMA OFF CACHE BOOL "" FORCE)
set(MZ_ZSTD OFF CACHE BOOL "" FORCE)
set(MZ_PKCRYPT OFF CACHE BOOL "" FORCE)
set(MZ_WZAES OFF CACHE BOOL "" FORCE)
set(MZ_OPENSSL OFF CACHE BOOL "" FORCE)
set(MZ_FORCE_FETCH_LIBS ON CACHE BOOL "" FORCE)
set(ZLIB_TAG 99623ef7097352da7993ba614161fd6a311e046e CACHE STRING "Pinned zlib 1.4" FORCE)
set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    minizip-ng
    GIT_REPOSITORY https://github.com/zlib-ng/minizip-ng.git
    GIT_TAG        8d2488c481ca665f26a8b186ca9e3bcb79ba6e0b # 3.0.10
)
FetchContent_MakeAvailable(minizip-ng)

# Generated llhttp 9.5.0 C parser, pinned source and license in
# third_party/llhttp/UPSTREAM.json. No Node, extra runtime DLL or upstream
# CMake 3.25 requirement. The optional SSE4.2 dispatch is not used for MSVC.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llhttp/UPSTREAM.json" LLHTTP_UPSTREAM)
string(JSON LLHTTP_COMMIT GET "${LLHTTP_UPSTREAM}" commit)
if(NOT LLHTTP_COMMIT STREQUAL "ef74aca5c673d6f682214a63ec9f5d23aff977f4")
    message(FATAL_ERROR "Unexpected llhttp upstream revision")
endif()
foreach(LLHTTP_FILE LICENSE LICENSE-MIT README.md include/llhttp.h
        src/llhttp.c src/http.c src/api.c src/llhttp_sse42.c src/llhttp_sse42_rename.h)
    string(JSON LLHTTP_EXPECTED GET "${LLHTTP_UPSTREAM}" files "${LLHTTP_FILE}" sha256)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/third_party/llhttp/${LLHTTP_FILE}" LLHTTP_ACTUAL)
    if(NOT LLHTTP_ACTUAL STREQUAL LLHTTP_EXPECTED)
        message(FATAL_ERROR "llhttp integrity mismatch: ${LLHTTP_FILE}")
    endif()
endforeach()
add_library(justdid_llhttp STATIC
    third_party/llhttp/src/llhttp.c
    third_party/llhttp/src/http.c
    third_party/llhttp/src/api.c
)
set_target_properties(justdid_llhttp PROPERTIES AUTOMOC OFF AUTORCC OFF C_STANDARD 99)
target_include_directories(justdid_llhttp PUBLIC third_party/llhttp/include)

add_subdirectory(src)

enable_testing()
add_subdirectory(test)

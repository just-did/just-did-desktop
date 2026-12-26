cmake_minimum_required(VERSION 3.20)
project(JustDid VERSION 1.2.7 LANGUAGES C CXX)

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

# CppJieba v5.6.7 and its exact limonp gitlink; only the reviewed source
# subset is present. The release gate also verifies every file against its
# pinned original upstream archive; no download is needed for normal builds.
set(JUSTDID_JIEBA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cppjieba")
file(READ "${JUSTDID_JIEBA_ROOT}/UPSTREAM.json" JUSTDID_JIEBA_UPSTREAM)
string(JSON JIEBA_SCHEMA GET "${JUSTDID_JIEBA_UPSTREAM}" schema)
string(JSON JIEBA_COMMIT GET "${JUSTDID_JIEBA_UPSTREAM}" archives cppjieba commit)
string(JSON JIEBA_ARCHIVE GET "${JUSTDID_JIEBA_UPSTREAM}" archives cppjieba sha256)
string(JSON LIMONP_COMMIT GET "${JUSTDID_JIEBA_UPSTREAM}" archives limonp commit)
string(JSON LIMONP_ARCHIVE GET "${JUSTDID_JIEBA_UPSTREAM}" archives limonp sha256)
if(NOT JIEBA_SCHEMA EQUAL 1 OR
   NOT JIEBA_COMMIT STREQUAL "b3602bef7d1f67521a61788a74fb5801a0e62cd3" OR
   NOT JIEBA_ARCHIVE STREQUAL "71dbdd893a2e1336ea3e8d4e580669dbcf2fd5bbb0618dba3dd2689092efcef3" OR
   NOT LIMONP_COMMIT STREQUAL "9d74077dfcdf8073536c97a00bb79d7a3c3fdaba" OR
   NOT LIMONP_ARCHIVE STREQUAL "2fff67ade507900ab7acb3c630b7b91232ff882f1b6240990875056befaa731b")
    message(FATAL_ERROR "Unexpected offline segmentation upstream pin")
endif()
set(JIEBA_REQUIRED LICENSE LICENSE-limonp dict/jieba.dict.utf8 dict/hmm_model.utf8)
foreach(header IN ITEMS DictTrie FullSegment HMMModel HMMSegment MixSegment MPSegment PosTagger PreFilter QuerySegment SegmentBase SegmentTagged Trie Unicode UnicodeFile)
    list(APPEND JIEBA_REQUIRED "include/cppjieba/${header}.hpp")
endforeach()
foreach(header IN ITEMS Logging LocalVector StdExtension StringUtil)
    list(APPEND JIEBA_REQUIRED "include/limonp/${header}.hpp")
endforeach()
list(SORT JIEBA_REQUIRED)
string(JSON JIEBA_COUNT LENGTH "${JUSTDID_JIEBA_UPSTREAM}" files)
if(NOT JIEBA_COUNT EQUAL 22)
    message(FATAL_ERROR "Unexpected offline segmentation inventory length")
endif()
math(EXPR JIEBA_LAST "${JIEBA_COUNT} - 1")
set(JIEBA_REVIEWED)
foreach(i RANGE 0 ${JIEBA_LAST})
    string(JSON rel GET "${JUSTDID_JIEBA_UPSTREAM}" files ${i} path)
    string(JSON digest GET "${JUSTDID_JIEBA_UPSTREAM}" files ${i} sha256)
    if(NOT rel IN_LIST JIEBA_REQUIRED OR IS_SYMLINK "${JUSTDID_JIEBA_ROOT}/${rel}")
        message(FATAL_ERROR "Unexpected offline segmentation source file: ${rel}")
    endif()
    file(SHA256 "${JUSTDID_JIEBA_ROOT}/${rel}" actual)
    if(NOT actual STREQUAL digest)
        message(FATAL_ERROR "Offline segmentation source integrity mismatch: ${rel}")
    endif()
    list(APPEND JIEBA_REVIEWED "${rel}")
endforeach()
list(SORT JIEBA_REVIEWED)
file(GLOB_RECURSE JIEBA_ACTUAL RELATIVE "${JUSTDID_JIEBA_ROOT}" LIST_DIRECTORIES FALSE "${JUSTDID_JIEBA_ROOT}/*")
list(REMOVE_ITEM JIEBA_ACTUAL "UPSTREAM.json")
list(SORT JIEBA_ACTUAL)
if(NOT JIEBA_REVIEWED STREQUAL JIEBA_REQUIRED OR NOT JIEBA_ACTUAL STREQUAL JIEBA_REQUIRED)
    message(FATAL_ERROR "Offline segmentation vendor inventory differs from reviewed files")
endif()

# Copy only the verified runtime resources; never use a machine-global dictionary.
function(justdid_copy_search_dictionary target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/search-dictionary"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/cppjieba/dict/jieba.dict.utf8"
            "${CMAKE_SOURCE_DIR}/third_party/cppjieba/dict/hmm_model.utf8"
            "$<TARGET_FILE_DIR:${target}>/search-dictionary"
        VERBATIM
        COMMENT "Copying pinned offline search dictionary"
    )
endfunction()

add_subdirectory(src)

enable_testing()
add_subdirectory(test)
